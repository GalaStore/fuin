// SPDX-License-Identifier: MIT
// Parquet without Arrow: the footer's FileMetaData (Thrift compact protocol) is decoded here for the schema, row
// groups, codecs and column statistics. Files are untrusted: every read is bounds-checked, and sizes, counts and
// nesting are capped, so a malformed footer gives an error instead of a crash or a huge allocation. The first rows
// come from DuckDB's C API, loaded at run time only when rows are asked for.
#include "Inspector.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QFloat16>
#include <QLibrary>
#include <QTimeZone>
#include <QtEndian>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

using namespace Qt::StringLiterals;

namespace {

constexpr qint64 kMaxFooter = 64 * 1024 * 1024;
constexpr qsizetype kMaxSchema = 100000;
constexpr int kMaxDepth = 64;
constexpr qsizetype kMaxTypeName = 200;

QVariantMap error(const QString &msg)
{
    return {{u"kind"_s, u"error"_s}, {u"msg"_s, msg}};
}

// ------------------------------------------------------------------ Thrift compact protocol

enum : int { TBoolTrue = 1, TBoolFalse = 2, TByte = 3, TI16 = 4, TI32 = 5, TI64 = 6, TDouble = 7, TBinary = 8, TList = 9, TSet = 10, TMap = 11, TStruct = 12 };

// After the first malformed read, ok is false and every later read returns zero without reading.
class Thrift
{
public:
    explicit Thrift(const QByteArray &b)
        : m_p(reinterpret_cast<const uchar *>(b.constData()))
        , m_end(m_p + b.size())
    {
    }

    bool ok = true;

    quint64 fail()
    {
        ok = false;
        m_p = m_end;
        return 0;
    }

    quint64 varint()
    {
        quint64 v = 0;
        for (int shift = 0; shift < 64 && m_p < m_end; shift += 7) {
            const uchar b = *m_p++;
            v |= quint64(b & 0x7f) << shift;
            if (!(b & 0x80))
                return v;
        }
        return fail();
    }

    qint64 zigzag()
    {
        const quint64 v = varint();
        return qint64(v >> 1) ^ -qint64(v & 1);
    }

    int i32()
    {
        const qint64 v = zigzag();
        return v < INT32_MIN || v > INT32_MAX ? int(fail()) : int(v);
    }

    int byte() { return m_p < m_end ? int(qint8(*m_p++)) : int(fail()); }

    QByteArray binary()
    {
        const quint64 n = varint();
        if (n > left())
            return fail(), QByteArray();
        const QByteArray r(reinterpret_cast<const char *>(m_p), qsizetype(n));
        m_p += n;
        return r;
    }

    // List or set header. Every element takes at least one byte, so a count above the bytes left is malformed.
    quint64 list(int &type)
    {
        if (m_p >= m_end)
            return fail();
        const uchar h = *m_p++;
        type = h & 0x0f;
        const quint64 n = h >> 4 == 15 ? varint() : h >> 4;
        return n > left() ? fail() : n;
    }

    // Calls f(id, type) for each field of a struct; f returns false for a field it did not read, which is skipped.
    template<typename F>
    void fields(int depth, F &&f)
    {
        if (depth > kMaxDepth)
            return void(fail());
        qint16 id = 0;
        while (ok) {
            if (m_p >= m_end)
                return void(fail());
            const uchar h = *m_p++;
            const int type = h & 0x0f;
            if (type == 0)
                return;
            id = qint16(h >> 4 ? id + (h >> 4) : zigzag());
            if (!f(id, type))
                skip(type, depth + 1);
        }
    }

    void skip(int type, int depth)
    {
        if (depth > kMaxDepth)
            return void(fail());
        switch (type) {
        case TBoolTrue:
        case TBoolFalse:
            return;
        case TByte:
            return take(1);
        case TI16:
        case TI32:
        case TI64:
            return void(varint());
        case TDouble:
            return take(8);
        case TBinary:
            return take(varint());
        case TList:
        case TSet: {
            int t = 0;
            for (quint64 n = list(t); n-- && ok;)
                element(t, depth + 1);
            return;
        }
        case TMap: {
            const quint64 n = varint();
            if (n == 0 || !ok)
                return;
            if (n > left() || m_p >= m_end)
                return void(fail());
            const uchar kv = *m_p++;
            for (quint64 i = 0; i < n && ok; ++i) {
                element(kv >> 4, depth + 1);
                element(kv & 0x0f, depth + 1);
            }
            return;
        }
        case TStruct:
            return fields(depth, [](int, int) { return false; });
        default:
            fail();
        }
    }

private:
    quint64 left() const { return quint64(m_end - m_p); }
    void take(quint64 n) { n > left() ? void(fail()) : void(m_p += n); }
    // Collections store a boolean as one byte.
    void element(int type, int depth) { type == TBoolTrue || type == TBoolFalse ? take(1) : skip(type, depth); }

