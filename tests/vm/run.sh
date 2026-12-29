#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Frema01
# Boot throwaway VMs and test the driver against the simulated adapter.
# Nothing is loaded into the kernel of the host.
#
# Needs qemu-system (for the architecture of the host), busybox, cpio, iw, the
# file regulatory.db (wireless-regdb), and the firmware rtw8822b_fw.bin
# (firmware-realtek or linux-firmware), and hostapd and wpasupplicant for the
# connections. The kernel image must be readable.
#
# usage: run.sh <build dir> [group...]
# JOBS=<n> sets how many VMs run at the same time.
#
# The groups that start with "real" use a real adapter, which is lent to the VM:
# ADAPTER=2357:0138 SSID=<your network> run.sh <build dir> realgj
# You must be allowed to write to the USB device, and qemu must know usb-host.
# gj is this driver and rtw is rtw88. SSID is optional for those that only listen:
#   realgj     realrtw      some channels
#   realallgj  realallrtw   every channel and width that the country allows
#   realdeafgj realdeafrtw  does the radio hear anything after each change?
#   realhopgj  realhoprtw   quick channel changes, and what the frames say
#   reallonggj reallongrtw  a long time on two channels
#   realswitch              ask the adapter to change to USB 3, see below
#   realcycle               up and down, restart, unbind and reload
# These send, and only to the network in SSID, apart from the search:
#   realwifigj realwifirtw  a search, and authentication without a password
#   realnetgj  realnetrtw   a complete connection, start it with connect.sh
#   realaskgj  realaskrtw   probe requests with each rate, on CHANNELS (2462)
# They keep the adapter in the USB mode it is in. After realswitch it comes back as
# a new device, and in a virtual machine you may have to connect it again.
# Use a network that is yours, or that you may test. COUNTRY is where
# you are, for example NO. Without it, sending on 5 GHz is not allowed. MINUTES is
# how long reallonggj and reallongrtw stay on each channel (default 1).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$1; shift
[ $# -gt 0 ] || set -- vanish reload inject capture unplug radio \
	radious data active recover unload compare modes replug usb \
	wpatwo wpathree versustwo versusthree keys roam warm \
	crash leave both ciphers neighbour shared follow stopped ordinary
kver=${KVER:-$(uname -r)}
kernel=${KERNEL:-/boot/vmlinuz-$kver}
jobs=${JOBS:-$(nproc)}
root=$out/initramfs
usb=
if [ -n "${ADAPTER:-}" ]; then
	"$here/find_adapter.sh" "$ADAPTER"
	usb="-device qemu-xhci -device usb-host,vendorid=0x${ADAPTER%:*},productid=0x${ADAPTER#*:}"
	jobs=1
fi

case $(uname -m) in
aarch64)
	qemu="qemu-system-aarch64 -M virt -cpu max,pauth-impdef=on"
	console=ttyAMA0 ;;
x86_64)
	qemu="qemu-system-x86_64 -M q35 -cpu max"
	console=ttyS0 ;;
*)
	echo "run.sh: $(uname -m) is not supported" >&2
	exit 1 ;;
esac
[ -w /dev/kvm ] && qemu="$qemu -accel kvm"
[ -r "$kernel" ] || { echo "run.sh: cannot read $kernel" >&2; exit 1; }

# Find a file from the firmware directory, which may be compressed.
firmware() {
	for f in "/lib/firmware/$1" "/lib/firmware/$1.xz" "/lib/firmware/$1.zst"; do
		[ -e "$f" ] || continue
		unpack "$f" "$root/lib/firmware/$1"
		return
	done
	echo "run.sh: /lib/firmware/$1 is missing" >&2
	exit 1
}

unpack() {	# from, to
	case $1 in
	*.xz) xz -dc "$1" > "$2" ;;
	*.zst) zstd -qdcf "$1" > "$2" ;;
	*) cp -L "$1" "$2" ;;
	esac
}

rm -rf "$root" "$out"/vm-*.log
mkdir -p "$root/bin" "$root/m" "$root/proc" "$root/sys" "$root/dev" \
	"$root/lib/firmware/rtw88"
