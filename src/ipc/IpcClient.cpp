// SPDX-License-Identifier: MIT
#include "IpcClient.h"
#include "../app/Config.h"

#include <QDeadlineTimer>
#include <QFile>
#include <QJsonDocument>

#ifdef Q_OS_WIN
#include <QLocalSocket>
#else
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using namespace Qt::StringLiterals;

#ifdef Q_OS_WIN
QJsonObject IpcClient::request(const QJsonObject &req, int timeoutMs)
{
    QLocalSocket s;
    s.connectToServer(Config::socketPath());
    if (!s.waitForConnected(400))
        return {};
    s.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n');
    s.flush();
    QByteArray buf;
    while (!buf.contains('\n')) {
        if (!s.waitForReadyRead(timeoutMs))
            break;
        buf += s.readAll();
    }
    return QJsonDocument::fromJson(buf.trimmed()).object();
}
#else
// The GUI's QLocalServer is a plain Unix stream socket at Config::socketPath().
QJsonObject IpcClient::request(const QJsonObject &req, int timeoutMs)
{
    const QByteArray path = QFile::encodeName(Config::socketPath());
    sockaddr_un addr{};
    if (path.size() >= qsizetype(sizeof addr.sun_path))
        return {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.constData(), size_t(path.size()));
#ifdef SOCK_CLOEXEC
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0); // macOS has no SOCK_CLOEXEC
    if (fd >= 0)
        fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    if (fd < 0)
        return {};
    QByteArray buf;
    bool sent = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0;
    const QByteArray line = QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n';
    for (qsizetype done = 0; sent && done < line.size();) {
        const ssize_t n = send(fd, line.constData() + done, size_t(line.size() - done), MSG_NOSIGNAL);
        if (n < 0 && errno != EINTR)
            sent = false;
        else if (n > 0)
            done += n;
    }
    const QDeadlineTimer deadline(timeoutMs);
    while (sent && !buf.contains('\n')) {
        pollfd p{fd, POLLIN, 0};
        const int ready = poll(&p, 1, int(deadline.remainingTime()));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0)
            break;
        char chunk[4096];
        const ssize_t n = read(fd, chunk, sizeof chunk);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        buf.append(chunk, n);
    }
    close(fd);
    return QJsonDocument::fromJson(buf.trimmed()).object();
}
#endif

bool IpcClient::isRunning()
{
    return request({{u"cmd"_s, u"ping"_s}}, 800).value(u"ok"_s).toBool();
}