    const uchar *m_p;
    const uchar *m_end;
};

// ------------------------------------------------------------------ schema

enum Physical : int { Boolean, Int32, Int64, Int96, Float, Double, ByteArray, FixedLen };
enum class Kind { None, String, Map, List, Enum, Decimal, Date, Time, Timestamp, Int, Unknown, Json, Bson, Uuid, Float16 };

struct Element {
    QByteArray name;
    int type = -1;
    int typeLength = 0;
    int repetition = 0; // 0 required, 1 optional, 2 repeated
    int numChildren = 0;
    Kind kind = Kind::None;
    int bits = 0;
    bool isSigned = true;
    int precision = 0, scale = 0;
    int unit = 0; // 0 ms, 1 us, 2 ns
    bool utc = false;
};

void readLogical(Thrift &t, int depth, Element &e)
{
    static constexpr Kind kinds[] = {Kind::None, Kind::String, Kind::Map, Kind::List, Kind::Enum, Kind::Decimal, Kind::Date, Kind::Time, Kind::Timestamp,
                                     Kind::None, Kind::Int, Kind::Unknown, Kind::Json, Kind::Bson, Kind::Uuid, Kind::Float16};
    t.fields(depth, [&](int id, int type) {
        if (type != TStruct || id < 1 || id >= int(std::size(kinds)))
            return false;
        e.kind = kinds[id];
        if (e.kind == Kind::Decimal) {
            t.fields(depth + 1, [&](int f, int ft) {
                if (ft != TI32 || (f != 1 && f != 2))
                    return false;
                (f == 1 ? e.scale : e.precision) = t.i32();
                return true;
            });
            return true;
        }
        if (e.kind == Kind::Time || e.kind == Kind::Timestamp) {
            e.utc = false;
            t.fields(depth + 1, [&](int f, int ft) {
                if (f == 1 && (ft == TBoolTrue || ft == TBoolFalse))
                    e.utc = ft == TBoolTrue;
                else if (f == 2 && ft == TStruct)
                    t.fields(depth + 2, [&](int u, int ut) {
                        if (ut == TStruct && u >= 1 && u <= 3)
                            e.unit = u - 1;
                        return false;
                    });
                else
                    return false;
                return true;
            });
            return true;
        }
        if (e.kind == Kind::Int) {
            t.fields(depth + 1, [&](int f, int ft) {
                if (f == 1 && ft == TByte)
                    e.bits = t.byte();
                else if (f == 2 && (ft == TBoolTrue || ft == TBoolFalse))
                    e.isSigned = ft == TBoolTrue;
                else
                    return false;
                return true;
            });
            return true;
        }
        return false;
    });
}

// Files from older writers only have the converted type.
void fromConverted(Element &e, int converted, int scale, int precision)
{
    if (converted >= 11 && converted <= 18) {
        e.kind = Kind::Int;
        e.bits = 8 << ((converted - 11) % 4);
        e.isSigned = converted >= 15;
        return;
    }
    static constexpr Kind kinds[] = {Kind::String, Kind::Map, Kind::Map, Kind::List, Kind::Enum, Kind::Decimal, Kind::Date, Kind::Time, Kind::Time, Kind::Timestamp, Kind::Timestamp};
    if (converted >= 0 && converted < int(std::size(kinds)))
        e.kind = kinds[converted];
    else if (converted == 19 || converted == 20)
        e.kind = converted == 19 ? Kind::Json : Kind::Bson;
    e.scale = scale;
    e.precision = precision;
    e.unit = converted == 8 || converted == 10 ? 1 : 0;
    e.utc = true;
}

Element readElement(Thrift &t, int depth)
{
    Element e;
    int converted = -1, scale = 0, precision = 0;
    t.fields(depth, [&](int id, int type) {
        if (type == TI32 && id >= 1 && id <= 8 && id != 4) {
            const int v = t.i32();
            int *const slots[] = {&e.type, &e.typeLength, &e.repetition, nullptr, &e.numChildren, &converted, &scale, &precision};
            *slots[id - 1] = v;
        } else if (id == 4 && type == TBinary) {
            e.name = t.binary();
        } else if (id == 10 && type == TStruct) {
            readLogical(t, depth + 1, e);
        } else {
            return false;
        }
        return true;
    });
    if (e.kind == Kind::None)
        fromConverted(e, converted, scale, precision);
    if (e.kind == Kind::Decimal && (e.scale < 0 || e.scale > 76 || e.precision < 1 || e.precision > 76))
        e.kind = Kind::None;
    return e;
}

struct Schema {
    QList<Element> els;
    QList<qsizetype> end; // index past each element's subtree
    QList<int> firstLeaf, leaves;
    int leafCount = 0;
    QList<qsizetype> top; // the root's children: the table's columns

