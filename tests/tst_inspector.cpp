// SPDX-License-Identifier: MIT
#include "preview/Inspector.h"

#include <cstring>

#include <QDir>
#include <QFile>
#include <QImage>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QtEndian>

using namespace Qt::StringLiterals;

namespace {
QVariantMap column(const QVariantMap &table, int i)
{
    return table.value(u"columns"_s).toList().value(i).toMap();
}

QVariantList row(const QVariantMap &table, int i)
{
    return table.value(u"rows"_s).toList().value(i).toList();
}

// Value of a model header field by its label; invalid when absent.
QVariant field(const QVariantMap &model, const QString &label)
{
    for (const QVariant &f : model.value(u"fields"_s).toList())
        if (f.toList().value(0).toString() == label)
            return f.toList().value(1);
    return {};
}

template<typename T>
void put(QByteArray &b, T v)
{
    v = qToLittleEndian(v);
    b.append(reinterpret_cast<const char *>(&v), sizeof v);
}

struct Gguf {
    QByteArray kv, tensors;
    quint64 nKv = 0, nTensors = 0;

    static void str(QByteArray &b, const QByteArray &s)
    {
        put<quint64>(b, quint64(s.size()));
        b += s;
    }
    Gguf &string(const QByteArray &key, const QByteArray &value)
    {
        str(kv, key);
        put<quint32>(kv, 8);
        str(kv, value);
        ++nKv;
        return *this;
    }
    Gguf &u32(const QByteArray &key, quint32 value)
    {
        str(kv, key);
        put<quint32>(kv, 4);
        put<quint32>(kv, value);
        ++nKv;
        return *this;
    }
    Gguf &f32(const QByteArray &key, float value)
    {
        quint32 bits;
        std::memcpy(&bits, &value, 4);
        str(kv, key);
        put<quint32>(kv, 6);
        put<quint32>(kv, bits);
        ++nKv;
        return *this;
    }
    Gguf &strings(const QByteArray &key, const QList<QByteArray> &values)
    {
        str(kv, key);
        put<quint32>(kv, 9);
        put<quint32>(kv, 8);
        put<quint64>(kv, quint64(values.size()));
        for (const QByteArray &v : values)
            str(kv, v);
        ++nKv;
        return *this;
    }
    Gguf &i32s(const QByteArray &key, int n)
    {
        str(kv, key);
        put<quint32>(kv, 9);
        put<quint32>(kv, 5);
        put<quint64>(kv, quint64(n));
        for (int i = 0; i < n; ++i)
            put<qint32>(kv, i);
        ++nKv;
        return *this;
    }
    Gguf &tensor(const QByteArray &name, const QList<quint64> &dims, quint32 type)
    {
        str(tensors, name);
        put<quint32>(tensors, quint32(dims.size()));
        for (quint64 d : dims)
            put<quint64>(tensors, d);
        put<quint32>(tensors, type);
        put<quint64>(tensors, 0);
        ++nTensors;
        return *this;
    }
    QByteArray bytes(quint32 version) const
    {
        QByteArray b = "GGUF";
        put<quint32>(b, version);
        put<quint64>(b, nTensors);
        put<quint64>(b, nKv);
        return b + kv + tensors;
    }
};

// Protocol Buffers wire format, enough for an ONNX ModelProto header.
QByteArray varint(quint64 v)
{
    QByteArray b;
    do {
        char c = char(v & 0x7f);
        v >>= 7;
        if (v)
            c |= '\x80';
        b += c;
    } while (v);
    return b;
}
QByteArray pbInt(int field, quint64 v)
{
    return varint(quint64(field) << 3) + varint(v);
}
QByteArray pbBytes(int field, const QByteArray &v)
{
    return varint((quint64(field) << 3) | 2) + varint(quint64(v.size())) + v;
}

// Thrift compact protocol, enough for hand-made Parquet footers. Field ids are deltas from the previous field.
QByteArray thI32(int delta, qint64 v)
{
    return char(delta << 4 | 5) + varint(quint64((v << 1) ^ (v >> 63)));
}
QByteArray thBin(int delta, const QByteArray &v)
{
    return char(delta << 4 | 8) + varint(quint64(v.size())) + v;
}
QByteArray thList(int delta, int count, int type)
{
    return QByteArray(1, char(delta << 4 | 9)) + char(count << 4 | type);
}
const QByteArray thStop(1, '\0');

// A table with one optional INT32 column x and 7 rows.
QByteArray minimalFooter()
{
    const QByteArray root = thBin(4, "schema") + thI32(1, 1) + thStop;
    const QByteArray x = thI32(1, 1) + thI32(2, 1) + thBin(1, "x") + thStop;
    return thI32(1, 1) + thList(1, 2, 12) + root + x + char(1 << 4 | 6) + varint(14) + thList(1, 0, 12) + thStop;
}

QByteArray fixture(const QString &name)
{
    QFile f(QStringLiteral(FUIN_TEST_DATA "/") + name);
    if (!f.open(QIODevice::ReadOnly))
        qFatal("cannot read %s", qPrintable(f.fileName()));
    return f.readAll();
}

QByteArray footerOf(const QByteArray &file)
{
    const quint32 len = qFromLittleEndian<quint32>(file.constData() + file.size() - 8);
    return file.mid(file.size() - 8 - len, len);
}

QByteArray parquetFile(const QByteArray &footer)
{
    QByteArray b = "PAR1" + footer;
    put<quint32>(b, quint32(footer.size()));
    return b + "PAR1";
}
}

