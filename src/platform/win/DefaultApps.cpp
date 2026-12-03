// SPDX-License-Identifier: MIT
// Applications come from the shell's handlers for the type's extension (SHAssocEnumHandlers); an application's id is
// its handler name, usually the executable's path. Windows keeps the user's default behind a hash that only its own
// UI writes, so changing one opens the system's "Open with" dialog with "Always use this app".
#include "../DefaultApps.h"
#include "../Launcher.h"
#include "../RemoteFs.h"
#include "../Terminal.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QMimeDatabase>
#include <QTemporaryDir>
#include <QUrl>
#include <QWindow>

#include <functional>
#include <iterator>

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>

namespace platform {
namespace {

QHash<QString, App> &seen() // every application listed so far, for find()
{
    static QHash<QString, App> apps;
    return apps;
}

struct Com {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Com()
    {
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};

QString extension(const QString &mimeType)
{
    const QString suffix = QMimeDatabase().mimeTypeForName(mimeType).preferredSuffix();
    return suffix.isEmpty() ? QString() : u'.' + suffix;
}

QString take(LPWSTR s)
{
    const QString out = s ? QString::fromWCharArray(s) : QString();
    CoTaskMemFree(s);
    return out;
}

App toApp(IAssocHandler *h)
{
    App a;
    LPWSTR s = nullptr;
    if (SUCCEEDED(h->GetName(&s)))
        a.id = take(s);
    if (SUCCEEDED(h->GetUIName(&s)))
        a.name = take(s);
    int index = 0;
    if (SUCCEEDED(h->GetIconLocation(&s, &index)))
        a.icon = take(s);
    if (a.name.isEmpty())
        a.name = QFileInfo(a.id).completeBaseName();
    seen().insert(a.id, a);
    return a;
}

// Calls f with each handler for ext until it returns false.
void handlers(const QString &ext, ASSOC_FILTER filter, const std::function<bool(IAssocHandler *)> &f)
{
    if (ext.isEmpty())
        return;
    const Com com;
    IEnumAssocHandlers *e = nullptr;
    if (FAILED(SHAssocEnumHandlers(reinterpret_cast<LPCWSTR>(ext.utf16()), filter, &e)))
        return;
    IAssocHandler *h = nullptr;
    bool more = true;
    while (more && e->Next(1, &h, nullptr) == S_OK) {
        more = f(h);
        h->Release();
    }
    e->Release();
}

QString assocString(ASSOCSTR what, const QString &ext)
{
    wchar_t buf[MAX_PATH * 2];
    DWORD size = DWORD(std::size(buf));
    if (FAILED(AssocQueryStringW(ASSOCF_NONE, what, reinterpret_cast<LPCWSTR>(ext.utf16()), nullptr, buf, &size)))
        return {};
    return QString::fromWCharArray(buf);
}

HWND parentWindow()
{
    const QWindow *w = QGuiApplication::focusWindow();
    return w ? reinterpret_cast<HWND>(w->winId()) : nullptr;
}

// An empty file with ext for the dialogs, which ask about a file rather than a type.
QString sampleFile(const QString &ext)
{
    static const QTemporaryDir dir;
    const QString path = QDir::toNativeSeparators(dir.filePath(QStringLiteral("sample") + ext));
    QFile f(path);
    if (!f.exists())
        (void)f.open(QIODevice::WriteOnly);
    return path;
}

}

namespace DefaultApps {

void sync()
{
}

QList<App> forMimeType(const QString &mimeType, bool declaredOnly)
{
    Q_UNUSED(declaredOnly); // Windows has no parent types
    QList<App> out;
    handlers(extension(mimeType), ASSOC_FILTER_RECOMMENDED, [&](IAssocHandler *h) {
        out << toApp(h);
        return true;
    });
    return out;
}

std::optional<App> preferred(const QString &mimeType)
{
    const QString ext = extension(mimeType);
    const QString exe = assocString(ASSOCSTR_EXECUTABLE, ext);
    if (exe.isEmpty())
        return std::nullopt;
    std::optional<App> found;
    handlers(ext, ASSOC_FILTER_NONE, [&](IAssocHandler *h) {
        const App a = toApp(h);
        if (a.id.compare(exe, Qt::CaseInsensitive) == 0)
            found = a;
        return !found;
    });
    if (!found) {
        App a{exe, assocString(ASSOCSTR_FRIENDLYAPPNAME, ext), {}, exe, false};
        if (a.name.isEmpty())
            a.name = QFileInfo(exe).completeBaseName();
        found = a;
    }
    return found;
}

std::optional<App> find(const QString &id)
{
    const auto it = seen().constFind(id);
    return it == seen().cend() ? std::nullopt : std::optional(*it);
}

void setPreferred(const QString &mimeType, const QString &id, QObject *context, std::function<void()> done)
{
    Q_UNUSED(id); // the user picks the application in the dialog
    Q_UNUSED(context);
    const QString ext = extension(mimeType);
    if (!ext.isEmpty()) {
        const QString file = sampleFile(ext);
        OPENASINFO info{reinterpret_cast<LPCWSTR>(file.utf16()), nullptr, OPEN_AS_INFO_FLAGS(OAIF_ALLOW_REGISTRATION | OAIF_REGISTER_EXT | OAIF_FORCE_REGISTRATION)};
        const Com com;
        SHOpenWithDialog(parentWindow(), &info); // modal
    }
    done();
}

}

void Launcher::open(const QUrl &url, QObject *context, std::function<void(const QString &mimeType)> onMimeType,
                    std::function<void(const QString &error)> onError)
{
    localCopies({url}, context, [onMimeType, onError](const QList<QUrl> &files, const QString &error) {
        if (!error.isEmpty() || files.isEmpty()) {
            onError(error);
            return;
        }
        const QString path = QDir::toNativeSeparators(files.first().toLocalFile());
        onMimeType(QMimeDatabase().mimeTypeForFile(path).name());
        const Com com;
        // The shell shows its own dialogs, such as "Open with" for a type without an application.
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof info;
        info.fMask = SEE_MASK_NOASYNC;
        info.hwnd = parentWindow();
        info.lpFile = reinterpret_cast<LPCWSTR>(path.utf16());
        info.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&info) && GetLastError() != ERROR_CANCELLED)
            onError(qt_error_string(int(GetLastError())));
    });
}

