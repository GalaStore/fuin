// SPDX-License-Identifier: MIT
// Client side of the GUI's IPC (see Ipc.h). Kept apart, and off QtNetwork on Unix, so the command line links Qt Core only.
#pragma once

#include <QJsonObject>

namespace IpcClient
{
// Sends one request to the running GUI; returns {} when no instance is running.
QJsonObject request(const QJsonObject &req, int timeoutMs = 3000);
bool isRunning();
}