class TestInspector : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;

    QString write(const QString &name, const QByteArray &data)
    {
        const QString path = m_dir.filePath(name);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(data) != data.size())
            qFatal("cannot write %s", qPrintable(path));
        return path;
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        // DuckDB, loaded for Parquet rows, looks for extensions under HOME.
        for (const char *var : {"HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME"}) {
            const QString dir = m_dir.filePath(QString::fromLatin1(var));
            QVERIFY(QDir().mkpath(dir));
            qputenv(var, QFile::encodeName(dir));
        }
    }

    void csvSniffsDelimiter_data();
    void csvSniffsDelimiter();
    void csvColumnStats();
    void csvQuotes();
    void csvCrlf();
    void csvMaxRows();
    void csvEmpty();
    void jsonArrayOfObjects();
    void jsonOtherDocument();
    void jsonInvalid();
    void jsonLines();
    void dispatch();
    void dispatchSecrets();
    void images();
    void folder();
    void safetensors();
    void safetensorsInvalid();
    void gguf_data();
    void gguf();
    void ggufInvalid();
    void onnx();
    void parquet_data();
    void parquet();
    void parquetMaxColumns();
    void parquetMalformedFile_data();
    void parquetMalformedFile();
    void parquetMalformedFooter_data();
    void parquetMalformedFooter();
    void parquetTruncatedFooter();
    void parquetMutatedFooter();
    void parquetRows();
};

void TestInspector::csvSniffsDelimiter_data()
{
    QTest::addColumn<QByteArray>("data");
    QTest::addColumn<QString>("delimiter");
    QTest::newRow("comma") << QByteArrayLiteral("a,b,c\n1,2,3\n") << u","_s;
    QTest::newRow("semicolon") << QByteArrayLiteral("a;b;c\n1,5;2;3\n") << u";"_s;
    QTest::newRow("tab") << QByteArrayLiteral("a\tb\tc\n1\t2\t3\n") << u"\t"_s;
    QTest::newRow("pipe") << QByteArrayLiteral("a|b|c\n1|2|3\n") << u"|"_s;
    QTest::newRow("single column") << QByteArrayLiteral("a\n1\n") << u","_s;
}

void TestInspector::csvSniffsDelimiter()
{
    QFETCH(QByteArray, data);
    QFETCH(QString, delimiter);
    const QVariantMap t = Inspector::inspectCsv(write(u"sniff.csv"_s, data), QChar(), {});
    QCOMPARE(t.value(u"kind"_s).toString(), u"table"_s);
    QCOMPARE(t.value(u"delimiter"_s).toString(), delimiter);
    QCOMPARE(column(t, 0).value(u"name"_s).toString(), u"a"_s);
    QCOMPARE(t.value(u"totalRows"_s).toDouble(), 1.0);
}

void TestInspector::csvColumnStats()
{
    const QByteArray data = "name,age,score,active,joined,note\n"
                            "Ana,31,9.5,true,2024-01-02,\n"
                            "Bea,,7,false,2023-05-06T10:00:00Z,NA\n"
                            "Cai,25,1e2,TRUE,2022-12-31,x\n";
    const QVariantMap t = Inspector::inspectCsv(write(u"stats.csv"_s, data), QChar(), {});
    QCOMPARE(t.value(u"format"_s).toString(), u"csv"_s);
    QCOMPARE(t.value(u"totalRows"_s).toDouble(), 3.0);
    QCOMPARE(t.value(u"statsSample"_s).toInt(), 3);

    const QVariantMap name = column(t, 0), age = column(t, 1), score = column(t, 2), active = column(t, 3), joined = column(t, 4),
                      note = column(t, 5);
    QCOMPARE(name.value(u"type"_s).toString(), u"string"_s);
    QCOMPARE(name.value(u"min"_s).toString(), u"Ana"_s);
    QCOMPARE(name.value(u"max"_s).toString(), u"Cai"_s);
    QCOMPARE(age.value(u"type"_s).toString(), u"int"_s);
    QCOMPARE(age.value(u"nulls"_s).toInt(), 1);
    QCOMPARE(age.value(u"min"_s).toString(), u"25"_s);
    QCOMPARE(age.value(u"max"_s).toString(), u"31"_s);
    QCOMPARE(score.value(u"type"_s).toString(), u"float"_s);
    QCOMPARE(score.value(u"min"_s).toString(), u"7"_s);
    QCOMPARE(score.value(u"max"_s).toString(), u"100"_s);
    QCOMPARE(active.value(u"type"_s).toString(), u"bool"_s);
    QCOMPARE(joined.value(u"type"_s).toString(), u"date"_s);
    QCOMPARE(note.value(u"type"_s).toString(), u"string"_s);
    QCOMPARE(note.value(u"nulls"_s).toInt(), 2);

    QCOMPARE(row(t, 0).value(0).toString(), u"Ana"_s);
    QVERIFY(row(t, 1).value(1).isNull());
}

void TestInspector::csvQuotes()
{
    const QByteArray data = "a,b\n\"x, y\",\"he said \"\"hi\"\"\"\n\"multi\nline\",2\n";
    const QVariantMap t = Inspector::inspectCsv(write(u"quotes.csv"_s, data), QChar(), {});
    QCOMPARE(t.value(u"rows"_s).toList().size(), 2);
    QCOMPARE(row(t, 0).value(0).toString(), u"x, y"_s);
    QCOMPARE(row(t, 0).value(1).toString(), u"he said \"hi\""_s);
    QCOMPARE(row(t, 1).value(0).toString(), u"multi\nline"_s);
}

