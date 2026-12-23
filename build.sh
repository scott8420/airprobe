#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Scott Combs
# Airprobe build. Out-of-tree, Debug by default.
#
# Layout as of s4:
#   lib/     libairprobe.a  -- the pods; no terminal, no argv
#   cli/     airprobe       -- the probe CLI, first consumer of the library
#   daemon/  airprobed      -- session-bus daemon, second consumer
#
# Not built here: shell-extension/ is GJS and the shell loads it from source.
# It has its own script, deliberately -- this one compiles into build/ and
# touches nothing else, and installing into a live GNOME session is a
# different verb:
#
#   ./install.sh install | uninstall | status
#
# Fedora 44 dependencies:
#   sudo dnf install gcc-c++ cmake bluez-libs-devel spdlog-devel fmt-devel \
#                    glib2-devel
#
# glib2-devel is new at s4 and is airprobed's only extra dependency (gio-2.0
# and gio-unix-2.0). The CLI does not link it.
#
# If cmake reports BlueZ or spdlog missing, that dnf line is the fix.
#
# Permissions -- the L2CAP socket may be refused without one of these:
#   sudo usermod -aG bluetooth "$USER"        # then log out and back in
# or, on the built binary:
#   sudo setcap cap_net_raw,cap_net_admin+eip build/cli/airprobe

set -euo pipefail
cd "$(dirname "$0")"

# ── Dependencies ──────────────────────────────────────────────────────────────
# If something the build needs is missing, say what it is and print the line
# that installs it. This never installs anything itself.
#   ./build.sh --deps        only check; lists the optional extras too
#   SKIP_DEPS=1 ./build.sh   build without checking
# req/opt | test (any one passing will do) | what it is | Fedora | Debian/Ubuntu | Arch
DEPS=(
    "req|cmd:cmake|cmake (runs the build)|cmake|cmake|cmake"
    "req|cmd:c++|a C++ compiler|gcc-c++|g++|gcc"
    "req|cmd:make,cmd:ninja|make|make|make|make"
    "req|cmd:pkg-config|pkg-config (finds libraries)|pkgconf-pkg-config|pkg-config|pkgconf"
    "req|pc:bluez,hdr:bluetooth/bluetooth.h|BlueZ (Bluetooth)|bluez-libs-devel|libbluetooth-dev|bluez-libs"
    "req|pc:spdlog,hdr:spdlog/spdlog.h|spdlog (logging)|spdlog-devel|libspdlog-dev|spdlog"
    "req|pc:gio-unix-2.0|GLib|glib2-devel|libglib2.0-dev|glib2-devel"
)

dep_found() {   # dep_found "kind:name,kind:name" -- true if any one is here
    local t m IFS=,
    for t in $1; do
        case $t in
            cmd:*)  if command -v "${t#cmd:}" >/dev/null 2>&1; then return 0; fi ;;
            pc:*)   if pkg-config --exists "${t#pc:}" >/dev/null 2>&1; then return 0; fi ;;
            hdr:*)  if echo "#include <${t#hdr:}>" | "${CXX:-c++}" -E -x c++ - >/dev/null 2>&1; then return 0; fi ;;
            perl:*) m="${t#perl:}"
                    if perl -e "use ${m// /; use };" >/dev/null 2>&1; then return 0; fi ;;
        esac
    done
    return 1
}

check_deps() {   # check_deps req|opt -- lists what's missing; true if nothing is
    local want=$1 col=0 tool="" ids="" row need test what fed deb arch pkg
    local lacking=() pkgs=()
    if [ -r /etc/os-release ]; then ids=" $(. /etc/os-release; echo "${ID:-} ${ID_LIKE:-}") "; fi
    case $ids in
        *" fedora "*|*" rhel "*)   tool="sudo dnf install"; col=1 ;;
        *" debian "*|*" ubuntu "*) tool="sudo apt install"; col=2 ;;
        *" arch "*)                tool="sudo pacman -S --needed"; col=3 ;;
    esac
    for row in "${DEPS[@]}"; do
        IFS='|' read -r need test what fed deb arch <<< "$row"
        if [ "$need" != "$want" ] || dep_found "$test"; then continue; fi
        case $col in 1) pkg=$fed ;; 2) pkg=$deb ;; 3) pkg=$arch ;; *) pkg="-" ;; esac
        if [ $col != 0 ] && [ "$pkg" = "-" ]; then what="$what -- not packaged for this system"; fi
        lacking+=("$what")
        if [ "$pkg" != "-" ] && [[ " ${pkgs[*]-} " != *" $pkg "* ]]; then pkgs+=("$pkg"); fi
    done
    if [ ${#lacking[@]} -eq 0 ]; then return 0; fi
    echo ""
    if [ "$want" = req ]; then echo "Airprobe needs these before it can build:"
    else echo "Optional -- Airprobe builds without these, but does more with them:"; fi
    echo ""
    printf '    %s\n' "${lacking[@]}"
    echo ""
    if [ ${#pkgs[@]} -gt 0 ]; then
        echo "To install:"
        echo ""
        echo "    $tool ${pkgs[*]}"
        echo ""
    elif [ $col = 0 ]; then
        echo "Install the development packages for these with your system's package manager."
        echo ""
    fi
    return 1
}

if [ "${1:-}" = "--deps" ]; then
    ok=0
    if check_deps req; then echo "Airprobe: everything needed to build is installed."; else ok=1; fi
    check_deps opt || true
    exit $ok
elif [ "${SKIP_DEPS:-0}" != 1 ] && ! check_deps req; then
    echo "Then run this again. (Nothing was installed or built."
    echo "To build without this check: SKIP_DEPS=1 ./build.sh)"
    exit 1
fi
# ──────────────────────────────────────────────────────────────────────────────


BUILD_TYPE="${1:-Debug}"

cmake -B build -DCMAKE_BUILD_TYPE="$BUILD_TYPE"
cmake --build build -j"$(nproc)"

echo
echo "built: build/cli/airprobe      (library: build/lib/libairprobe.a)"
echo "       build/daemon/airprobed"
echo
echo "probe:  ./build/cli/airprobe <MAC> --verbose"
echo "daemon: ./build/daemon/airprobed <MAC> --verbose"
echo
echo "inspect the daemon while it runs:"
echo "  gdbus introspect --session -d io.github.scott8420.Airprobe \\"
echo "                             -o /io/github/scott8420/Airprobe"
echo
echo "no hardware handy? ./build/daemon/airprobed --self-test"
echo "find MAC with: bluetoothctl devices"

echo
echo "Built into build/.  Installing is separate:"
echo "  ./install.sh install      (or: status, uninstall)"
