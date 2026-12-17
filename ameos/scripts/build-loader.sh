#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Build ame-loader from source and install it into a root directory.
#
# The binary is never committed to the repository: it must be compiled on the
# target platform (native FreeBSD) and installed over the overlay result.
#
# Usage:
#   sh ameos/scripts/build-loader.sh [--plan] [--destdir DIR]
#
# Options:
#   --plan, --dry-run  Print the build and install steps without changing
#                      anything (works on any POSIX host).
#   --destdir DIR      Absolute root to install into (default: /). The
#                      directory must already exist.
#   --help             Show this message.
set -eu

fail() { printf 'build-loader: %s\n' "$*" >&2; exit 1; }

usage() {
    sed -n '3,/^set -eu/{ /^set -eu/d; s/^# \{0,1\}//; p; }' "$0"
}

plan=no
destdir=/
destdir_given=no

while [ "$#" -gt 0 ]; do
    case "$1" in
    --plan|--dry-run) plan=yes; shift ;;
    --destdir)
        [ "$#" -ge 2 ] || fail "missing value for $1"
        destdir=$2
        destdir_given=yes
        shift 2
        ;;
    --help) usage; exit 0 ;;
    *) fail "unknown argument: $1" ;;
    esac
done

case "$destdir" in
/*) ;;
*) fail '--destdir must be an absolute path' ;;
esac
if [ "$plan" = no ] || [ "$destdir_given" = yes ]; then
    [ -d "$destdir" ] || fail "destdir does not exist: $destdir"
fi

scriptdir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
root=$(CDPATH= cd -- "$scriptdir/../.." && pwd -P)
manifest="$root/ameos/Cargo.toml"
[ -f "$manifest" ] || fail "workspace manifest not found: $manifest"

# Strip any trailing slashes (including multiple slashes) to avoid `//usr/...`.
while [ "$destdir" != / ] && [ "${destdir%/}" != "$destdir" ]; do
    destdir=${destdir%/}
done
dest_prefix="${destdir%/}"
dest="$dest_prefix/usr/local/sbin/ame-loader"
built="$root/ameos/target/release/ame-loader"

printf 'build-loader: cargo build --release --locked --manifest-path ameos/Cargo.toml -p ame-loader\n'
printf 'build-loader: install -m 0755 %s -> %s\n' "ameos/target/release/ame-loader" "$dest"

if [ "$plan" = yes ]; then
    printf 'build-loader: plan only, nothing was built or installed\n'
    exit 0
fi

[ "$(uname -s)" = FreeBSD ] || fail 'building the loader requires native FreeBSD'
command -v cargo >/dev/null 2>&1 || fail 'cargo is required'

# Build into the workspace host target directory, whatever the caller exported.
unset CARGO_TARGET_DIR CARGO_BUILD_TARGET
cargo build --release --locked --manifest-path "$manifest" -p ame-loader
[ -f "$built" ] || fail "build did not produce $built"

mkdir -p "$(dirname -- "$dest")"
tmp="$dest.build-loader.tmp"
trap 'rm -f "$tmp"' EXIT INT TERM
cp "$built" "$tmp"
chmod 755 "$tmp"
mv "$tmp" "$dest"
trap - EXIT INT TERM
printf 'build-loader: installed %s\n' "$dest"
