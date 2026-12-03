// SPDX-License-Identifier: MIT
// Drives are their letters, always mounted while present. Windows sends WM_DEVICECHANGE to every top-level window
// when one comes or goes, and the shell's own Eject verb flushes and ejects one, saying so itself when it cannot.
#include "../Volumes.h"

#include <QAbstractNativeEventFilter>
#include <QCoreApplication>
#include <QDir>

#include <string>

#include <windows.h>
#include <dbt.h>
#include <shlobj.h>
#include <winioctl.h>

namespace platform {
namespace {

struct DeviceEvents : QAbstractNativeEventFilter {
    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *) override
    {
        const auto *m = static_cast<const MSG *>(message);
        if (type == "windows_generic_MSG" && m->message == WM_DEVICECHANGE && (m->wParam == DBT_DEVICEARRIVAL || m->wParam == DBT_DEVICEREMOVECOMPLETE))
            Volumes::instance()->notify();
        return false;
    }
};

// Removable media, and fixed disks on a hot-pluggable bus such as USB.
bool removable(const QString &root)
{
    const std::wstring r = QDir::toNativeSeparators(root).toStdWString();
    const UINT type = GetDriveTypeW(r.c_str());
    if (type == DRIVE_REMOVABLE || type == DRIVE_CDROM)
        return true;
    if (type != DRIVE_FIXED || r.size() < 2)
        return false;
    const std::wstring device = L"\\\\.\\" + r.substr(0, 2);
    const HANDLE h = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    alignas(STORAGE_DEVICE_DESCRIPTOR) char buf[1024] = {};
    DWORD got = 0;
    const bool ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, buf, sizeof buf, &got, nullptr);
    CloseHandle(h);
    const auto *desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buf);
    return ok && (desc->RemovableMedia || desc->BusType == BusTypeUsb || desc->BusType == BusTypeSd || desc->BusType == BusType1394);
}

}

Volumes *Volumes::instance()
{
    static Volumes *self = [] {
        auto *v = new Volumes(QCoreApplication::instance());
        static DeviceEvents events;
        QCoreApplication::instance()->installNativeEventFilter(&events);
        return v;
    }();
    return self;
}

QList<Volume> Volumes::list()
{
    QList<Volume> out = mountedVolumes();
    for (Volume &v : out)
        v.removable = removable(v.mountPoint);
    return out;
}

void Volumes::mount(const QString &id, QObject *, std::function<void(bool ok, const QString &error, const QString &mountPoint)> done)
{
    done(true, {}, id);
}

void Volumes::unmount(const QString &id, QObject *, std::function<void(bool ok, const QString &error)> done)
{
    const std::wstring path = QDir::toNativeSeparators(id).toStdWString();
    PIDLIST_ABSOLUTE pidl = nullptr;
    IShellFolder *parent = nullptr;
    PCUITEMID_CHILD child = nullptr;
    IContextMenu *menu = nullptr;
    HRESULT hr = SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr);
    if (SUCCEEDED(hr))
        hr = SHBindToParent(pidl, IID_PPV_ARGS(&parent), &child);
    if (SUCCEEDED(hr))
        hr = parent->GetUIObjectOf(nullptr, 1, &child, __uuidof(IContextMenu), nullptr, reinterpret_cast<void **>(&menu));
    if (SUCCEEDED(hr)) {
        // Some handlers only take a verb once their menu was built.
        const HMENU m = CreatePopupMenu();
        menu->QueryContextMenu(m, 0, 1, 0x7fff, CMF_NORMAL);
        CMINVOKECOMMANDINFO info{};
        info.cbSize = sizeof info;
        info.lpVerb = "eject";
        info.nShow = SW_SHOWNORMAL;
        hr = menu->InvokeCommand(&info);
        DestroyMenu(m);
    }
    if (menu)
        menu->Release();
    if (parent)
        parent->Release();
    CoTaskMemFree(pidl);
    done(SUCCEEDED(hr), SUCCEEDED(hr) ? QString() : qt_error_string(int(hr)));
}

}
