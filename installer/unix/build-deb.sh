#!/bin/sh
# Builds the Debian/Ubuntu package from the staged files of scripts/package.py.
#
#   python3 scripts/package.py --build build --platform linux-x64
#   installer/unix/build-deb.sh [--version X.Y.Z] [--platform linux-x64]
#
# Needs dpkg-deb; dpkg-shlibdeps (package dpkg-dev) finds the library versions.
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
version=$(cat "$root/VERSION")
platform=linux-x64

die() {
    echo "build-deb.sh: $*" >&2
    exit 1
}

while [ $# -gt 0 ]; do
    [ $# -ge 2 ] || die "$1 needs a value"
    case $1 in
    --version) version=$2 ;;
    --platform) platform=$2 ;;
    *) die "unexpected argument \"$1\"" ;;
    esac
    shift 2
done

case $platform in
linux-x64) arch=amd64 ;;
linux-arm64) arch=arm64 ;;
*) die "there are no packages for $platform" ;;
esac
stage=$root/dist/stage/$platform
[ -x "$stage/bin/portforge" ] || die "$stage is missing; run scripts/package.py first"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
tree=$work/tree
doc=$tree/usr/share/doc/portforge
umask 022
mkdir -p "$tree/DEBIAN" "$tree/usr/bin" "$tree/usr/lib/systemd/user" "$doc"

cp "$stage/bin/portforge" "$tree/usr/bin/portforge"
chmod 755 "$tree/usr/bin/portforge"
if command -v strip >/dev/null 2>&1; then strip --strip-unneeded "$tree/usr/bin/portforge"; fi
sed 's|@BIN@|/usr/bin/portforge|' "$root/installer/unix/portforge.service" >"$tree/usr/lib/systemd/user/portforge.service"
for name in README.md README.tr.md SECURITY.md THIRD_PARTY_NOTICES.md portforge.ini.example; do
    cp "$stage/docs/$name" "$doc/$name"
done
gzip -9n <"$stage/docs/CHANGELOG.md" >"$doc/changelog.gz"
{
    echo "Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/"
    echo "Upstream-Name: PortForge"
    echo
    echo "Files: *"
    echo "Copyright: PortForge contributors"
    echo "License: MIT"
    sed -n '/^Permission is hereby granted/,$p' "$stage/docs/LICENSE" | sed 's/^$/./; s/^/ /'
} >"$doc/copyright"

depends="libc6 (>= 2.35)"
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
    mkdir "$work/debian"
    printf 'Source: portforge\n\nPackage: portforge\nArchitecture: any\n' >"$work/debian/control"
    found=$(cd "$work" && dpkg-shlibdeps -O "$tree/usr/bin/portforge" 2>/dev/null | sed -n 's/^shlibs:Depends=//p')
    if [ -n "$found" ]; then depends=$found; fi
fi

# "~" sorts before the final version, so 1.1.0 replaces 1.1.0-rc.1.
debian_version=$(printf '%s' "$version" | sed 's/-/~/')
size=$(du -sk "$tree/usr" | cut -f1)
cat >"$tree/DEBIAN/control" <<EOF
Package: portforge
Version: $debian_version
Architecture: $arch
Maintainer: PortForge contributors
Installed-Size: $size
Depends: $depends
Recommends: php-cgi, mariadb-server
Suggests: default-jre-headless
Section: web
Priority: optional
Description: lightweight, crash-resilient local web development stack
 PortForge serves PHP, Java and static sites from one small native program,
 supervises MariaDB or MySQL and repairs it after crashes. It is managed in a
 local control panel in English and Turkish.
 .
 Start it with "portforge", or for every sign-in with
 "systemctl --user enable --now portforge".
EOF

mkdir -p "$root/dist"
out=$root/dist/PortForge-v$version-$platform.deb
dpkg-deb --root-owner-group -Zxz --build "$tree" "$out" >/dev/null
echo "dist/$(basename "$out")"
