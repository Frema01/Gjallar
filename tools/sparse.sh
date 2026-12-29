#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Frema01
# Run sparse on the module. "make C=1" does not work with the kernel headers
# from Debian and Kali, because they lack a script it needs. Build first.
set -eu
cd "$(dirname "$0")/../src"
src=$PWD
kdir=${KDIR:-/lib/modules/$(uname -r)/build}
case $(uname -m) in
aarch64) arch="-D__aarch64__ -mlittle-endian" ;;
x86_64) arch="-D__x86_64__" ;;
*) echo "sparse.sh: $(uname -m) is not supported" >&2; exit 1 ;;
esac
status=0
for f in gj_*.c; do
	flags=$(sed -n 's/^savedcmd_[^ ]* := //p' ".${f%.c}.o.cmd" | head -n 1 |
		grep -oE -- '(-I ?[^ ]+|-include [^ ]+|-D[^ ]*|-isystem [^ ]+)' |
		tr '\n' ' ')
	out=$(cd "$kdir" && eval "sparse -D__CHECKER__ -D__CHECK_ENDIAN__ \
		-D__linux__ $arch -m64 $flags" \
		"$src/$f" 2>&1 | grep "$src" || true)
	[ -z "$out" ] || { echo "$out"; status=1; }
done
[ $status = 0 ] && echo "sparse: no findings"
exit $status