firmware rtw88/rtw8822b_fw.bin
firmware regulatory.db
firmware regulatory.db.p7s
busybox=$(command -v busybox)
cp "$busybox" "$root/bin/busybox"
for a in $(busybox --list); do ln -sf busybox "$root/bin/$a"; done
ldd "$busybox" 2>/dev/null > "$out/libs" || true
for p in iw hostapd hostapd_cli wpa_supplicant wpa_cli; do
	path=$(PATH=$PATH:/usr/sbin:/sbin command -v $p) ||
		{ echo "run.sh: $p is missing" >&2; exit 1; }
	cp "$path" "$root/bin/"
	ldd "$path" >> "$out/libs"
done
grep -o '/[^ ]*' "$out/libs" | grep '\.so' | sort -u |
while read -r lib; do
	mkdir -p "$root$(dirname "$lib")"; cp -L "$lib" "$root$lib"
done
cc="cc -std=gnu11 -Wall -Wextra -Werror -O1 -static"
$cc "$here/fake_adapter.c" "$here/fake_air.c" -o "$root/fake_adapter"
$cc "$here/airtool.c" -o "$root/airtool"
for m in libcomposite usb_f_fs dummy_hcd mac80211 af_packet rtw88_8822bu \
	 mac80211_hwsim ccm ctr cmac gcm xhci-pci; do
	/sbin/modprobe -S "$kver" --show-depends "$m" | awk '/^insmod/ {print $2}' |
	while read -r path; do
		name=$(basename "$path" | sed 's/\.ko.*//')
		[ -e "$root/m/$name.ko" ] || unpack "$path" "$root/m/$name.ko"
		echo "$name.ko"
	done > "$root/m/$m.list"
done
cp "$here/../../src/gjallar.ko" "$root/m/"
mkdir -p "$out/usb_fault"
cp "$here/usb_fault.c" "$out/usb_fault/"
echo "obj-m := usb_fault.o" > "$out/usb_fault/Makefile"
make -s -C "/lib/modules/$kver/build" M="$(cd "$out/usb_fault" && pwd)" \
	modules > "$out/usb_fault/log" 2>&1 || { cat "$out/usb_fault/log"; exit 1; }
cp "$out/usb_fault/usb_fault.ko" "$root/m/"
cp "$here/init.sh" "$root/init"
chmod +x "$root/init"
printf %s "${SSID:-}" > "$root/ssid"
echo "${CHANNELS:-2462}" > "$root/channels"
echo "${COUNTRY:-}" > "$root/country"
echo "${MINUTES:-1}" > "$root/minutes"
if [ -n "${WPA_CONF:-}" ]; then
	# It has the key to a real network, so nothing of it may stay here.
	trap 'rm -f "$root/wpa.conf" "$out/initramfs.cpio"' EXIT
	trap 'exit 1' INT TERM
	(umask 077; cp "$WPA_CONF" "$root/wpa.conf"; : > "$out/initramfs.cpio")
fi
(cd "$root" && find . | cpio -o -H newc --quiet) > "$out/initramfs.cpio"

# Memory that is used after it was freed must be noticed. slub_debug does that
# for small pieces, and this for whole pages.
poison="init_on_free=1 page_poison=1 debug_pagealloc=on kfence.sample_interval=100"

for g in "$@"; do echo "$g"; done | xargs -P "$jobs" -I '{}' sh -c "
	timeout --foreground $((180 + ${MINUTES:-1} * 120)) $qemu $usb -smp 2 -m 384 -nographic -no-reboot -nic none \
		-kernel '$kernel' -initrd '$out/initramfs.cpio' \
		-append 'console=$console quiet panic=-1 oops=panic slub_debug=FZPU $poison gjtest={}' \
		< /dev/null > '$out/vm-{}.log' 2>&1 || true"

status=0
for g in "$@"; do
	echo "== $g ($(grep -a -o 'after [0-9]* s' "$out/vm-$g.log" || true))"
	tr -d '\r' < "$out/vm-$g.log" | grep -a '^RESULT' | cut -d' ' -f2- || true
	if ! grep -aq 'GROUP DONE' "$out/vm-$g.log"; then
		echo "VM did not finish, see $out/vm-$g.log"; status=1
	fi
	! grep -aq '^RESULT.*FAIL' "$out/vm-$g.log" || status=1
done
exit $status
