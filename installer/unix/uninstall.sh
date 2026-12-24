#!/bin/sh
# Removes a PortForge that install.sh installed.
#
#   uninstall.sh                 keeps your sites, databases and settings
#   uninstall.sh --purge         also deletes them, after asking
#   uninstall.sh --purge --yes   without asking, for scripts
#   uninstall.sh --prefix DIR    if it was installed with --prefix DIR
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
prefix=
purge=no
yes=no

die() {
    echo "uninstall.sh: $*" >&2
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
    --purge) purge=yes ;;
    --yes) yes=yes ;;
    -h | --help)
        sed -n '2,7s/^# \{0,1\}//p' "$0"
        exit 0
        ;;
    *) die "unexpected argument \"$1\" (see --help)" ;;
    esac
    shift
done

if [ -z "$prefix" ]; then
    case $here in
    */lib/portforge) prefix=${here%/lib/portforge} ;;
    *) if [ "$(id -u)" -eq 0 ]; then prefix=/usr/local; else prefix=$HOME/.local; fi ;;
    esac
fi
bin=$prefix/bin/portforge
[ -f "$bin" ] || die "there is no PortForge in $prefix"

if [ "$(uname -s)" = Darwin ]; then
    home=$HOME/Library/Application\ Support/PortForge
    unit=$HOME/Library/LaunchAgents/io.portforge.agent.plist
    if [ -f "$unit" ]; then
        launchctl bootout "gui/$(id -u)/io.portforge.agent" 2>/dev/null || true
        rm -f "$unit"
    fi
else
    home=${XDG_DATA_HOME:-$HOME/.local/share}/portforge
    unit=${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user/portforge.service
    if [ -f "$unit" ]; then
        systemctl --user disable --now portforge.service 2>/dev/null || true
        rm -f "$unit"
        systemctl --user daemon-reload 2>/dev/null || true
    fi
fi
[ -z "${PORTFORGE_HOME:-}" ] || home=$PORTFORGE_HOME

# Returns only after the database has written everything to disk. Exit code 3
# means that nothing was running.
code=0
"$bin" shutdown >/dev/null 2>&1 || code=$?
case $code in
0 | 3) ;;
*) die "PortForge is still running and could not be shut down; nothing was removed" ;;
esac

if grep -q '^# BEGIN PortForge' /etc/hosts 2>/dev/null && ! "$bin" hosts remove >/dev/null 2>&1; then
    echo "The hosts file still contains PortForge's entries. To remove them, delete"
    echo "the lines from \"# BEGIN PortForge\" to \"# END PortForge\" in /etc/hosts."
fi

rm -f "$bin"
rm -rf "$prefix/lib/portforge" "$prefix/share/doc/portforge"
echo "PortForge was removed from $prefix."

if [ ! -d "$home" ]; then exit 0; fi
if [ "$purge" = no ]; then
    echo "Your sites, databases, backups and settings are still in:"
    echo "    $home"
    exit 0
fi
[ -d "$home/config" ] || die "$home does not look like a PortForge folder; it was not deleted"
if [ "$yes" = no ]; then
    echo "This permanently deletes all sites, databases, backups and settings in"
    echo "    $home"
    printf 'Type "delete" to continue: '
    read -r answer || answer=
    if [ "$answer" != delete ]; then
        echo "Nothing was deleted."
        exit 0
    fi
fi
rm -rf "$home"
echo "$home was deleted."