void TestInspector::csvCrlf()
{
    const QVariantMap t = Inspector::inspectCsv(write(u"crlf.csv"_s, "a,b\r\n1,2\r\n3,4\r\n"), QChar(), {});
    QCOMPARE(t.value(u"rows"_s).toList().size(), 2);
    QCOMPARE(row(t, 1).value(1).toString(), u"4"_s);
    QCOMPARE(column(t, 1).value(u"type"_s).toString(), u"int"_s);
}

void TestInspector::csvMaxRows()
{
    QByteArray data = "n\n";
    for (int i = 0; i < 10; ++i)
        data += QByteArray::number(i) + '\n';
    Inspector::Options opts;
    opts.maxRows = 3;
    const QVariantMap t = Inspector::inspectCsv(write(u"many.csv"_s, data), QChar(), opts);
    QCOMPARE(t.value(u"rows"_s).toList().size(), 3);
    QCOMPARE(t.value(u"statsSample"_s).toInt(), 3);
    QCOMPARE(t.value(u"totalRows"_s).toDouble(), 10.0);
    QCOMPARE(column(t, 0).value(u"max"_s).toString(), u"2"_s);
}

void TestInspector::csvEmpty()
{
    const QVariantMap t = Inspector::inspectCsv(write(u"empty.csv"_s, {}), QChar(), {});
    QCOMPARE(t.value(u"kind"_s).toString(), u"table"_s);
    QVERIFY(t.value(u"columns"_s).toList().isEmpty());
    QCOMPARE(t.value(u"totalRows"_s).toInt(), 0);
}

void TestInspector::jsonArrayOfObjects()
{
    const QVariantMap t = Inspector::inspectJson(write(u"array.json"_s, R"([{"a": 1, "b": "x"}, {"a": 2.5, "c": true}, {"a": null, "d": [1, 2]}])"), {});
    QCOMPARE(t.value(u"kind"_s).toString(), u"table"_s);
    QCOMPARE(t.value(u"format"_s).toString(), u"json"_s);
    QCOMPARE(t.value(u"totalRows"_s).toDouble(), 3.0);
    QCOMPARE(column(t, 0).value(u"name"_s).toString(), u"a"_s);
    QCOMPARE(column(t, 0).value(u"type"_s).toString(), u"float"_s);
    QCOMPARE(column(t, 0).value(u"nulls"_s).toInt(), 1);
    QCOMPARE(column(t, 1).value(u"nulls"_s).toInt(), 2);
    QCOMPARE(column(t, 2).value(u"type"_s).toString(), u"bool"_s);
    QCOMPARE(row(t, 2).value(3).toString(), u"[1,2]"_s);
}

void TestInspector::jsonOtherDocument()
{
    const QVariantMap obj = Inspector::inspectJson(write(u"object.json"_s, R"({"k": [1, 2, 3]})"), {});
    QCOMPARE(obj.value(u"kind"_s).toString(), u"text"_s);
    QCOMPARE(obj.value(u"language"_s).toString(), u"JSON"_s);
    QVERIFY(obj.value(u"text"_s).toString().contains(u"\"k\""_s));

    const QVariantMap mixed = Inspector::inspectJson(write(u"mixed.json"_s, R"([{"a": 1}, 2])"), {});
    QCOMPARE(mixed.value(u"kind"_s).toString(), u"text"_s);
}

void TestInspector::jsonInvalid()
{
    const QVariantMap t = Inspector::inspectJson(write(u"broken.json"_s, R"({"a": )"), {});
    QCOMPARE(t.value(u"kind"_s).toString(), u"text"_s);
    QVERIFY(t.value(u"warning"_s).toString().startsWith(u"Invalid JSON"_s));
    QCOMPARE(t.value(u"text"_s).toString(), uR"({"a": )"_s);
}

void TestInspector::jsonLines()
{
    const QVariantMap t = Inspector::inspectJsonLines(write(u"rows.jsonl"_s, "{\"a\": 1}\n\n[1, 2]\n{\"a\": 2, \"b\": \"y\"}\n"), {});
    QCOMPARE(t.value(u"kind"_s).toString(), u"table"_s);
    QCOMPARE(t.value(u"format"_s).toString(), u"jsonl"_s);
    QCOMPARE(t.value(u"rows"_s).toList().size(), 2);
    QCOMPARE(t.value(u"statsSample"_s).toInt(), 2);
    QCOMPARE(t.value(u"warning"_s).toString(), u"1 lines are not JSON objects"_s);
    QCOMPARE(column(t, 0).value(u"max"_s).toString(), u"2"_s);
    QCOMPARE(column(t, 1).value(u"nulls"_s).toInt(), 1);
}

void TestInspector::dispatch()
{
    QCOMPARE(Inspector::inspect(write(u"d.tsv"_s, "a,b\tc\n1,2\t3\n")).value(u"delimiter"_s).toString(), u"\t"_s);
    QCOMPARE(Inspector::inspect(write(u"d.psv"_s, "a,b|c\n1,2|3\n")).value(u"delimiter"_s).toString(), u"|"_s);
    QCOMPARE(Inspector::inspect(write(u"d.ndjson"_s, "{\"a\": 1}\n")).value(u"format"_s).toString(), u"jsonl"_s);
    QCOMPARE(Inspector::inspect(write(u"d.json"_s, "[{\"a\": 1}]")).value(u"format"_s).toString(), u"json"_s);
    QCOMPARE(Inspector::inspect(write(u"d.md"_s, "# Title\n")).value(u"kind"_s).toString(), u"markdown"_s);
    QCOMPARE(Inspector::inspect(write(u"d.pt"_s, "not a pickle")).value(u"format"_s).toString(), u"pickle"_s);
    QCOMPARE(Inspector::inspect(write(u"d.bin"_s, QByteArray("\x01\x00\x02", 3))).value(u"kind"_s).toString(), u"binary"_s);

    const QVariantMap text = Inspector::inspect(write(u"d.txt"_s, "hello\n"));
    QCOMPARE(text.value(u"kind"_s).toString(), u"text"_s);
    QCOMPARE(text.value(u"text"_s).toString(), u"hello\n"_s);
    QCOMPARE(text.value(u"size"_s).toDouble(), 6.0);
    QCOMPARE(text.value(u"path"_s).toString(), m_dir.filePath(u"d.txt"_s));

    Inspector::Options opts;
    opts.maxTextBytes = 4;
    const QVariantMap cut = Inspector::inspect(m_dir.filePath(u"d.txt"_s), opts);
    QCOMPARE(cut.value(u"text"_s).toString(), u"hell"_s);
    QVERIFY(cut.value(u"truncated"_s).toBool());

    QCOMPARE(Inspector::inspect(m_dir.filePath(u"missing.txt"_s)).value(u"kind"_s).toString(), u"error"_s);
}

