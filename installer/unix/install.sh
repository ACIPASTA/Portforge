#!/bin/sh
# Installs PortForge from an unpacked release archive or a source build.
#
#   ./install.sh                      into ~/.local (no root needed)
#   sudo ./install.sh                 into /usr/local, for every user
#   ./install.sh --prefix DIR         somewhere else
#   ./install.sh --service            also start PortForge when you sign in
#
# Your sites, databases and settings live in a folder of their own, which this
# script never touches: ~/.local/share/portforge on Linux and
# ~/Library/Application Support/PortForge on macOS.
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
prefix=
service=no

die() {
    echo "install.sh: $*" >&2
    exit 1
}

while [ $# -gt 0 ]; do
    case $1 in
    --prefix)
        [ $# -ge 2 ] || die "--prefix needs a folder"
        prefix=$2
        shift
        ;;
    --prefix=*) prefix=${1#--prefix=} ;;
    --service) service=yes ;;
    -h | --help)
        sed -n '2,11s/^# \{0,1\}//p' "$0"
        exit 0
        ;;
    *) die "unexpected argument \"$1\" (see --help)" ;;
    esac
    shift
done

if [ -z "$prefix" ]; then
    if [ "$(id -u)" -eq 0 ]; then prefix=/usr/local; else prefix=$HOME/.local; fi
fi
case $prefix in
/*) ;;
*) prefix=$(pwd)/$prefix ;;
esac
if [ "$service" = yes ] && [ "$(id -u)" -eq 0 ]; then
    die "--service sets PortForge up for one user; run it again without sudo"
fi

# Release archives have bin/portforge; a source build has build/portforge.
program=
for candidate in "$here/bin/portforge" "$here/../../build/portforge"; do
    if [ -f "$candidate" ]; then
        program=$candidate
        break
    fi
done
[ -n "$program" ] || die "the portforge program was not found; unpack the whole archive or build it first"
"$program" version >/dev/null || die "$program does not run on this system"

bin=$prefix/bin/portforge
lib=$prefix/lib/portforge
doc=$prefix/share/doc/portforge

# Replacing a running program is safe, but the old one would keep running.
if [ -x "$bin" ] && [ "$(id -u)" -ne 0 ] && "$bin" status >/dev/null 2>&1; then
    echo "Stopping the running PortForge..."
    "$bin" shutdown >/dev/null || die "the running PortForge could not be shut down"
fi

mkdir -p "$prefix/bin" "$lib" "$doc"
# A new file moved into place: the old one may still be mapped somewhere.
cp "$program" "$bin.new"
chmod 755 "$bin.new"
mv -f "$bin.new" "$bin"
cp "$here/uninstall.sh" "$lib/uninstall.sh"
chmod 755 "$lib/uninstall.sh"
if [ -d "$here/docs" ]; then docs=$here/docs; else docs=$here/../..; fi
for name in README.md README.tr.md CHANGELOG.md LICENSE SECURITY.md THIRD_PARTY_NOTICES.md; do
    if [ -f "$docs/$name" ]; then cp "$docs/$name" "$doc/$name"; fi
done
for example in "$docs/portforge.ini.example" "$docs/config/portforge.ini.example"; do
    if [ -f "$example" ]; then cp "$example" "$doc/portforge.ini.example"; fi
done

if [ "$service" = yes ]; then
    case $bin in
    *[\"\\\&\<\>%\|]*) die "the service needs a prefix without the characters \" \\ & < > % |" ;;
    esac
    if [ -d "$here/service" ]; then units=$here/service; else units=$here; fi
    if [ "$(uname -s)" = Darwin ]; then
        unit=$HOME/Library/LaunchAgents/io.portforge.agent.plist
        mkdir -p "$HOME/Library/LaunchAgents"
        sed "s|@BIN@|$bin|" "$units/io.portforge.agent.plist" >"$unit"
        launchctl bootout "gui/$(id -u)/io.portforge.agent" 2>/dev/null || true
        launchctl bootstrap "gui/$(id -u)" "$unit" || die "launchd did not accept $unit"
    else
        command -v systemctl >/dev/null 2>&1 || die "--service needs systemd; start $bin yourself instead"
        unit=${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/portforge.service
        mkdir -p "$(dirname "$unit")"
        sed "s|@BIN@|$bin|" "$units/portforge.service" >"$unit"
        systemctl --user daemon-reload
        systemctl --user enable portforge.service
        systemctl --user restart portforge.service
    fi
fi

echo
echo "$("$bin" version) was installed to $bin"
case :$PATH: in
*:"$prefix/bin":*) ;;
*)
    echo "Add its folder to your PATH, for example in ~/.profile:"
    echo "    export PATH=\"$prefix/bin:\$PATH\""
    ;;
esac
if [ "$service" = yes ]; then
    echo "It is running. Open the control panel with: portforge open"
else
    echo "Start it with: portforge"
    echo "Then open:     http://127.0.0.1:8088"
fi
echo "Remove it with: $lib/uninstall.sh"
