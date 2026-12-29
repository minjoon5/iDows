# SPDX-License-Identifier: GPL-3.0-or-later

# Sourced by the scripts that need root for a step. as_root COMMAND...: runs it as root, in WSL by
# Windows' wsl.exe, which asks for no password (whoever runs WSL is root in it by that anyway),
# else with sudo.
as_root() {
  if [ "$(id -u)" = 0 ]; then "$@"; return; fi
  if [ -n "${WSL_DISTRO_NAME:-}" ]; then
    WSL_EXE=$(command -v wsl.exe || echo /mnt/c/Windows/System32/wsl.exe)
    if "$WSL_EXE" -d "$WSL_DISTRO_NAME" -u root --cd / -e true </dev/null >/dev/null 2>&1; then
      "$WSL_EXE" -d "$WSL_DISTRO_NAME" -u root --cd / -e "$@" </dev/null
      return
    fi
  fi
  sudo "$@"
}