    bool build()
    {
        if (els.isEmpty() || els[0].numChildren < 0)
            return false;
        end.resize(els.size());
        firstLeaf.resize(els.size());
        leaves.resize(els.size());
        qsizetype j = 1;
        for (int k = 0; k < els[0].numChildren; ++k) {
            if (!walk(j, 1))
                return false;
            top << j;
            j = end[j];
        }
        return j == els.size();
    }

    bool walk(qsizetype i, int depth)
    {
        if (i >= els.size() || depth > kMaxDepth || els[i].numChildren < 0)
            return false;
        firstLeaf[i] = leafCount;
        if (els[i].numChildren == 0)
            ++leafCount;
        qsizetype j = i + 1;
        for (int k = 0; k < els[i].numChildren; ++k) {
            if (!walk(j, depth + 1))
                return false;
            j = end[j];
        }
        end[i] = j;
        leaves[i] = leafCount - firstLeaf[i];
        return true;
    }

    QList<qsizetype> children(qsizetype i) const
    {
        QList<qsizetype> c;
        for (qsizetype j = i + 1; j < end[i]; j = end[j])
            c << j;
        return c;
    }

    // Type names follow Arrow's, which the preview showed before.
    void typeName(qsizetype i, QString &out) const
    {
        if (els[i].repetition == 2) {
            out += u"list<"_s + QString::fromUtf8(els[i].name) + u": "_s;
            baseType(i, out);
            out += u'>';
        } else {
            baseType(i, out);
        }
    }

    void baseType(qsizetype i, QString &out) const
    {
        if (out.size() > kMaxTypeName)
            return;
        const Element &e = els[i];
        if (e.numChildren == 0) {
            out += primitive(e);
            return;
        }
        const QList<qsizetype> kids = children(i);
        if (e.kind == Kind::List && kids.size() == 1) {
            const qsizetype r = kids[0];
            const Element &rep = els[r];
            const qsizetype item = rep.numChildren == 1 && rep.name != "array" && !rep.name.endsWith("_tuple") ? r + 1 : r;
            out += u"list<"_s + QString::fromUtf8(els[item].name) + u": "_s;
            baseType(item, out);
            out += u'>';
            return;
        }
        if (e.kind == Kind::Map && kids.size() == 1 && els[kids[0]].numChildren == 2) {
            const qsizetype key = kids[0] + 1;
            out += u"map<"_s;
            baseType(key, out);
            out += u", "_s;
            baseType(end[key], out);
            out += u'>';
            return;
        }
        out += u"struct<"_s;
        for (qsizetype k = 0; k < kids.size() && out.size() <= kMaxTypeName; ++k) {
            out += (k ? u", "_s : QString()) + QString::fromUtf8(els[kids[k]].name) + u": "_s;
            typeName(kids[k], out);
        }
        out += u'>';
    }

