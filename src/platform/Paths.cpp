// SPDX-License-Identifier: MIT
#include "Paths.h"

#include <QCoreApplication>
#include <QDir>
#include <QRegularExpression>

namespace platform::paths {

namespace {

QString qtForm(const QString &path, Style style)
{
    return style == Style::Windows ? QString(path).replace(u'\\', u'/') : path;
}

// "C:" or "C:/…"; "C:name" is relative to drive C's current folder.
bool isDrive(const QString &p)
{
    return p.size() >= 2 && p[1] == u':' && p[0].unicode() < 128 && p[0].isLetter() && (p.size() == 2 || p[2] == u'/');
}

}

QString root(const QString &path, Style style)
{
    const QString p = qtForm(path, style);
    if (style == Style::Windows) {
        if (isDrive(p))
            return p.left(2) + u'/';
        if (p.startsWith(u"//")) {
            const qsizetype server = p.indexOf(u'/', 2);
            const qsizetype share = server < 0 ? -1 : p.indexOf(u'/', server + 1);
            return share < 0 ? p : p.left(share);
        }
    }
    return p.startsWith(u'/') ? QStringLiteral("/") : QString();
}

bool isRoot(const QString &path, Style style)
{
    const QString p = qtForm(path, style), r = root(p, style);
    return !r.isEmpty() && (p == r || p + u'/' == r || p == r + u'/');
}

QList<Crumb> crumbs(const QString &path, const QString &home, Style style)
{
    const QString p = qtForm(path, style), h = qtForm(home, style), r = root(p, style);
    if (r.isEmpty())
        return {};
    const Qt::CaseSensitivity cs = style == Style::Windows ? Qt::CaseInsensitive : Qt::CaseSensitive;
    const bool inHome = !h.isEmpty() && (p.compare(h, cs) == 0 || p.startsWith(h + u'/', cs));
    QString acc = inHome ? h : r;
    QString label = acc;
    if (!inHome) {
        if (label.size() > 1 && label.endsWith(u'/'))
            label.chop(1);
        if (style == Style::Windows)
            label.replace(u'/', u'\\');
    }
    QList<Crumb> out{{label, acc}};
    const QString rest = isDrive(p) && p.size() == 2 ? QString() : p.mid(acc.size());
    for (const QString &part : rest.split(u'/', Qt::SkipEmptyParts)) {
        if (!acc.endsWith(u'/'))
            acc += u'/';
        acc += part;
        out.append({part, acc});
    }
    return out;
}

QString nameError(const QString &name, Style style)
{
    if (name.isEmpty())
        return QCoreApplication::translate("Paths", "The name cannot be empty");
    if (name == u"." || name == u"..")
        return QCoreApplication::translate("Paths", "«%1» is not a valid name").arg(name);
    const QString forbidden = style == Style::Windows ? QStringLiteral("\\/:*?\"<>|") : QStringLiteral("/");
    for (const QChar c : name) {
        if (forbidden.contains(c))
            return QCoreApplication::translate("Paths", "The name cannot contain «%1»").arg(c);
        if (c.unicode() == 0 || (style == Style::Windows && c.unicode() < 32))
            return QCoreApplication::translate("Paths", "The name cannot contain control characters");
    }
    if (style == Style::Windows) {
        if (name.endsWith(u'.') || name.endsWith(u' '))
            return QCoreApplication::translate("Paths", "On Windows a name cannot end with a dot or a space");
        // Device names, also with an extension ("nul.txt" is the device too).
        static const QRegularExpression reserved(QStringLiteral(u"^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³]) *(\\..*)?$"),
                                                 QRegularExpression::CaseInsensitiveOption);
        if (reserved.match(name).hasMatch())
            return QCoreApplication::translate("Paths", "«%1» is a reserved name on Windows").arg(name);
    }
    return {};
}

QString toLongPath(const QString &path)
{
    // The prefix turns off Win32's own clean-up, so "." and ".." are resolved here.
    QString p = qtForm(path, Style::Windows);
    if (p.startsWith(u"//?/") || p.startsWith(u"//./"))
        return p.replace(u'/', u'\\');
    const QString r = root(p, Style::Windows);
    const bool drive = isDrive(p), unc = r.startsWith(u"//");
    if (!drive && !unc)
        return p.replace(u'/', u'\\');
    qsizetype from = r.size();
    while (from < p.size() && p[from] == u'/')
        ++from;
    p = (drive ? r : r + QLatin1Char('/')) + QDir::cleanPath(p.mid(from));
    return (unc ? QStringLiteral(u"\\\\?\\UNC\\") + p.mid(2) : QStringLiteral(u"\\\\?\\") + p).replace(u'/', u'\\');
}

QString fromLongPath(const QString &path)
{
    QString p = qtForm(path, Style::Windows);
    if (p.startsWith(u"//?/UNC/", Qt::CaseInsensitive))
        p.remove(2, 6);
    else if (p.startsWith(u"//?/"))
        p.remove(0, 4);
    return p;
}

}
