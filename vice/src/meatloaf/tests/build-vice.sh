#!/bin/sh
# Meatloaf - A Commodore 64/128 multi-device emulator
# https://github.com/idolpx/meatloaf
# Copyright(C) 2027 James Johnston
#
# Meatloaf is free software : you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# Meatloaf is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with Meatloaf. If not, see <http://www.gnu.org/licenses/>.
#
# Builds x64sc, x64 and c1541 without a display or sound, for the tests.
#
#   build-vice.sh <build-dir> [program...]
#
# Leaves <build-dir>/src/x64sc, x64 and c1541, and the other programs of VICE
# that are named, such as x128 or vsid. Nothing is written to the
# repository: autogen.sh changes the tree it runs in, so the build uses a copy
# in <build-dir>/vice-source. Run it again after an edit and only the files
# that changed are copied and compiled.
#
# Needs (Ubuntu): build-essential autoconf automake pkg-config flex byacc
# dos2unix xa65 texinfo rsync git, and cc65 for the C64 test programs.

set -eu

if [ $# -lt 1 ]; then
    echo "usage: $0 <build-dir> [program...]" >&2
    exit 2
fi

vice=$(cd "$(dirname "$0")/../../.." && pwd)
mkdir -p "$1"
build=$(cd "$1" && pwd)
copy=$build/vice-source
shift
jobs=$(nproc 2>/dev/null || echo 4)

case "$build/" in
    "$vice"/*) echo "$0: the build folder must be outside $vice" >&2; exit 2;;
esac

# Runs a command with its output in a log file, which is shown if it fails.
quiet() {
    log=$1
    shift
    if ! "$@" > "$log" 2>&1 < /dev/null; then
        echo "$0: failed: $*" >&2
        tail -n 40 "$log" >&2
        echo "$0: the whole output is in $log" >&2
        exit 1
    fi
}

# Copy by content, not by time, so that a file which did not change keeps its
# time in the copy and is not compiled again. ls-files lists the tracked files
# and new ones; those deleted on disk are left out, and removed from the copy.
mkdir -p "$copy"
# The list goes to a file first: in a pipe a failure of git would be lost, and
# an empty list would remove the whole copy.
(cd "$vice" && git ls-files --cached --others --exclude-standard) \
    > "$build/files.git"
LC_ALL=C sort -u "$build/files.git" | while IFS= read -r f; do
    if [ -e "$vice/$f" ]; then printf '%s\n' "$f"; fi
done > "$build/files.new"
if [ -f "$build/files" ]; then
    LC_ALL=C comm -23 "$build/files" "$build/files.new" |
        while IFS= read -r f; do rm -f "$copy/$f"; done
fi
rsync -lpD --checksum --files-from="$build/files.new" "$vice/" "$copy/"
mv "$build/files.new" "$build/files"

if [ ! -f "$build/configured" ]; then
    quiet "$build/autogen.log" sh -c "cd '$copy' && ./autogen.sh"
    quiet "$build/configure.log" sh -c "cd '$build' && '$copy/configure' \
        --enable-headlessui --enable-x64 --disable-html-docs --without-libcurl \
        --without-alsa --without-pulse --without-oss --without-portaudio \
        --without-png --disable-realdevice --disable-ethernet"
    touch "$build/configured"
fi

# First the libraries (with no programs in any folder), then our programs.
# Only walking all the folders notices an edited library source.
quiet "$build/make.log" make -C "$build/src" -j"$jobs" all bin_PROGRAMS=
quiet "$build/link.log" make -C "$build/src" -j"$jobs" x64sc x64 c1541 "$@"

echo "built: $build/src/x64sc $build/src/x64 $build/src/c1541"
