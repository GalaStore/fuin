// SPDX-License-Identifier: MIT
// Fūin — a keyboard-first, AI-aware file manager. This is the `fuin` command: it answers --version, --mcp and
// --context itself with Qt Core only, and hands everything else to the GUI executable (src/app/main.cpp).
#include "ai/ContextPacker.h"
#include "ai/McpServer.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string_view>

#ifdef Q_OS_WIN
#include <QProcess>

#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef FUIN_VERSION
#define FUIN_VERSION "0.3.1"
#endif

using namespace Qt::StringLiterals;

#ifdef Q_OS_WIN
// JSON-RPC and context packs are UTF-8 bytes: no CRLF translation or Ctrl+Z end of file on the pipes, and a console
// shows them as UTF-8 while we run (its code page belongs to the shell, so it is put back).
struct Utf8Stdio {
    const UINT cp = GetConsoleOutputCP();
    Utf8Stdio()
    {
        _setmode(_fileno(stdin), _O_BINARY);
        _setmode(_fileno(stdout), _O_BINARY);
        if (cp)
            SetConsoleOutputCP(CP_UTF8);
    }
    ~Utf8Stdio()
    {
        if (cp)
            SetConsoleOutputCP(cp);
    }
};
#endif

static int runHeadless(int argc, char **argv)
{
#ifdef Q_OS_WIN
    const Utf8Stdio stdio;
#endif
    // On Windows, Qt reads the arguments from the UTF-16 command line as long as argc and argv are the ones main got.
    QCoreApplication app(argc, argv);
    app.setApplicationName(u"fuin"_s);
    app.setApplicationVersion(QString::fromLatin1(FUIN_VERSION));
    QCommandLineParser p;
    p.addOption({u"mcp"_s, u"Run the MCP server on stdio."_s});
    p.addOption({u"context"_s, u"Print a context pack for the given paths."_s});
    p.addOption({u"format"_s, u"Context pack format: markdown | xml."_s, u"format"_s, u"markdown"_s});
    p.addPositionalArgument(u"paths"_s, u"Paths"_s);
    p.process(app);
    if (p.isSet(u"mcp"_s)) {
        McpServer server;
        return server.run();
    }
    QStringList paths = p.positionalArguments();
    if (paths.isEmpty())
        paths << QDir::currentPath();
    const auto r = ContextPacker::build(paths, p.value(u"format"_s));
    std::cout << r.text.toStdString();
    std::cerr << "≈ " << r.tokens << " tokens · " << r.included.size() << " files (" << r.summarized << " as schema) · " << r.skipped.size()
              << " skipped · " << r.secretsBlocked << " secrets blocked" << std::endl;
    return 0;
}

// Replaces this process with fuin-gui: next to us in a build tree, in libexec once installed (next to fuin.exe on Windows).
static int runGui(int argc, char **argv)
{
#ifndef Q_OS_WIN
    argc = 1; // QCoreApplication would take Qt's own options out of argv, which the GUI must still see.
#endif
    const QCoreApplication app(argc, argv);
    const QString dir = QCoreApplication::applicationDirPath();
    for (const QString &path : {dir + u"/fuin-gui"_s, QDir::cleanPath(dir + u'/' + QString::fromUtf8(FUIN_GUI_FROM_BINDIR))}) {
        if (!QFile::exists(path))
            continue;
        const QByteArray gui = QFile::encodeName(path);
#ifdef Q_OS_WIN
        // _execv neither quotes arguments with spaces nor replaces the process; the GUI has no console to share anyway.
        if (QProcess::startDetached(path, QCoreApplication::arguments().mid(1)))
            return 0;
        std::fprintf(stderr, "fuin: cannot start %s\n", gui.constData());
#else
        // The GUI gives this to agents (`fuin --mcp`) and starts it for new windows.
        QByteArray self = QFile::encodeName(QCoreApplication::applicationFilePath());
        argv[0] = self.data();
        execv(gui.constData(), argv);
        std::fprintf(stderr, "fuin: cannot start %s: %s\n", gui.constData(), std::strerror(errno));
#endif
        return 1;
    }
    std::fprintf(stderr, "fuin: fuin-gui is not installed next to %s; this build may have no GUI (FUIN_WITH_KIO=OFF)\n",
                 QFile::encodeName(dir).constData());
    return 1;
}

int main(int argc, char **argv)
{
    bool version = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--mcp" || a == "--context")
            return runHeadless(argc, argv);
        if (a == "--")
            break;
        version = version || a == "--version" || a == "-v";
    }
    if (version) {
        std::fputs("fuin " FUIN_VERSION "\n", stdout);
        return 0;
    }
    return runGui(argc, argv);
}