void TestInspector::images()
{
    QImage img(37, 21, QImage::Format_RGB32);
    img.fill(Qt::red);
    img.setText(u"Comment"_s, QString(300, u'x')); // a segment to skip before a JPEG's frame header
    for (const char *format : {"png", "jpeg", "bmp"}) {
        const QString path = m_dir.filePath(u"i."_s + QString::fromLatin1(format));
        QVERIFY2(img.save(path, format), format);
        const QVariantMap m = Inspector::inspect(path);
        QCOMPARE(m.value(u"kind"_s).toString(), u"image"_s);
        QCOMPARE(m.value(u"width"_s).toInt(), 37);
        QCOMPARE(m.value(u"height"_s).toInt(), 21);
        QCOMPARE(m.value(u"format"_s).toString(), QString::fromLatin1(format).toUpper());
    }

    auto webp = [](const QByteArray &chunk, const QByteArray &payload) {
        QByteArray b = "RIFF" + QByteArray(4, '\0') + "WEBP" + chunk + QByteArray(4, '\0') + payload;
        return b + QByteArray(40 - b.size(), '\0');
    };
    QByteArray vp8x(4, '\0'), vp8l(1, '\x2f'), vp8 = QByteArray("\0\0\0\x9d\x01\x2a", 6), gif = "GIF89a";
    for (int v : {300 - 1, 200 - 1})
        vp8x += QByteArray(1, char(v & 0xff)) + char(v >> 8) + '\0';
    put<quint32>(vp8l, (300 - 1) | (200 - 1) << 14);
    put<quint16>(vp8, 300);
    put<quint16>(vp8, 200);
    put<quint16>(gif, 300);
    put<quint16>(gif, 200);
    const QList<std::pair<QString, QByteArray>> crafted{{u"x.webp"_s, webp("VP8X", vp8x)}, {u"l.webp"_s, webp("VP8L", vp8l)},
                                                        {u"y.webp"_s, webp("VP8 ", vp8)}, {u"g.gif"_s, gif + QByteArray(8, '\0')}};
    for (const auto &[name, data] : crafted) {
        const QVariantMap m = Inspector::inspect(write(name, data));
        QCOMPARE(m.value(u"width"_s).toInt(), 300);
        QCOMPARE(m.value(u"height"_s).toInt(), 200);
        QCOMPARE(m.value(u"format"_s).toString(), name.endsWith(u"gif"_s) ? u"GIF"_s : u"WEBP"_s);
    }

    // Truncated or unknown headers give no size, unless the GUI's fallback knows the format.
    const QString svg = write(u"v.svg"_s, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"5\" height=\"6\"/>");
    for (const QString &path : {write(u"t.png"_s, "\x89PNG\r\n\x1a\n"), write(u"t.jpg"_s, "\xff\xd8\xff\xe0\x00"), svg}) {
        const QVariantMap m = Inspector::inspect(path);
        QCOMPARE(m.value(u"kind"_s).toString(), u"image"_s);
        QVERIFY(!m.contains(u"width"_s));
    }
    Inspector::imageFallback = [](const QString &) { return QVariantMap{{u"width"_s, 5}, {u"height"_s, 6}, {u"format"_s, u"SVG"_s}}; };
    const QVariantMap fallback = Inspector::inspect(svg);
    Inspector::imageFallback = nullptr;
    QCOMPARE(fallback.value(u"kind"_s).toString(), u"image"_s);
    QCOMPARE(fallback.value(u"width"_s).toInt(), 5);
}

void TestInspector::dispatchSecrets()
{
    const QVariantMap env = Inspector::inspect(write(u".env"_s, "DEBUG=1\n"));
    QCOMPARE(env.value(u"secret"_s).toString(), u"sensitive file name"_s);

    const QVariantMap token = Inspector::inspect(write(u"notes.txt"_s, "token: " + QByteArray("hf_") + QByteArray(30, 'z') + '\n'));
    QCOMPARE(token.value(u"secret"_s).toString(), u"Hugging Face token"_s);

    const QVariantMap example = Inspector::inspect(write(u".env.example"_s, "DEBUG=1\n"));
    QVERIFY(!example.contains(u"secret"_s));

    const QVariantMap binary = Inspector::inspect(write(u"blob.bin"_s, QByteArray(1, '\0') + "hf_" + QByteArray(30, 'z')));
    QCOMPARE(binary.value(u"kind"_s).toString(), u"binary"_s);
    QVERIFY(!binary.contains(u"secret"_s));
}