    static QString primitive(const Element &e)
    {
        static const char *const units[] = {"ms", "us", "ns"};
        const QString unit = QString::fromLatin1(units[qBound(0, e.unit, 2)]);
        switch (e.kind) {
        case Kind::String:
        case Kind::Enum:
            return u"string"_s;
        case Kind::Json:
            return u"json"_s;
        case Kind::Bson:
            return u"bson"_s;
        case Kind::Uuid:
            return u"uuid"_s;
        case Kind::Float16:
            return u"halffloat"_s;
        case Kind::Unknown:
            return u"null"_s;
        case Kind::Int:
            return (e.isSigned ? u"int"_s : u"uint"_s) + QString::number(e.bits);
        case Kind::Decimal:
            return u"decimal%1(%2, %3)"_s.arg(e.precision > 38 ? 256 : 128).arg(e.precision).arg(e.scale);
        case Kind::Date:
            return u"date32[day]"_s;
        case Kind::Time:
            return u"time%1[%2]"_s.arg(e.unit ? 64 : 32).arg(unit);
        case Kind::Timestamp:
            return e.utc ? u"timestamp[%1, tz=UTC]"_s.arg(unit) : u"timestamp[%1]"_s.arg(unit);
        default:
            break;
        }
        switch (e.type) {
        case Boolean:
            return u"bool"_s;
        case Int32:
            return u"int32"_s;
        case Int64:
            return u"int64"_s;
        case Int96:
            return u"timestamp[ns]"_s;
        case Float:
            return u"float"_s;
        case Double:
            return u"double"_s;
        case ByteArray:
            return u"binary"_s;
        case FixedLen:
            return u"fixed_size_binary[%1]"_s.arg(e.typeLength);
        default:
            return u"?"_s;
        }
    }
};

// ------------------------------------------------------------------ statistics values (plain encoded)

bool fits(const Element &e, const QByteArray &v)
{
    switch (e.type) {
    case Boolean:
        return v.size() == 1;
    case Int32:
    case Float:
        return v.size() == 4;
    case Int64:
    case Double:
        return v.size() == 8;
    case ByteArray:
    case FixedLen:
        if (e.kind == Kind::Decimal)
            return v.size() >= 1 && v.size() <= 32;
        if (e.kind == Kind::Float16)
            return v.size() == 2;
        return e.type == ByteArray || v.size() == e.typeLength;
    default:
        return false; // INT96 has no defined sort order
    }
}

bool comparedAsNumber(const Element &e)
{
    return e.type < ByteArray || e.kind == Kind::Decimal || e.kind == Kind::Float16;
}

// Big-endian two's complement of any length, as a decimal with `scale` fraction digits.
QString decimal(QByteArray be, int scale)
{
    const bool negative = uchar(be.at(0)) & 0x80;
    if (negative) {
        for (char &c : be)
            c = char(~c);
        for (qsizetype i = be.size() - 1; i >= 0 && ++reinterpret_cast<uchar &>(be[i]) == 0; --i) {
        }
    }
    QString digits;
    while (std::any_of(be.cbegin(), be.cend(), [](char c) { return c != 0; })) {
        int rem = 0;
        for (char &c : be) {
            const int cur = rem * 256 + uchar(c);
            c = char(cur / 10);
            rem = cur % 10;
        }
        digits.prepend(QChar(u'0' + rem));
    }
    if (digits.size() <= scale)
        digits = QString(scale + 1 - digits.size(), u'0') + digits;
    if (scale > 0)
        digits.insert(digits.size() - scale, u'.');
    return negative ? u'-' + digits : digits;
}

template<typename T>
QString shortest(T x)
{
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof buf, x);
    return QString::fromLatin1(buf, r.ptr - buf);
}

qint64 asInt(const Element &e, const QByteArray &v)
{
    if (e.type == Int32)
        return e.kind == Kind::Int && !e.isSigned ? qint64(qFromLittleEndian<quint32>(v.constData())) : qFromLittleEndian<qint32>(v.constData());
    return qFromLittleEndian<qint64>(v.constData());
}

QByteArray bigEndian(const Element &e, const QByteArray &v)
{
    if (e.type != Int32 && e.type != Int64)
        return v;
    QByteArray be(8, Qt::Uninitialized);
    qToBigEndian(asInt(e, v), be.data());
    return be;
}

QString clock(qint64 v, int unit)
{
    const int digits = 3 * (unit + 1);
    const qint64 per = unit == 0 ? 1000 : unit == 1 ? 1000000 : 1000000000;
    qint64 secs = v / per, frac = v % per;
    if (frac < 0) {
        frac += per;
        --secs;
    }
    return u"%1.%2"_s.arg(QDateTime::fromSecsSinceEpoch(secs, QTimeZone::UTC).toString(u"yyyy-MM-dd HH:mm:ss"_s)).arg(frac, digits, 10, QChar(u'0'));
}

