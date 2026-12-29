#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Frema01
# Check that a USB adapter is there, and that this user may lend it to a VM.
#
# usage: find_adapter.sh 2357:0138
set -eu
for d in /sys/bus/usb/devices/*; do
	[ -e "$d/idVendor" ] || continue
	[ "$(cat "$d/idVendor"):$(cat "$d/idProduct")" = "$1" ] || continue
	node=$(printf '/dev/bus/usb/%03d/%03d' "$(cat "$d/busnum")" "$(cat "$d/devnum")")
	[ -w "$node" ] && exit 0
	echo "The adapter $1 is there, but you may not use $node." >&2
	echo "A udev rule can give your user access to it." >&2
	exit 1
done
echo "There is no adapter $1 here. Is it plugged in?" >&2
echo "If this is a virtual machine, connect the adapter to it first." >&2
exit 1
