#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Apply the AmeOS overlay onto a staged root (DESTDIR) or a live system.
# Substitutes @TOKEN@ placeholders and installs each profile-applicable file
# with the same relative path it has under ameos/overlay/.
#
# Usage:
#   sh ameos/scripts/apply-overlay.sh --profile NAME --destdir /mnt [--commit SHA] [--dry-run]
#
# Options:
#   --profile NAME   Build profile name (must exist in ameos/profiles/).
#   --destdir DIR    Root to install into (must already exist).
#   --commit SHA     Override @SOURCE_COMMIT@ (used for exported tar snapshots).
#   --dry-run        Print what would happen without touching any files.
#   --help           Show this message.
#
# Token substitution:
#   @AMEOS_VERSION@     from the profile .conf
#   @AMEOS_VARIANT@     "Desktop" when WITH_PACKAGES=yes, otherwise "Console"
#   @AMEOS_VARIANT_ID@  "desktop" when WITH_PACKAGES=yes, otherwise "console"
#   @SOURCE_COMMIT@     --commit, $AMEOS_SOURCE_COMMIT, or HEAD commit SHA
#   @FREEBSD_REVISION@  from sys/conf/newvers.sh
#   @FREEBSD_BRANCH@    from sys/conf/newvers.sh
#   @PKG_ABI@           from the profile .conf (package profiles)
#   @PKG_REPO_BRANCH@   from the profile .conf (package profiles)
set -eu

fail() { printf 'apply-overlay: %s\n' "$*" >&2; exit 1; }

usage() {
    sed -n '3,/^set -eu/{ /^set -eu/d; s/^# \{0,1\}//; p; }' "$0"
}

# Escape \, &, and | so arbitrary values cannot corrupt `sed s|...|...|g`.
escape_sed_repl() {
    printf '%s' "$1" | LC_ALL=C sed -e 's/\\/\\\\/g' -e 's/[&|]/\\&/g'
}

profile=
destdir=
commit_override="${AMEOS_SOURCE_COMMIT:-}"
dry_run=no

while [ "$#" -gt 0 ]; do
    case "$1" in
    --profile)  [ "$#" -ge 2 ] || fail "missing value for $1"; profile=$2;  shift 2 ;;
    --destdir)  [ "$#" -ge 2 ] || fail "missing value for $1"; destdir=$2;  shift 2 ;;
    --commit)   [ "$#" -ge 2 ] || fail "missing value for $1"; commit_override=$2; shift 2 ;;
    --dry-run)  dry_run=yes; shift ;;
    --help)     usage; exit 0 ;;
    *)          fail "unknown argument: $1" ;;
    esac
done

[ -n "$profile" ]  || fail '--profile is required'
case "$profile" in
*[!a-zA-Z0-9._-]*|*..*) fail "invalid --profile name: $profile" ;;
esac
[ -n "$destdir" ]  || fail '--destdir is required'
[ -d "$destdir" ]  || fail "destdir does not exist: $destdir"

# Normalize trailing slashes so `--destdir /` never produces `//etc/...`.
while [ "$destdir" != / ] && [ "${destdir%/}" != "$destdir" ]; do
    destdir=${destdir%/}
done
dest_prefix="${destdir%/}"

scriptdir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
root=$(CDPATH= cd -- "$scriptdir/../.." && pwd -P)
overlay="$root/ameos/overlay"
profile_conf="$root/ameos/profiles/$profile.conf"

[ -f "$profile_conf" ] || fail "profile not found: $profile_conf"
[ -d "$overlay" ]      || fail "overlay directory not found: $overlay"

# Source the profile to get AMEOS_VERSION and optional desktop tokens.
# shellcheck source=/dev/null
. "$profile_conf"
[ -n "${AMEOS_VERSION:-}" ] || fail "AMEOS_VERSION not set by profile"

with_packages="${WITH_PACKAGES:-no}"
pkg_abi="${PKG_ABI:-}"
pkg_repo_branch="${PKG_REPO_BRANCH:-}"

case "$with_packages" in
yes)
    [ -n "$pkg_abi" ]         || fail "profile $profile sets WITH_PACKAGES=yes without PKG_ABI"
    [ -n "$pkg_repo_branch" ] || fail "profile $profile sets WITH_PACKAGES=yes without PKG_REPO_BRANCH"
    variant="Desktop"
    variant_id="desktop"
    ;;
no)
    variant="Console"
    variant_id="console"
    ;;
*)
    fail "invalid WITH_PACKAGES value in $profile: $with_packages"
    ;;
esac