double number(const Element &e, const QByteArray &v)
{
    if (e.kind == Kind::Decimal && e.type != Int32 && e.type != Int64)
        return decimal(v, e.scale).toDouble();
    if (e.kind == Kind::Float16) {
        qfloat16 h;
        std::memcpy(&h, v.constData(), 2);
        return double(h);
    }
    switch (e.type) {
    case Boolean:
        return v.at(0) ? 1 : 0;
    case Float: {
        float f;
        std::memcpy(&f, v.constData(), 4);
        return qFromLittleEndian(f);
    }
    case Double: {
        double d;
        std::memcpy(&d, v.constData(), 8);
        return qFromLittleEndian(d);
    }
    default:
        return e.type == Int64 && e.kind == Kind::Int && !e.isSigned ? double(qFromLittleEndian<quint64>(v.constData())) : double(asInt(e, v));
    }
}

QString format(const Element &e, const QByteArray &v)
{
    const bool integer = e.type == Int32 || e.type == Int64;
    switch (e.kind) {
    case Kind::Decimal:
        return decimal(bigEndian(e, v), e.scale);
    case Kind::Date:
        if (e.type == Int32)
            return QDate(1970, 1, 1).addDays(asInt(e, v)).toString(Qt::ISODate);
        break;
    case Kind::Time:
        if (integer)
            return clock(asInt(e, v), e.unit).mid(11);
        break;
    case Kind::Timestamp:
        if (e.type == Int64)
            return clock(asInt(e, v), e.unit) + (e.utc ? u"Z"_s : QString());
        break;
    case Kind::String:
    case Kind::Enum:
    case Kind::Json:
        return QString::fromUtf8(v);
    case Kind::Uuid:
        if (v.size() == 16) {
            const QByteArray h = v.toHex();
            return QString::fromLatin1(h.left(8) + '-' + h.mid(8, 4) + '-' + h.mid(12, 4) + '-' + h.mid(16, 4) + '-' + h.mid(20));
        }
        break;
    case Kind::Float16:
        return shortest(number(e, v));
    case Kind::Int:
        if (e.type == Int64 && !e.isSigned)
            return QString::number(qFromLittleEndian<quint64>(v.constData()));
        break;
    default:
        break;
    }
    switch (e.type) {
    case Boolean:
        return v.at(0) ? u"true"_s : u"false"_s;
    case Int32:
    case Int64:
        return QString::number(asInt(e, v));
    case Float:
        return shortest(float(number(e, v)));
    case Double:
        return shortest(number(e, v));
    default:
        return QString::fromLatin1(v.toHex());
    }
}

struct Agg {
    qsizetype leaf = 0;
    qint64 nulls = 0;
    bool haveNulls = false, haveMinMax = false;
    QByteArray min, max;
    double minKey = 0, maxKey = 0;

    void add(const Element &e, const QByteArray &mn, const QByteArray &mx)
    {
        if (!fits(e, mn) || !fits(e, mx))
            return;
        if (comparedAsNumber(e)) {
            const double a = number(e, mn), b = number(e, mx);
            if (std::isnan(a) || std::isnan(b))
                return;
            if (!haveMinMax || a < minKey)
                minKey = a, min = mn;
            if (!haveMinMax || b > maxKey)
                maxKey = b, max = mx;
        } else {
            if (!haveMinMax || mn < min)
                min = mn;
            if (!haveMinMax || mx > max)
                max = mx;
        }
        haveMinMax = true;
    }
};

void readStatistics(Thrift &t, int depth, const Element &e, Agg &a)
{
    QByteArray value[7];
    bool has[7] = {};
    qint64 nulls = -1;
    t.fields(depth, [&](int id, int type) {
        if (type == TBinary && (id == 1 || id == 2 || id == 5 || id == 6)) {
            value[id] = t.binary();
            has[id] = true;
        } else if (id == 3 && type == TI64) {
            nulls = t.zigzag();
        } else {
            return false;
        }
        return true;
    });
    if (!t.ok)
        return;
    if (nulls >= 0) {
        a.nulls += nulls;
        a.haveNulls = true;
    }
    if (has[5] && has[6])
        a.add(e, value[6], value[5]);
    else if (has[1] && has[2] && e.type < ByteArray && e.kind != Kind::Decimal && (e.kind != Kind::Int || e.isSigned))
        a.add(e, value[2], value[1]); // the deprecated min/max are only right for signed orders
}

}