void TestInspector::folder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkdir(u"src"_s));
    for (const auto &[name, data] : {std::pair{"CMakeLists.txt", "project(x)\n"}, {"pyproject.toml", "[project]\n"}, {"README.md", "# Hi\n"}}) {
        QFile f(dir.filePath(QString::fromLatin1(name)));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }
    const QVariantMap t = Inspector::inspect(dir.path());
    QCOMPARE(t.value(u"kind"_s).toString(), u"folder"_s);
    QCOMPARE(t.value(u"dirs"_s).toInt(), 1);
    QCOMPARE(t.value(u"files"_s).toInt(), 3);
    QCOMPARE(t.value(u"project"_s).toStringList(), (QStringList{u"Python"_s, u"CMake/C++"_s}));
    QCOMPARE(t.value(u"readme"_s).toString(), u"# Hi\n"_s);
}

void TestInspector::safetensors()
{
    const QJsonObject header{
        {u"__metadata__"_s, QJsonObject{{u"format"_s, u"pt"_s}}},
        {u"w"_s, QJsonObject{{u"dtype"_s, u"F16"_s}, {u"shape"_s, QJsonArray{2, 3}}, {u"data_offsets"_s, QJsonArray{0, 12}}}},
        {u"b"_s, QJsonObject{{u"dtype"_s, u"F32"_s}, {u"shape"_s, QJsonArray{3}}, {u"data_offsets"_s, QJsonArray{12, 24}}}},
    };
    const QByteArray json = QJsonDocument(header).toJson(QJsonDocument::Compact);
    QByteArray file;
    put<quint64>(file, quint64(json.size()));
    file += json + QByteArray(24, '\0');

    const QVariantMap m = Inspector::inspect(write(u"tiny.safetensors"_s, file));
    QCOMPARE(m.value(u"kind"_s).toString(), u"model"_s);
    QCOMPARE(m.value(u"format"_s).toString(), u"safetensors"_s);
    QCOMPARE(m.value(u"params"_s).toDouble(), 9.0);
    QCOMPARE(field(m, u"Tensors"_s).toInt(), 2);
    QCOMPARE(field(m, u"Parameters"_s).toString(), u"9"_s);
    QCOMPARE(field(m, u"Types"_s).toString(), u"F16 67% · F32 33%"_s);
    QCOMPARE(field(m, u"format"_s).toString(), u"pt"_s);
    const QVariantList tensors = m.value(u"tensors"_s).toList();
    QCOMPARE(tensors.size(), 2);
    QCOMPARE(tensors.at(1).toMap().value(u"shape"_s).toString(), u"[2, 3]"_s);
}

void TestInspector::safetensorsInvalid()
{
    QCOMPARE(Inspector::inspectSafetensors(write(u"short.safetensors"_s, "abc")).value(u"msg"_s).toString(), u"Incomplete header"_s);
    QByteArray zero;
    put<quint64>(zero, 0);
    QCOMPARE(Inspector::inspectSafetensors(write(u"zero.safetensors"_s, zero)).value(u"msg"_s).toString(), u"Invalid safetensors header"_s);
}

void TestInspector::gguf_data()
{
    QTest::addColumn<quint32>("version");
    QTest::newRow("v2") << 2u;
    QTest::newRow("v3") << 3u;
}

void TestInspector::gguf()
{
    QFETCH(quint32, version);
    Gguf g;
    g.string("general.architecture", "llama")
        .string("general.name", "Tiny")
        .u32("general.file_type", 15)
        .u32("llama.context_length", 2048)
        .u32("llama.block_count", 2)
        .f32("llama.rope.freq_base", 10000.0f)
        .strings("tokenizer.ggml.tokens", {"<s>", "</s>"})
        .i32s("tokenizer.ggml.token_type", 3)
        .string("tokenizer.ggml.model", "gpt2")
        .tensor("token_embd.weight", {4, 2}, 0)
        .tensor("blk.0.attn_q.weight", {8}, 12);

    const QVariantMap m = Inspector::inspect(write(u"tiny.gguf"_s, g.bytes(version)));
    QCOMPARE(m.value(u"kind"_s).toString(), u"model"_s);
    QCOMPARE(m.value(u"format"_s).toString(), u"gguf"_s);
    QCOMPARE(field(m, u"Format"_s).toString(), u"GGUF v%1"_s.arg(version));
    QCOMPARE(field(m, u"Name"_s).toString(), u"Tiny"_s);
    QCOMPARE(field(m, u"Architecture"_s).toString(), u"llama"_s);
    QCOMPARE(field(m, u"Quantization"_s).toString(), u"Q4_K_M"_s);
    QCOMPARE(field(m, u"Context"_s).toUInt(), 2048u);
    QCOMPARE(field(m, u"Layers"_s).toUInt(), 2u);
    QCOMPARE(field(m, u"Tokenizer"_s).toString(), u"gpt2"_s);
    QCOMPARE(field(m, u"Tensors"_s).toDouble(), 2.0);
    QCOMPARE(field(m, u"Parameters"_s).toString(), u"16"_s);
    QCOMPARE(field(m, u"Tensor types"_s).toString(), u"F32 50% · Q4_K 50%"_s);
    QCOMPARE(m.value(u"params"_s).toDouble(), 16.0);
    const QVariantList tensors = m.value(u"tensors"_s).toList();
    QCOMPARE(tensors.size(), 2);
    QCOMPARE(tensors.at(0).toMap().value(u"shape"_s).toString(), u"[4, 2]"_s);
    QCOMPARE(tensors.at(1).toMap().value(u"dtype"_s).toString(), u"Q4_K"_s);
}

