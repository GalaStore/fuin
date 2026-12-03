// SPDX-License-Identifier: MIT
// smb://server/share/path is \\server\share\path: Windows connects the share, asking for credentials if it needs them.
#include "../DirListerBackend.h"

#include <QCoreApplication>
#include <QDir>

#include <string>

#include <windows.h>
#include <winnetwk.h>

namespace platform {

QUrl mountSmb(const QUrl &url, QString &error)
{
    const QStringList parts = url.path(QUrl::FullyDecoded).split(u'/', Qt::SkipEmptyParts);
    if (url.host().isEmpty() || parts.isEmpty()) {
        error = QCoreApplication::translate("Smb", "name a share, as in smb://server/share");
        return {};
    }
    std::wstring share = (QStringLiteral("\\\\") + url.host() + u'\\' + parts.first()).toStdWString();
    const std::wstring user = url.userName().toStdWString();
    NETRESOURCEW resource{};
    resource.dwType = RESOURCETYPE_DISK;
    resource.lpRemoteName = share.data();
    const DWORD r = WNetAddConnection2W(&resource, nullptr, user.empty() ? nullptr : user.c_str(), CONNECT_INTERACTIVE | CONNECT_TEMPORARY);
    // Already connected, maybe as another user: listing tells whether that is enough.
    if (r != NO_ERROR && r != ERROR_SESSION_CREDENTIAL_CONFLICT && r != ERROR_ALREADY_ASSIGNED) {
        error = qt_error_string(int(r));
        return {};
    }
    return QUrl::fromLocalFile(QStringLiteral("//") + url.host() + u'/' + parts.join(u'/'));
}

}
