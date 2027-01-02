#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2027 Frema01
#
# Measures monitor mode with a real adapter on an ordinary machine, and compares
# Gjallar with rtw88. Build first, and run as root. Only the one adapter is
# touched. Afterwards it is back with the driver it had.
#
#	tests/radio/run.sh compare [rounds]	deafness, labels, frames, time per change
#	tests/radio/run.sh channels [rounds]	every channel that is allowed here
#	tests/radio/run.sh hop [minutes]	Gjallar alone, over all of them
#	tests/radio/run.sh inject <network>	20 probe requests with each rate
#	tests/radio/run.sh cycle		up and down, unbind, load again
#	tests/radio/run.sh long [minutes]	Gjallar alone, on two channels
#	tests/radio/summary.py <file>		sums up what compare wrote
#
# Inject only into a network of your own. ADAPTER is the USB id. Except for
# channels and hop, the channels are 11 and 36. A driver that crashes takes the
# machine with it.

PATH=$PATH:/usr/sbin:/sbin
here=$(cd "$(dirname "$0")" && pwd)
top=$here/../..
adapter=${ADAPTER:-2357:0138}
tool=$top/build/airtool
rtw=${RTW:-rtw88_8822bu}

fail() { echo "$1" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail "run this as root"
[ -e "$top/src/gjallar.ko" ] || fail "run make first"
mkdir -p "$top/build"
cc -std=gnu11 -O1 -static "$here/../vm/airtool.c" -o "$tool" || exit 1

for d in /sys/bus/usb/devices/*; do
	[ "$(cat "$d/idVendor" 2>/dev/null):$(cat "$d/idProduct" 2>/dev/null)" = "$adapter" ] && usb=${d##*/}:1.0
done
[ -n "$usb" ] || fail "no adapter $adapter"
dev=/sys/bus/usb/devices/$usb