void TestInspector::ggufInvalid()
{
    QCOMPARE(Inspector::inspectGguf(write(u"magic.gguf"_s, "GGML\x03\0\0\0")).value(u"msg"_s).toString(), u"Not a GGUF file"_s);
    QCOMPARE(Inspector::inspectGguf(write(u"v1.gguf"_s, Gguf().bytes(1))).value(u"msg"_s).toString(), u"GGUF v1 is not supported"_s);

    // A file cut inside the tensor table still shows the metadata but no parameter count.
    Gguf g;
    g.string("general.name", "Cut").tensor("t", {4}, 0);
    const QVariantMap cut = Inspector::inspectGguf(write(u"cut.gguf"_s, g.bytes(3).chopped(6)));
    QCOMPARE(cut.value(u"kind"_s).toString(), u"model"_s);
    QCOMPARE(field(cut, u"Name"_s).toString(), u"Cut"_s);
    QVERIFY(!field(cut, u"Parameters"_s).isValid());
}

void TestInspector::onnx()
{
    const QByteArray model = pbInt(1, 8) + pbBytes(2, "pytorch") + pbBytes(3, "2.4.0") + pbBytes(4, "ai.test") + pbInt(5, 3)
                             + pbBytes(6, "tiny test model") + pbBytes(7, QByteArray(5000, '\x01')) + pbBytes(8, pbInt(2, 17))
                             + pbBytes(8, pbBytes(1, "com.microsoft") + pbInt(2, 1));
    const QVariantMap m = Inspector::inspect(write(u"tiny.onnx"_s, model));
    QCOMPARE(m.value(u"kind"_s).toString(), u"model"_s);
    QCOMPARE(m.value(u"format"_s).toString(), u"onnx"_s);
    QCOMPARE(field(m, u"IR version"_s).toDouble(), 8.0);
    QCOMPARE(field(m, u"Producer"_s).toString(), u"pytorch"_s);
    QCOMPARE(field(m, u"Producer version"_s).toString(), u"2.4.0"_s);
    QCOMPARE(field(m, u"Domain"_s).toString(), u"ai.test"_s);
    QCOMPARE(field(m, u"Model version"_s).toDouble(), 3.0);
    QCOMPARE(field(m, u"Description"_s).toString(), u"tiny test model"_s);
    QCOMPARE(field(m, u"Opsets"_s).toString(), u"ai.onnx 17, com.microsoft 1"_s);
}

void TestInspector::parquet_data()
{
    QTest::addColumn<QString>("file");
    QTest::addColumn<QStringList>("fields"); // row groups, compression, created by, version, total rows
    QTest::addColumn<QStringList>("columns"); // name|type|nulls|min|max, empty when absent

    // The same values Apache Arrow 26 gave, except that nested files now get statistics for their single-leaf columns,
    // UUIDs are named uuid instead of fixed_size_binary[16] and maps lose Arrow's field name suffix.
    QTest::newRow("pyarrow") << u"pyarrow.parquet"_s
                             << QStringList{u"3"_s, u"snappy"_s, u"parquet-cpp-arrow version 26.0.1"_s, u"2.x"_s, u"5"_s}
                             << QStringList{u"id|int64|1|1|9"_s,
                                            u"name|string|1|a|zz"_s,
                                            u"u|uint64|0|0|18446744073709551615"_s,
                                            u"f|float|1|-1.25|3"_s,
                                            u"ts|timestamp[ns, tz=UTC]|1|1970-01-01 00:00:00.000000000Z|2021-05-06 07:08:09.000000000Z"_s,
                                            u"vals|list<element: int32>|2|1|4"_s};
    QTest::newRow("duckdb") << u"duckdb.parquet"_s
                            << QStringList{u"1"_s, u"zstd"_s, u"DuckDB version v2.0.1 (build 8d78114e90)"_s, u"1.0"_s, u"3"_s}
                            << QStringList{u"id|int64|1|3|7"_s,
                                           u"name|string|0|a|c"_s,
                                           u"price|decimal128(10, 2)|0|-3.25|100.00"_s,
                                           u"big|decimal128(38, 4)|0|-1.5000|12345678901234567890.1234"_s,
                                           u"day|date32[day]|0|1999-12-31|2030-06-15"_s,
                                           u"ts|timestamp[us]|0|1999-12-31 23:59:59.000000|2030-06-15 12:00:00.000000"_s,
                                           u"tstz|timestamp[us, tz=UTC]|1|1999-12-31 23:59:59.000000Z|2024-01-02 03:04:05.000000Z"_s,
                                           u"flag|bool|1|false|true"_s,
                                           u"ratio|double|0|-2|1e+10"_s,
                                           u"small|int8|1|-5|7"_s,
                                           u"u|uint32|0|1|4000000000"_s,
                                           u"t|time64[us]|1|00:00:00.000000|10:11:12.500000"_s,
                                           u"tags|list<element: string>|2|x|y"_s,
                                           u"point|struct<x: int32, y: int32>|||"_s,
                                           u"m|map<string, int32>|||"_s,
                                           u"uid|uuid|1|00000000-0000-0000-0000-000000000001|00000000-0000-0000-0000-000000000002"_s,
                                           u"data|binary|1|00|aa01"_s};
}

