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
#include <process.h>
#define execv _execv
#else
#include <unistd.h>
#endif

#ifndef FUIN_VERSION
#define FUIN_VERSION "0.3.1"
#endif

using namespace Qt::StringLiterals;

static int runHeadless(int argc, char **argv)
{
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

// Replaces this process with fuin-gui: next to us in a build tree, in libexec once installed.
static int runGui(char **argv)
{
    int argc = 1; // QCoreApplication would take Qt's own options out of argv, which the GUI must still see.
    const QCoreApplication app(argc, argv);
    const QString dir = QCoreApplication::applicationDirPath();
    for (const QString &path : {dir + u"/fuin-gui"_s, QDir::cleanPath(dir + u'/' + QString::fromUtf8(FUIN_GUI_FROM_BINDIR))}) {
        if (!QFile::exists(path))
            continue;
        const QByteArray gui = QFile::encodeName(path);
        // The GUI gives this to agents (`fuin --mcp`) and starts it for new windows.
        QByteArray self = QFile::encodeName(QCoreApplication::applicationFilePath());
        argv[0] = self.data();
        execv(gui.constData(), argv);
        std::fprintf(stderr, "fuin: cannot start %s: %s\n", gui.constData(), std::strerror(errno));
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
    return runGui(argv);
}