void Launcher::openWith(const QString &appId, const QList<QUrl> &urls, QObject *context, std::function<void(const QString &error)> onError)
{
    localCopies(urls, context, [appId, onError](const QList<QUrl> &files, const QString &error) {
        if (!error.isEmpty()) {
            onError(error);
            return;
        }
        const Com com;
        for (const QUrl &url : files) {
            const QString path = QDir::toNativeSeparators(url.toLocalFile());
            IShellItem *item = nullptr;
            IDataObject *data = nullptr;
            HRESULT hr = SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(path.utf16()), nullptr, IID_PPV_ARGS(&item));
            if (SUCCEEDED(hr))
                hr = item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
            bool invoked = false;
            if (SUCCEEDED(hr))
                handlers(u'.' + QFileInfo(path).suffix(), ASSOC_FILTER_NONE, [&](IAssocHandler *h) {
                    LPWSTR name = nullptr;
                    if (SUCCEEDED(h->GetName(&name)) && take(name).compare(appId, Qt::CaseInsensitive) == 0) {
                        hr = h->Invoke(data);
                        invoked = true;
                    }
                    return !invoked;
                });
            if (data)
                data->Release();
            if (item)
                item->Release();
            if (!invoked || FAILED(hr)) {
                onError(QCoreApplication::translate("Launcher", "Could not open «%1» with %2").arg(QFileInfo(path).fileName(), appId));
                return;
            }
        }
    });
}

// shortcut: local files only, the first one; remote ones need localCopies() once the app builds on Windows.
void Launcher::openWithDialog(const QList<QUrl> &urls)
{
    if (urls.isEmpty() || !urls.first().isLocalFile())
        return;
    const QString path = QDir::toNativeSeparators(urls.first().toLocalFile());
    OPENASINFO info{reinterpret_cast<LPCWSTR>(path.utf16()), nullptr, OPEN_AS_INFO_FLAGS(OAIF_ALLOW_REGISTRATION | OAIF_EXEC)};
    const Com com;
    SHOpenWithDialog(parentWindow(), &info);
}

QString Launcher::terminal()
{
    return Terminal::detect();
}

// Windows runs console programs in a console of their own, so there is no terminal to configure.
void Launcher::setTerminal(const QString &terminal, bool replace)
{
    Q_UNUSED(terminal);
    Q_UNUSED(replace);
}

}