void TestInspector::parquet()
{
    QFETCH(QString, file);
    QFETCH(QStringList, fields);
    QFETCH(QStringList, columns);
    const QVariantMap t = Inspector::inspect(write(file, fixture(file)));
    QCOMPARE(t.value(u"kind"_s).toString(), u"table"_s);
    QCOMPARE(t.value(u"format"_s).toString(), u"parquet"_s);
    QVERIFY(t.value(u"exactStats"_s).toBool());
    QCOMPARE(QStringList({field(t, u"Row groups"_s).toString(), field(t, u"Compression"_s).toString(), field(t, u"Created by"_s).toString(),
                          field(t, u"Version"_s).toString(), t.value(u"totalRows"_s).toString()}),
             fields);
    QCOMPARE(t.value(u"columns"_s).toList().size(), columns.size());
    for (int i = 0; i < columns.size(); ++i) {
        const QVariantMap c = column(t, i);
        const QString got = QStringList{c.value(u"name"_s).toString(), c.value(u"type"_s).toString(), c.value(u"nulls"_s).toString(),
                                        c.value(u"min"_s).toString(), c.value(u"max"_s).toString()}
                                .join(u'|');
        QCOMPARE(got, columns[i]);
        QVERIFY(c.value(u"nullable"_s).toBool());
    }
}

void TestInspector::parquetMaxColumns()
{
    Inspector::Options opts;
    opts.maxColumns = 2;
    const QVariantMap t = Inspector::parquetFooter(footerOf(fixture(u"duckdb.parquet"_s)), opts);
    QCOMPARE(t.value(u"columns"_s).toList().size(), 2);
    QCOMPARE(column(t, 1).value(u"max"_s).toString(), u"c"_s);

    const QVariantMap m = Inspector::parquetFooter(minimalFooter(), {});
    QCOMPARE(m.value(u"kind"_s).toString(), u"table"_s);
    QCOMPARE(m.value(u"totalRows"_s).toDouble(), 7.0);
    QCOMPARE(column(m, 0).value(u"type"_s).toString(), u"int32"_s);
    QCOMPARE(field(m, u"Row groups"_s).toInt(), 0);
}

void TestInspector::parquetMalformedFile_data()
{
    QTest::addColumn<QByteArray>("data");
    QTest::addColumn<QString>("msg");
    const QByteArray real = fixture(u"pyarrow.parquet"_s);
    const QString notParquet = u"Not a Parquet file."_s, malformed = u"Malformed Parquet footer."_s;
    QTest::newRow("empty") << QByteArray() << notParquet;
    QTest::newRow("magic only") << QByteArray("PAR1") << notParquet;
    QTest::newRow("two magics") << QByteArray("PAR1PAR1") << notParquet;
    QTest::newRow("no head magic") << QByteArray("XXXX" + real.mid(4)) << notParquet;
    QTest::newRow("no tail magic") << QByteArray(real.chopped(1) + 'X') << notParquet;
    QTest::newRow("encrypted") << QByteArray("PARE" + real.mid(4, real.size() - 8) + "PARE") << u"Encrypted Parquet files are not supported."_s;
    QTest::newRow("zero length") << QByteArray("PAR1\0\0\0\0PAR1", 12) << malformed;
    QTest::newRow("length past the start") << parquetFile(minimalFooter()).replace(4 + minimalFooter().size(), 4, "\xff\xff\x00\x00") << malformed;
    QTest::newRow("length 4 GiB") << QByteArray("PAR1\xff\xff\xff\xffPAR1") << malformed;
    QTest::newRow("cut before the footer end") << QByteArray(real.left(real.size() - 9) + real.right(8)) << malformed;
    QTest::newRow("garbage footer") << parquetFile(QByteArray(64, '\xab')) << malformed;
}

void TestInspector::parquetMalformedFile()
{
    QFETCH(QByteArray, data);
    QFETCH(QString, msg);
    const QVariantMap t = Inspector::inspect(write(u"bad.parquet"_s, data));
    QCOMPARE(t.value(u"kind"_s).toString(), u"error"_s);
    QCOMPARE(t.value(u"msg"_s).toString(), msg);
}

void TestInspector::parquetMalformedFooter_data()
{
    QTest::addColumn<QByteArray>("footer");
    const QByteArray root = thBin(4, "schema") + thI32(1, 1) + thStop;
    const QByteArray x = thBin(4, "x") + thStop;
    QTest::newRow("empty") << QByteArray();
    QTest::newRow("no schema") << thStop;
    QTest::newRow("no stop") << minimalFooter().chopped(1);
    QTest::newRow("empty schema") << QByteArray(thList(2, 0, 12) + thStop);
    QTest::newRow("schema of ints") << QByteArray(thList(2, 1, 5) + varint(2) + thStop);
    QTest::newRow("too many children") << QByteArray(thList(2, 1, 12) + thBin(4, "schema") + thI32(1, 5) + thStop + thStop);
    QTest::newRow("negative children") << QByteArray(thList(2, 2, 12) + thBin(4, "schema") + thI32(1, 1) + thStop + thBin(4, "x") + thI32(1, -1) + thStop + thStop);
    QTest::newRow("extra elements") << QByteArray(thList(2, 3, 12) + root + x + x + thStop);
    QTest::newRow("row groups first") << QByteArray(thList(4, 0, 12) + '\xe9' + '\x0c' + thStop);
    QTest::newRow("list count past the end") << QByteArray(thList(2, 15, 12) + varint(quint64(1) << 40) + thStop);
    QTest::newRow("string past the end") << QByteArray(thList(2, 1, 12) + char(4 << 4 | 8) + varint(1u << 30) + "abc");
    QTest::newRow("endless varint") << QByteArray(thI32(1, 0).left(1) + QByteArray(16, '\xff') + thStop);
    QTest::newRow("deep structs") << QByteArray(100000, char(1 << 4 | 12));
    QTest::newRow("deep lists") << QByteArray(thList(9, 1, 9).left(1) + QByteArray(100000, char(1 << 4 | 9)));
    QByteArray deepSchema = thBin(4, "schema") + thI32(1, 1) + thStop;
    for (int i = 0; i < 200; ++i)
        deepSchema += thBin(4, "g") + thI32(1, 1) + thStop;
    QTest::newRow("deep schema") << QByteArray(thList(2, 15, 12) + varint(201) + deepSchema + thBin(4, "leaf") + thStop + thStop);
    QTest::newRow("map past the end") << QByteArray(char(7 << 4 | 11) + varint(1u << 30) + char(0x55) + thStop);
    QTest::newRow("unknown type") << QByteArray(char(7 << 4 | 13) + thStop);
}

