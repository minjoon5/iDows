// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstring>

namespace idows::bluetooth {

// Set once before launchd, only for a boot with the optional Bluetooth link.
inline const char* socket_path = nullptr;
inline std::atomic<bool> wireless_iap{false};
inline bool daemon(const char* path) { return !strcmp(path, "/usr/sbin/bluetoothd"); }
bool supported(const char* machine, const char* build, const char* socket);

// bluetoothd's VIRT transport on 24B156 opens two paths derived from this
// prefix. See the transport observations in tiann/iDroid#1684.
inline constexpr char kTransport[] = "BT_HCI_TRANSPORT=VIRT:VIRT:/dev/idows-hci";
inline constexpr char kCommands[] = "/dev/idows-hci-in";
inline constexpr char kEvents[] = "/dev/idows-hci-out";

int open_endpoint(bool commands, int flags);

}  // namespace idows::bluetooth