QVariantMap Inspector::parquetFooter(const QByteArray &footer, const Options &opts)
{
    Thrift t(footer);
    Schema s;
    bool haveSchema = false;
    int version = 0, rowGroups = 0;
    qint64 numRows = 0;
    quint32 codecs = 0;
    QByteArray createdBy;
    QList<Agg> aggs;
    QList<int> aggOfLeaf;
    QString why = QCoreApplication::translate("Inspector", "Malformed Parquet footer.");

    t.fields(0, [&](int id, int type) {
        if (id == 1 && type == TI32) {
            version = t.i32();
        } else if (id == 2 && type == TList && !haveSchema) {
            int et = 0;
            const quint64 n = t.list(et);
            if (n > quint64(kMaxSchema))
                why = QCoreApplication::translate("Inspector", "More than %1 schema elements.").arg(kMaxSchema);
            if (et != TStruct || n == 0 || n > quint64(kMaxSchema))
                return t.fail(), true;
            s.els.reserve(qsizetype(n));
            for (quint64 i = 0; i < n && t.ok; ++i)
                s.els << readElement(t, 2);
            if (t.ok && !s.build())
                t.fail();
            haveSchema = t.ok;
            if (!haveSchema)
                return true;
            aggOfLeaf.fill(-1, s.leafCount);
            for (qsizetype f = 0; f < s.top.size() && f < opts.maxColumns; ++f) {
                qsizetype leaf = s.top[f];
                if (s.leaves[leaf] != 1)
                    continue;
                while (s.els[leaf].numChildren > 0)
                    ++leaf;
                aggOfLeaf[s.firstLeaf[s.top[f]]] = int(aggs.size());
                aggs.append(Agg());
                aggs.last().leaf = leaf;
            }
        } else if (id == 3 && type == TI64) {
            numRows = t.zigzag();
        } else if (id == 4 && type == TList) {
            int et = 0;
            const quint64 n = t.list(et);
            if (!haveSchema || et != TStruct)
                return t.fail(), true;
            for (quint64 r = 0; r < n && t.ok; ++r, ++rowGroups)
                t.fields(2, [&](int rid, int rtype) {
                    if (rid != 1 || rtype != TList)
                        return false;
                    int ct = 0;
                    const quint64 nc = t.list(ct);
                    if (ct != TStruct)
                        return t.fail(), true;
                    for (quint64 c = 0; c < nc && t.ok; ++c) {
                        Agg *const agg = c < quint64(aggOfLeaf.size()) && aggOfLeaf[qsizetype(c)] >= 0 ? &aggs[aggOfLeaf[qsizetype(c)]] : nullptr;
                        t.fields(3, [&](int cid, int ctype) {
                            if (cid != 3 || ctype != TStruct)
                                return false;
                            t.fields(4, [&](int mid, int mtype) {
                                if (mid == 4 && mtype == TI32) {
                                    const int codec = t.i32();
                                    if (codec >= 0 && codec < 32)
                                        codecs |= 1u << codec;
                                } else if (mid == 12 && mtype == TStruct && agg) {
                                    readStatistics(t, 5, s.els[agg->leaf], *agg);
                                } else {
                                    return false;
                                }
                                return true;
                            });
                            return true;
                        });
                    }
                    return true;
                });
        } else if (id == 6 && type == TBinary) {
            createdBy = t.binary();
        } else {
            return false;
        }
        return true;
    });
    if (!t.ok || !haveSchema)
        return error(why);

    QVariantList columns;
    for (qsizetype f = 0; f < s.top.size() && f < opts.maxColumns; ++f) {
        const qsizetype i = s.top[f];
        QString type;
        s.typeName(i, type);
        if (type.size() > kMaxTypeName)
            type = type.left(kMaxTypeName) + u'…';
        QVariantMap col{{u"name"_s, QString::fromUtf8(s.els[i].name)}, {u"type"_s, type}, {u"nullable"_s, s.els[i].repetition == 1}};
        if (const int a = s.leaves[i] == 1 ? aggOfLeaf[s.firstLeaf[i]] : -1; a >= 0) {
            const Agg &agg = aggs[a];
            if (agg.haveNulls)
                col.insert(u"nulls"_s, double(agg.nulls));
            if (agg.haveMinMax) {
                col.insert(u"min"_s, format(s.els[agg.leaf], agg.min).left(40));
                col.insert(u"max"_s, format(s.els[agg.leaf], agg.max).left(40));
            }
        }
        columns << col;
    }
    static const char *const codecNames[] = {"uncompressed", "snappy", "gzip", "lzo", "brotli", "lz4", "zstd", "lz4_raw"};
    QStringList compression;
    for (int c = 0; c < 32; ++c)
        if (codecs & (1u << c))
            compression << (c < int(std::size(codecNames)) ? QString::fromLatin1(codecNames[c]) : QString::number(c));
    const auto pair = [](const char *label, const QVariant &v) { return QVariantList{QCoreApplication::translate("Inspector", label), v}; };
    return {{u"kind"_s, u"table"_s},
            {u"format"_s, u"parquet"_s},
            {u"engine"_s, u"Parquet footer"_s},
            {u"columns"_s, columns},
            {u"totalRows"_s, double(numRows)},
            {u"exactStats"_s, true},
            {u"fields"_s, QVariantList{pair(QT_TRANSLATE_NOOP("Inspector", "Row groups"), rowGroups),
                                       pair(QT_TRANSLATE_NOOP("Inspector", "Compression"), compression.join(u", "_s)),
                                       pair(QT_TRANSLATE_NOOP("Inspector", "Created by"), QString::fromUtf8(createdBy)),
                                       pair(QT_TRANSLATE_NOOP("Inspector", "Version"), version == 1 ? u"1.0"_s : u"2.x"_s)}}};
}