void TestInspector::parquetMalformedFooter()
{
    QFETCH(QByteArray, footer);
    const QVariantMap t = Inspector::parquetFooter(footer, {});
    QCOMPARE(t.value(u"kind"_s).toString(), u"error"_s);
}

void TestInspector::parquetTruncatedFooter()
{
    for (const QString &name : {u"duckdb.parquet"_s, u"pyarrow.parquet"_s}) {
        const QByteArray footer = footerOf(fixture(name));
        QCOMPARE(Inspector::parquetFooter(footer, {}).value(u"kind"_s).toString(), u"table"_s);
        for (qsizetype n = 0; n < footer.size(); ++n)
            if (Inspector::parquetFooter(footer.left(n), {}).value(u"kind"_s) != "error"_L1)
                QFAIL(qPrintable(u"%1 cut at %2 bytes was accepted"_s.arg(name).arg(n)));
    }
}

// Random mutations of real footers, with a fixed seed so a failure reproduces: no crash, no hang, a table or an error.
void TestInspector::parquetMutatedFooter()
{
    const QList<QByteArray> seeds{footerOf(fixture(u"duckdb.parquet"_s)), footerOf(fixture(u"pyarrow.parquet"_s))};
    static const QByteArray interesting[] = {QByteArray(1, '\0'), "\x7f", "\x80", "\xff\xff\xff\xff\x0f", "\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01", "\x1c", "\x19\xfc"};
    QRandomGenerator rng(28);
    int tables = 0;
    for (int i = 0; i < 20000; ++i) {
        QByteArray b = seeds[i % seeds.size()];
        for (int m = rng.bounded(1, 9); m > 0 && !b.isEmpty(); --m) {
            const int at = rng.bounded(int(b.size()));
            switch (rng.bounded(5)) {
            case 0:
                b[at] = char(rng.bounded(256));
                break;
            case 1:
                b[at] = char(b[at] ^ (1 << rng.bounded(8)));
                break;
            case 2:
                b.insert(at, char(rng.bounded(256)));
                break;
            case 3:
                b.remove(at, rng.bounded(1, 16));
                break;
            default: {
                const QByteArray &v = interesting[rng.bounded(int(std::size(interesting)))];
                b.replace(at, v.size(), v);
            }
            }
        }
        const QString kind = Inspector::parquetFooter(b, {}).value(u"kind"_s).toString();
        QVERIFY2(kind == "table"_L1 || kind == "error"_L1, qPrintable(QString::number(i)));
        tables += kind == "table"_L1;
    }
    QVERIFY(tables > 0);
}

// Needs DuckDB; tst_inspector_noduckdb runs it with FUIN_DUCKDB_LIBRARY pointing nowhere for the note instead.
void TestInspector::parquetRows()
{
    // A literal glob in the name must not read the decoy that the pattern would match (no * or ?, which Windows forbids).
    const QString path = write(u"it's a[1].parquet"_s, fixture(u"pyarrow.parquet"_s));
    write(u"it's a1.parquet"_s, fixture(u"duckdb.parquet"_s));

    Inspector::Options lazy;
    lazy.parquetRows = false;
    const QVariantMap footerOnly = Inspector::inspect(path, lazy);
    QVERIFY(!footerOnly.contains(u"rows"_s) && !footerOnly.contains(u"rowsNote"_s));

    const QVariantMap t = Inspector::inspect(path);
    QCOMPARE(t.value(u"kind"_s).toString(), u"table"_s);
    if (t.contains(u"rowsNote"_s)) {
        QVERIFY(!t.contains(u"rows"_s));
        QVERIFY(t.value(u"rowsNote"_s).toString().startsWith(u"Install DuckDB"_s));
        if (!qEnvironmentVariableIsSet("FUIN_DUCKDB_LIBRARY"))
            QSKIP("DuckDB (libduckdb) is not installed");
        return;
    }
    QCOMPARE(t.value(u"rows"_s).toList().size(), 5);
    QCOMPARE(row(t, 0).value(0).toString(), u"3"_s);
    QCOMPARE(row(t, 0).value(1).toString(), u"b"_s);
    QCOMPARE(row(t, 0).value(5).toString(), u"[1, 2]"_s);
    QVERIFY(row(t, 1).value(0).isNull());
    QCOMPARE(row(t, 1).value(2).toString(), u"18446744073709551615"_s);
    QVERIFY(row(t, 2).value(3).isNull());

    Inspector::Options small;
    small.maxRows = 2;
    small.maxColumns = 3;
    const QVariantMap s = Inspector::parquetRows(path, small);
    QCOMPARE(s.value(u"rows"_s).toList().size(), 2);
    QCOMPARE(row(s, 1).size(), 3);

    const QVariantMap bad = Inspector::parquetRows(write(u"bad.parquet"_s, "PAR1 not really PAR1"), {});
    QVERIFY(!bad.contains(u"rows"_s));
    QVERIFY(bad.value(u"rowsNote"_s).toString().startsWith(u"DuckDB could not read the rows: "_s));
}

QTEST_GUILESS_MAIN(TestInspector)
#include "tst_inspector.moc"