# Read FreeBSD version tokens from the newvers.sh in the source tree.
version_file="$root/sys/conf/newvers.sh"
[ -f "$version_file" ] || fail "sys/conf/newvers.sh not found in source tree"
freebsd_revision=$(sed -n 's/^REVISION="\([^"]*\)"$/\1/p' "$version_file")
freebsd_branch=$(sed -n 's/^BRANCH="\([^"]*\)"$/\1/p' "$version_file")
[ -n "$freebsd_revision" ] || fail "could not parse REVISION from newvers.sh"
[ -n "$freebsd_branch" ]   || fail "could not parse BRANCH from newvers.sh"

# Use explicit commit override when provided (e.g. archived release snapshot),
# otherwise HEAD commit, falling back to 'unknown' outside a git checkout.
if [ -n "$commit_override" ]; then
    case "$commit_override" in
    *[!a-zA-Z0-9._-]*) fail "invalid --commit value: $commit_override" ;;
    esac
    source_commit="$commit_override"
else
    source_commit=$(git -C "$root" rev-parse HEAD 2>/dev/null || printf 'unknown')
fi

printf 'apply-overlay: profile=%s  variant=%s  AmeOS=%s  FreeBSD=%s-%s  commit=%s\n' \
    "$profile" "$variant_id" "$AMEOS_VERSION" "$freebsd_revision" "$freebsd_branch" \
    "$source_commit"
[ "$dry_run" = no ] || printf 'apply-overlay: dry-run mode — no files will be written\n'

sed_version=$(escape_sed_repl "$AMEOS_VERSION")
sed_variant=$(escape_sed_repl "$variant")
sed_variant_id=$(escape_sed_repl "$variant_id")
sed_commit=$(escape_sed_repl "$source_commit")
sed_revision=$(escape_sed_repl "$freebsd_revision")
sed_branch=$(escape_sed_repl "$freebsd_branch")
sed_pkg_abi=$(escape_sed_repl "$pkg_abi")
sed_pkg_branch=$(escape_sed_repl "$pkg_repo_branch")

# Collect overlay files into a temporary list so `find`/`sort` errors cannot be
# hidden by a POSIX pipeline, and clean up any temp files on exit or signal.
list_file=$(mktemp "${TMPDIR:-/tmp}/ameos-overlay-list.XXXXXX")
raw_list=$(mktemp "${TMPDIR:-/tmp}/ameos-overlay-raw.XXXXXX")
active_tmp=
cleanup() {
    rm -f "$list_file" "$raw_list" ${active_tmp:+"$active_tmp"}
}
trap cleanup EXIT INT TERM

find "$overlay" -type f ! -name 'README.md' > "$raw_list"
LC_ALL=C sort "$raw_list" > "$list_file"

while IFS= read -r src; do
    rel="${src#"$overlay/"}"

    # Package repository configuration and Wayfire/AmeDE desktop session files
    # belong only to package-enabled desktop profiles.
    if [ "$with_packages" != yes ]; then
        case "$rel" in
        etc/pkg/*|etc/xdg/wayfire/*|usr/local/bin/amede-session|usr/local/share/wayland-sessions/*)
            continue
            ;;
        esac
    fi

    dest="$dest_prefix/$rel"

    if [ "$dry_run" = yes ]; then
        printf '  would install: %s\n' "/$rel"
        continue
    fi

    # Create parent directories if needed.
    dest_dir=$(dirname "$dest")
    mkdir -p "$dest_dir"

    # Substitute tokens.  Use a temp file so a failure mid-write doesn't
    # leave a partially-written destination.
    tmp="${dest}.apply-overlay.tmp"
    active_tmp="$tmp"
    # Binary files (any NUL byte) are copied verbatim: running sed over them
    # would corrupt them or fail on BSD sed with "illegal byte sequence".
    if LC_ALL=C tr -d '\000' < "$src" | cmp -s - "$src"; then
        LC_ALL=C sed \
            -e "s|@AMEOS_VERSION@|$sed_version|g" \
            -e "s|@AMEOS_VARIANT@|$sed_variant|g" \
            -e "s|@AMEOS_VARIANT_ID@|$sed_variant_id|g" \
            -e "s|@SOURCE_COMMIT@|$sed_commit|g" \
            -e "s|@FREEBSD_REVISION@|$sed_revision|g" \
            -e "s|@FREEBSD_BRANCH@|$sed_branch|g" \
            -e "s|@PKG_ABI@|$sed_pkg_abi|g" \
            -e "s|@PKG_REPO_BRANCH@|$sed_pkg_branch|g" \
            "$src" > "$tmp"
    else
        cp "$src" "$tmp"
    fi

    # Set executable mode BEFORE moving into place so live systems never see
    # a non-executable window.
    case "$rel" in
    usr/local/sbin/*|usr/local/bin/*|usr/sbin/*|usr/bin/*|etc/rc.d/*)
        chmod 755 "$tmp"
        ;;
    esac

    mv "$tmp" "$dest"
    active_tmp=
    printf '  installed: %s\n' "/$rel"
done < "$list_file"

printf 'apply-overlay: done\n'