QVariantMap Inspector::inspectParquet(const QString &path, const Options &opts)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return error(f.errorString());
    const qint64 size = f.size();
    const QByteArray head = f.read(4);
    const QByteArray tail = size >= 12 && f.seek(size - 8) ? f.read(8) : QByteArray();
    if (head == "PARE")
        return error(QCoreApplication::translate("Inspector", "Encrypted Parquet files are not supported."));
    if (head != "PAR1" || tail.size() != 8 || !tail.endsWith("PAR1"))
        return error(QCoreApplication::translate("Inspector", "Not a Parquet file."));
    const qint64 len = qFromLittleEndian<quint32>(tail.constData());
    if (len == 0 || len > size - 12 || len > kMaxFooter || !f.seek(size - 8 - len))
        return error(QCoreApplication::translate("Inspector", "Malformed Parquet footer."));
    const QByteArray footer = f.read(len);
    if (footer.size() != len)
        return error(f.errorString());
    QVariantMap t = parquetFooter(footer, opts);
    if (opts.parquetRows && opts.maxRows > 0 && t.value(u"kind"_s) == "table"_L1)
        t.insert(parquetRows(path, opts));
    return t;
}

namespace {

// The parts of DuckDB's stable C API in use, declared here so that building needs no DuckDB (see duckdb.h).
struct DuckResult {
    quint64 columnCount, rowCount, rowsChanged;
    void *columns;
    char *error;
    void *internal;
};

union DuckString {
    struct {
        quint32 length;
        char prefix[4];
        const char *ptr;
    } pointer;
    struct {
        quint32 length;
        char inlined[12];
    } inlined;
};

struct DuckDb {
    int (*open)(const char *, void **) = nullptr;
    void (*close)(void **) = nullptr;
    int (*connect)(void *, void **) = nullptr;
    void (*disconnect)(void **) = nullptr;
    int (*query)(void *, const char *, DuckResult *) = nullptr;
    const char *(*resultError)(DuckResult *) = nullptr;
    void (*destroyResult)(DuckResult *) = nullptr;
    quint64 (*columnCount)(DuckResult *) = nullptr;
    void *(*fetchChunk)(DuckResult) = nullptr;
    quint64 (*chunkSize)(void *) = nullptr;
    void *(*chunkVector)(void *, quint64) = nullptr;
    void *(*vectorData)(void *) = nullptr;
    quint64 *(*vectorValidity)(void *) = nullptr;
    void (*destroyChunk)(void **) = nullptr;
    bool loaded = false;