driver() { [ -e "$dev/driver" ] && basename "$(readlink -f "$dev/driver")"; }
netdev() { ls "$dev/net" 2>/dev/null | head -1; }
phy() { ls "$dev/ieee80211" 2>/dev/null | head -1; }
stat() { cat "/sys/kernel/debug/ieee80211/$(phy)/gjallar/$1" 2>/dev/null; }
switch_of() {	# the radio switch of this adapter
	for r in /sys/class/rfkill/*; do
		[ "$(cat "$r/name")" = "$(phy)" ] && echo "$r"
	done
}

take() {	# the driver that gets the adapter
	[ "$(driver)" = "$1" ] && return
	[ -z "$(driver)" ] || echo -n "$usb" > "$dev/driver/unbind"
	sleep 1
	if [ "$1" = gjallar ] && [ ! -d /sys/module/gjallar ]; then
		modprobe mac80211; sync
		insmod "$top/src/gjallar.ko" usb3="${USB3:-0}" || return 1
	else
		modprobe "$1" 2>/dev/null
		[ "$(driver)" = "$1" ] || echo -n "$usb" > "/sys/bus/usb/drivers/$1/bind" || return 1
	fi
	for _ in $(seq 50); do [ -n "$(netdev)" ] && break; sleep 0.1; done
	sleep 1.5	# udev gives the interface its name
	[ "$(driver)" = "$1" ]
}

monitor() {	# extra flags
	w=$(netdev)
	nmcli dev set "$w" managed no 2>/dev/null
	echo 0 > "$(switch_of)/soft"
	ip link set "$w" down
	iw dev "$w" set type monitor || return 1
	[ -z "$1" ] || iw dev "$w" set monitor $1 || return 1
	ip link set "$w" up
}

start() {
	take "$1" && monitor "$2" && return
	echo "$1 could not start"
	return 1
}

set_channel() { iw dev "$w" set freq $(echo "$1" | tr _ ' '); }

was=$(driver)
blocked=$(cat "$(switch_of)/soft" 2>/dev/null)
loaded=$([ -d /sys/module/gjallar ] && echo yes)
give_back() {
	trap - EXIT
	if [ "$(driver)" = "$was" ]; then
		ip link set "$w" down; iw dev "$w" set type managed
	elif [ -n "$was" ]; then
		take "$was"
	fi
	[ -n "$loaded" ] || rmmod gjallar 2>/dev/null
	[ "$blocked" != 1 ] || echo 1 > "$(switch_of)/soft"
}
trap give_back EXIT
trap 'exit 1' INT TERM

compare_one() {
	start "$1" || return
	n=0; deaf=0
	for c in 2462 2412 2437 2462 5180 2412 2462 5180 2437 2412 5180 2462; do
		set_channel $c; n=$((n + 1))
		case "$("$tool" listen "$w" 400 "")" in frames=0*) deaf=$((deaf + 1)) ;; esac
	done
	echo "$1 deaf $deaf of $n"
	for c in 2462 5180; do
		set_channel $c; echo "$1 heard $c $("$tool" count "$w" 5000)"
	done
	out=$(mktemp)
	"$tool" labels "$w" 12000 > "$out" & job=$!
	while kill -0 $job 2>/dev/null; do
		for c in 2412 5180 2462 5180_80MHz 2437 5500 2462_HT40- 5180_HT40+; do
			set_channel $c || echo "$1 refused $c"
			sleep 0.15
		done
	done
	odd_labels "$out" "$1"
	echo "$1 labels $(tail -1 "$out")"; rm -f "$out"
	python3 -I "$here/switchtime.py" "$w" 40 | sed "s/^/$1 /"
	[ "$1" = gjallar ] && echo "$1 counters jams=$(stat rx_jams) restarts=$(stat restarts) usb=$(stat rx_usb_errors) corrupt=$(stat rx_corrupt)"
}

compare() {
	for r in $(seq "${1:-4}"); do
		echo "round $r"
		if [ $((r % 2)) = 1 ]; then
			compare_one "$rtw"; compare_one gjallar
		else
			compare_one gjallar; compare_one "$rtw"
		fi
	done
}

# A strong network may be heard 80 MHz away, such as 36 on 52. That is no wrong label.
odd_labels() { sed -n 's/^\(sent on .*\), .* dBm$/\1/p' "$1" | sort | uniq -c | sed "s/^ */$2 odd /"; }

allowed() { iw phy "$(phy)" info | sed -n '/disabled/d; s/.*\* \([0-9]*\)[.0-9]* MHz \[.*/\1/p'; }

channels_one() {
	start "$1" || return
	for c in $(allowed) 2462_HT40- 5180_HT40+ 5180_80MHz 5260_80MHz 5500_80MHz 5580_80MHz 5660_80MHz 5745_80MHz; do
		set_channel $c || { echo "$1 refused $c"; continue; }
		echo "$1 channel $c $("$tool" count "$w" 1100)"
	done
}

channels() {
	for r in $(seq "${1:-2}"); do
		echo "round $r"
		if [ $((r % 2)) = 1 ]; then
			channels_one "$rtw"; channels_one gjallar
		else
			channels_one gjallar; channels_one "$rtw"
		fi
	done
}

hop() {	# a fifth of a second on each, and a look at the counters now and then
	start gjallar || return
	out=$(mktemp); ms=$((${1:-5} * 60000)); n=0; list=$(allowed)
	"$tool" labels "$w" $ms > "$out" & job=$!
	while kill -0 $job 2>/dev/null; do
		for c in $list; do
			set_channel $c || echo "refused $c"
			n=$((n + 1)); sleep 0.2
		done
		[ $((n / 38 % 8)) = 0 ] && echo "$n changes jams=$(stat rx_jams) restarts=$(stat restarts) usb=$(stat rx_usb_errors) frames=$(stat rx_frames) slowest=$(stat channel_switch_max_us)us"
	done
	odd_labels "$out" gjallar
	echo "gjallar labels $(tail -1 "$out"), $n changes"; rm -f "$out"
}

inject() {	# hl0 is HT MCS 0 with a long guard interval, ht0 with a short one
	[ -n "$1" ] || fail "which network? It must be your own"
	for d in gjallar "$rtw"; do
		start $d "control otherbss" || continue
		for c in 2462 5180; do
			set_channel $c; sleep 0.5
			for r in 2 12 108 hl0 ht0 hl7 ht7; do
				[ $c = 5180 ] && [ $r = 2 ] && continue
				echo "$d $c rate $r: $("$tool" ask "$w" "$1" $r 20)"
			done
		done
	done
}

heard=0; tries=0
hears() {
	tries=$((tries + 1)); set_channel 2462
	case "$("$tool" listen "$w" 700 "")" in
	frames=0*) echo "$1: deaf" ;;
	frames=*) heard=$((heard + 1)) ;;
	*) echo "$1: no answer" ;;
	esac
}

cycle() {
	start gjallar || return
	for r in $(seq 8); do
		ip link set "$w" down && ip link set "$w" up; hears up-again-$r
	done
	for r in 1 2; do
		"$tool" listen "$w" 2000 "" > /dev/null 2>&1 & job=$!
		sleep 0.5; echo -n "$usb" > "$dev/driver/unbind"; wait $job
		start gjallar && hears after-unbind-$r
	done
	for r in 1 2 3; do
		rmmod gjallar; start gjallar && hears after-reload-$r
	done
	echo "heard $heard of $tries times"
}

long() {
	start gjallar || return
	end=$(($(cut -d. -f1 /proc/uptime) + ${1:-60} * 60))
	while [ "$(cut -d. -f1 /proc/uptime)" -lt $end ]; do
		for c in 2462 5180; do
			set_channel $c; r=$("$tool" count "$w" 29500)
			echo "$(cut -d. -f1 /proc/uptime) $c $r jams=$(stat rx_jams) restarts=$(stat restarts) usb=$(stat rx_usb_errors) resets=$(stat usb_resets) corrupt=$(stat rx_corrupt)"
		done
	done
}

case "$1" in
compare|channels|hop|inject|cycle|long) "$@" ;;
*) sed -n '5,21s/^# \{0,1\}//p' "$0"; exit 2 ;;
esac
