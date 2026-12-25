#!/bin/sh
# Packs a finished build, installs the archive into a temporary folder, uses it
# and removes it again.
#
#   tests/install_test.sh build linux-x64
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
build=${1:?build folder}
platform=${2:?platform}

fail() {
    echo "install_test: $*" >&2
    exit 1
}

work=$(mktemp -d)
prefix="$work/with space"
PORTFORGE_HOME=$work/home
PORTFORGE_HOSTS_FILE=$work/hosts
export PORTFORGE_HOME PORTFORGE_HOSTS_FILE
echo "127.0.0.1 localhost" >"$PORTFORGE_HOSTS_FILE"
pid=
cleanup() {
    if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; fi
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

archive=$(python3 "$root/scripts/package.py" --build "$build" --platform "$platform")
mkdir "$work/unpacked"
tar xzf "$root/$archive" -C "$work/unpacked"
set -- "$work"/unpacked/*/install.sh
installer=$1
"$installer" --prefix "$prefix"
bin=$prefix/bin/portforge
[ "$("$bin" version)" = "PortForge $(cat "$root/VERSION")" ] || fail "wrong version"

"$bin" --quiet &
pid=$!
tries=0
until "$bin" status >/dev/null 2>&1; do
    tries=$((tries + 1))
    [ "$tries" -lt 50 ] || fail "PortForge did not start"
    sleep 0.2
done
"$bin" status
[ -f "$prefix/lib/portforge/uninstall.sh" ] || fail "the uninstaller is missing"

# Uninstalling stops the running program and keeps the data unless asked.
cp "$prefix/lib/portforge/uninstall.sh" "$work/uninstall.sh"
"$prefix/lib/portforge/uninstall.sh"
wait "$pid" || fail "PortForge did not end cleanly"
pid=
[ ! -e "$bin" ] || fail "the program is still there"
[ -f "$PORTFORGE_HOME/config/portforge.ini" ] || fail "the data was deleted without being asked"

"$installer" --prefix "$prefix" >/dev/null
"$work/uninstall.sh" --prefix "$prefix" --purge --yes
[ ! -e "$PORTFORGE_HOME" ] || fail "--purge kept the data"
echo "install_test: ok"