    DuckDb()
    {
        QString name = qEnvironmentVariable("FUIN_DUCKDB_LIBRARY");
#ifdef Q_OS_MACOS
        // A bare name never reaches the app bundle's Frameworks folder, which is on the executables' rpath.
        if (name.isEmpty() && QLibrary(u"@rpath/libduckdb.dylib"_s).load())
            name = u"@rpath/libduckdb.dylib"_s;
#endif
        QLibrary lib(name.isEmpty() ? u"duckdb"_s : name);
        const auto get = [&lib](auto &fn, const char *name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(lib.resolve(name));
            return fn != nullptr;
        };
        loaded = lib.load() && get(open, "duckdb_open") && get(close, "duckdb_close") && get(connect, "duckdb_connect")
            && get(disconnect, "duckdb_disconnect") && get(query, "duckdb_query") && get(resultError, "duckdb_result_error")
            && get(destroyResult, "duckdb_destroy_result") && get(columnCount, "duckdb_column_count") && get(fetchChunk, "duckdb_fetch_chunk")
            && get(chunkSize, "duckdb_data_chunk_get_size") && get(chunkVector, "duckdb_data_chunk_get_vector")
            && get(vectorData, "duckdb_vector_get_data") && get(vectorValidity, "duckdb_vector_get_validity")
            && get(destroyChunk, "duckdb_destroy_data_chunk");
    }
};

}

QVariantMap Inspector::parquetRows(const QString &path, const Options &opts)
{
    static const DuckDb db;
    if (!db.loaded)
        return {{u"rowsNote"_s,
                 QCoreApplication::translate("Inspector", "Install DuckDB (libduckdb) to see the first rows. The schema and statistics come from the Parquet footer.")}};

    // read_parquet takes a glob pattern: its wildcards are bracketed to match themselves.
    QString literal;
    for (const QChar c : path)
        literal += c == u'\'' ? u"''"_s : QStringView(u"*?[]").contains(c) ? u'[' + QString(c) + u']' : QString(c);
    const QByteArray sql = "SET threads = 1; SET autoinstall_known_extensions = false; SELECT COLUMNS(*)::VARCHAR FROM read_parquet('"
        + literal.toUtf8() + "') LIMIT " + QByteArray::number(qMax(0, opts.maxRows));

    void *database = nullptr, *con = nullptr;
    DuckResult res{};
    bool queried = false;
    QString err;
    QVariantList rows;
    if (db.open(nullptr, &database) != 0 || db.connect(database, &con) != 0) {
        err = QCoreApplication::translate("Inspector", "DuckDB could not start.");
    } else {
        queried = true;
        if (db.query(con, sql.constData(), &res) != 0) {
            err = QString::fromUtf8(db.resultError(&res));
        } else {
            const quint64 ncols = qMin(db.columnCount(&res), quint64(qMax(0, opts.maxColumns)));
            QList<const DuckString *> data(ncols);
            QList<const quint64 *> valid(ncols);
            while (rows.size() < opts.maxRows) {
                void *chunk = db.fetchChunk(res);
                if (!chunk)
                    break;
                for (quint64 c = 0; c < ncols; ++c) {
                    void *v = db.chunkVector(chunk, c);
                    data[c] = static_cast<const DuckString *>(db.vectorData(v));
                    valid[c] = db.vectorValidity(v);
                }
                for (quint64 r = 0, n = db.chunkSize(chunk); r < n && rows.size() < opts.maxRows; ++r) {
                    QVariantList row;
                    for (quint64 c = 0; c < ncols; ++c) {
                        if (valid[c] && !(valid[c][r / 64] >> (r % 64) & 1)) {
                            row << QVariant();
                            continue;
                        }
                        const DuckString &s = data[c][r];
                        const quint32 len = s.inlined.length;
                        row << QString::fromUtf8(len <= 12 ? s.inlined.inlined : s.pointer.ptr, qMin<quint32>(len, 1200)).left(300);
                    }
                    rows << QVariant(row);
                }
                db.destroyChunk(&chunk);
            }
        }
    }
    if (queried)
        db.destroyResult(&res);
    if (con)
        db.disconnect(&con);
    if (database)
        db.close(&database);
    if (!err.isEmpty())
        return {{u"rowsNote"_s, QCoreApplication::translate("Inspector", "DuckDB could not read the rows: %1").arg(err)}};
    return {{u"rows"_s, rows}};
}
