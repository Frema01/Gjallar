#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Frema01
# Runs as init inside the test VM. The test group is given on the kernel
# command line as gjtest=<group>.
G=/config/usb_gadget/g
TRACE=/tmp/trace

mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
mkdir -p /tmp /ffs /config
mount -t tmpfs tmp /tmp
mount -t debugfs none /sys/kernel/debug
echo 4 > /proc/sys/kernel/printk

load() { while read -r m; do insmod "/m/$m" 2>/dev/null; done < "/m/$1.list"; }
load_gjallar() { load mac80211; insmod /m/gjallar.ko; }
result() { echo "RESULT $1 $2"; }

setup() {	# optional: options for dummy_hcd
	load libcomposite
	load usb_f_fs
	insmod /m/usbcore.ko 2>/dev/null
	insmod /m/dummy_hcd.ko $1
	grep -q ' /config ' /proc/mounts || mount -t configfs none /config
	mkdir -p $G/configs/c.1 $G/functions/ffs.gj
	echo 0x2357 > $G/idVendor
	echo 0x0138 > $G/idProduct
	ln -s $G/functions/ffs.gj $G/configs/c.1/
	mount -t functionfs gj /ffs
}

plug() {	# mode [count]
	dmesg -c >> /tmp/all
	: > $TRACE
	/fake_adapter /ffs $TRACE "$@" 2>/tmp/adapter.err &
	ADAPTER=$!
	i=0
	until grep -q READY $TRACE; do
		i=$((i + 1)); [ $i -gt 100 ] && { echo "adapter did not start"; cat /tmp/adapter.err; return 1; }
		sleep 0.05
	done
	echo dummy_udc.0 > $G/UDC
}

unplug() {
	echo "" > $G/UDC 2>/dev/null
	kill $ADAPTER 2>/dev/null
	wait $ADAPTER 2>/dev/null
}

wait_log() {	# pattern, tenths of a second
	i=0
	until dmesg | grep -qE "$1"; do
		i=$((i + 1)); [ $i -gt "$2" ] && return 1
		sleep 0.1
	done
}

ENDED='gjallar .*(cut [A-Z]|failed|unsupported|no answer)'
IDENT='2 antennas, 2 streams, RFE type 3, 02:11:22:33:44:55'

# name, mode, log line that must appear, extra shell condition
check() {
	plug "$2"
	wait_log "$ENDED" 300
	sleep 0.3
	if dmesg | grep -q "$3" && ! grep -qE 'BAD|STALL [4c]0 05 .* [124]$' $TRACE && eval "${4:-true}"; then
		result "$1" PASS
	else
		result "$1" FAIL
		dmesg | grep gjallar | tail -5
		tail -5 $TRACE
	fi
	unplug
}

FW=/lib/firmware/rtw88/rtw8822b_fw.bin
off='[ "$(grep ^W $TRACE | tail -1 | cut -c1-6)" = "W 0090" ]'

group_modes() {
	setup
	load_gjallar
	check normal normal "cut D, $IDENT" "$off && ! grep -q 'W 10a9' \$TRACE && grep -q FWOK \$TRACE"
	check warm-start warm "cut D, $IDENT" "$off && grep -q FWOK \$TRACE"
	check cut-c cut-c "cut C, $IDENT" "$off && grep -q 'W 10a9 ef' \$TRACE && grep -q FWOK \$TRACE"
	check one-stream one-stream '2 antennas, 1 streams' "$off"
	check wrong-chip wrong-chip 'unsupported chip, id 0x0d' '! grep -q ^W $TRACE'
	check no-power no-power 'register 0x0006 is .*waited' "$off"
	check no-active no-active 'register 0x0005 is .*waited' "$off"
	check short-read short-read 'no answer from the chip' '! grep -q ^W $TRACE'
	# These two break the protocol on purpose, so skip the trace check.
	for m in stall hang; do
		plug $m
		wait_log 'gjallar .*no answer from the chip' 100 && result $m PASS || result $m FAIL
		unplug
	done
	rmmod gjallar && result unload PASS || result unload FAIL
}

group_data() {
	setup
	load_gjallar
	check efuse-stuck efuse-stuck 'factory data failed: -110' "$off"
	check efuse-blank efuse-blank 'factory data failed: -61' "$off"
	check efuse-garbage efuse-garbage 'factory data failed: -22' "$off"
	check no-address no-mac 'using a random one' "$off"
	check rfe-unknown rfe-unknown 'unsupported RFE type 4' "$off"
	check fw-checksum fw-checksum 'firmware checksum is wrong' "$off"
	check fw-no-boot fw-no-boot 'loading firmware failed: -110' "$off"
	check fw-no-page fw-no-page 'loading firmware failed: -110' "$off"
	check fw-bulk-hang fw-bulk-hang 'loading firmware failed: -110' "$off"
	check fw-no-report fw-no-report 'no answer from the firmware: -110' "$off"
	cp $FW /tmp/fw
	dd if=/tmp/fw of=$FW bs=1000 count=100 2>/dev/null
	check fw-truncated normal 'firmware file is damaged' "$off && ! grep -q ^B \$TRACE"
	rm $FW
	check fw-missing normal 'rtw8822b_fw.bin failed to load' '! grep -q ^W $TRACE'
	cp /tmp/fw $FW
	check fw-back normal "cut D, $IDENT" "$off && grep -q FWOK \$TRACE"
}

group_vanish() {
	setup
	load_gjallar
	# Unplug at points spread over the whole start, including the very last.
	check before-vanish normal "cut D, $IDENT" "$off"
	total=$(grep -c '^[RWS]' $TRACE)
	runs=0 failed=0 finished=
	for n in 0 1 2 3 $(seq 25 $((total / 20)) $((total - 40))) \
		 $((total - 30)) $((total - 10)) $((total - 1)); do
		plug vanish $n
		wait_log 'probe with driver gjallar failed|cut [A-Z]' 100
		if dmesg | grep -q 'probe with driver gjallar failed'; then
			failed=$((failed + 1))
		elif dmesg | grep -q "cut D, $IDENT"; then
			finished="$finished $n"
		fi
		unplug
		runs=$((runs + 1))
	done
	# The number of polls varies a little, so the start may finish just
	# before the last few points. Anything else must be a clean failure.
	r=PASS
	set -- $finished
	[ $((failed + $#)) = $runs ] || r=FAIL
	for n; do [ $n -ge $((total - 30)) ] || r=FAIL; done
	echo "finished before the adapter vanished at:$finished"
	result "vanish-$failed-times-within-$total-transfers" $r
	check after-vanish normal "cut D, $IDENT" "$off"
}

group_replug() {
	setup
	load_gjallar
	bad=0 n=0
	while [ $n -lt 40 ]; do
		plug normal || bad=1
		usleep $((n * 25000))
		unplug
		n=$((n + 1))
	done
	[ $bad = 0 ] || result replug FAIL
	check after-40-replugs normal "cut D, $IDENT" "$off"
}

group_reload() {
	setup
	load_gjallar
	bad=0 n=0
	while [ $n -lt 10 ]; do
		plug normal
		usleep $((100000 + n * 120000))
		rmmod gjallar || bad=1
		load_gjallar || bad=1
		unplug
		n=$((n + 1))
	done
	[ $bad = 0 ] || result reload FAIL
	check after-10-reloads normal "cut D, $IDENT" "$off"
}

# Everything that is written and sent from the start of power on until the
# factory data is read must match the in-kernel driver.
# Without fe5b, which rtw88 does not set yet: it keeps USB 3 endpoints from
# stopping when the chip is busy. The group "stopped" checks it.
start_trace() { sed -n '/^W 001c/,$p' $TRACE | sed '/^W 003[0-7]/,$d' | grep '^[WB]' | grep -v '^W fe5b'; }

group_compare() {
	setup is_super_speed=1
	load_gjallar
	check superspeed normal "cut D, $IDENT" "$off && grep -q FWOK \$TRACE"
	for m in normal warm cut-c; do
		plug $m; wait_log "$ENDED" 300; start_trace > /tmp/gj.$m; unplug
	done
	rmmod gjallar
	load rtw88_8822bu
	for m in normal warm cut-c; do
		plug $m
		i=0
		until grep -q '^W 003[0-7]' $TRACE || [ $i -gt 300 ]; do i=$((i + 1)); sleep 0.1; done
		start_trace > /tmp/rtw.$m
		grep -q FWOK $TRACE || echo "rtw88 did not start the firmware"
		unplug
		if grep -q ^B /tmp/gj.$m && cmp -s /tmp/gj.$m /tmp/rtw.$m; then
			result "same-start-as-rtw88-$m-$(wc -l < /tmp/gj.$m)-steps" PASS
		else
			result "same-start-as-rtw88-$m" FAIL
			wc -l /tmp/gj.$m /tmp/rtw.$m
			diff /tmp/gj.$m /tmp/rtw.$m | head -20
		fi
	done
}

# The registers must be the same as with the in-kernel driver on each of these
# channels. The widths come in rising order, because the in-kernel driver
# leaves some 40 and 80 MHz settings behind when it goes back.
CHANNELS="2462 2412 2437_HT20 5180 5500 5825 5200_HT40- 2462_HT40- 2437_HT40+
	  5785_HT40+ 5180_80MHz 5580_80MHz 5745_80MHz"

# Registers that may differ: address, bits and why.
cat > /tmp/allowed <<'EOF'
0030 ffffffff last address read from the factory data
004c 00ff0000 LED
0100 00000200 encryption in hardware, not used here
0680 000000ff encryption in hardware, not used here
010c 00000004 collecting received frames, turned on by load in rtw88
0280 ffffffff collecting received frames
01d0 ffffffff message to the firmware, about Bluetooth
01d4 ffffffff message to the firmware, about Bluetooth
01d8 ffffffff message to the firmware, about Bluetooth
01dc ffffffff message to the firmware, about stations
01f0 ffffffff message to the firmware, about Bluetooth
01f4 ffffffff message to the firmware, about Bluetooth
01f8 ffffffff message to the firmware, about Bluetooth
01fc ffffffff message to the firmware, about stations
0440 ffffffff rates for replies to stations
04e0 000000ff copy of the last access
076c 00ff0000 Bluetooth
08a4 0000ffff follows the gain
09a4 00020000 rtw88 sets it for a moment every 2 s to clear counters
0a2c ffffffff follows the noise
0c50 000000ff gain, adjusted by rtw88 every 2 s
0e50 000000ff gain, adjusted by rtw88 every 2 s
0c90 ffffffff last write to the radio
0e90 ffffffff last write to the radio
0c94 ffffffff follows the temperature
0e94 ffffffff follows the temperature
2820 ffffffff result of the calibration in the firmware
2908 ffffffff thermometer
EOF

# On 5 GHz. 802.11b does not exist there, so Gjallar leaves its power as it was on
# the last 2.4 GHz channel. rtw88 passes channel 1 on the way, and sets it there.
{
	cat /tmp/allowed
	echo "1d00 ffffffff power of 802.11b, first antenna"
	echo "1d80 ffffffff power of 802.11b, second antenna"
} > /tmp/allowed_5ghz

# The same for a connection, where encryption and rates must be right too.
{
	grep -v 'not used here\|rates for replies' /tmp/allowed
	echo "00a8 00040000 tells Bluetooth that a scan is running"
	echo "06a0 f0000000 rtw88 also receives ACK and CTS, which nobody needs"
} > /tmp/allowed_connected

# Between two dumps from Gjallar on the same channel.
cat > /tmp/none <<'EOF'
0030 ffffffff last address read from the factory data
04e0 000000ff copy of the last access
08a4 0000ffff follows the gain
0a2c ffffffff follows the noise
0c50 000000ff gain, follows the noise
0e50 000000ff gain, follows the noise
2908 ffffffff thermometer
0c90 ffffffff last write to the radio
0e90 ffffffff last write to the radio
EOF

reg() { sed -n "s/^$2 //p" $1; }	# dump, address

dump_regs() {
	rm -f $TRACE.regs
	kill -USR1 $ADAPTER
	until [ -e $TRACE.regs ]; do usleep 5000; done
	mv $TRACE.regs "$1"
	# While the false alarms are counted from 0 again, a bit is set shortly.
	[ $((0x$(reg "$1" 0b58) & 1)) = 0 ] || [ -n "$2" ] || dump_regs "$1" again
}

set_channel() {	# interface, frequency and width joined by _
	iw dev $1 set freq $(echo $2 | tr _ ' ')
}

visit_channels() {	# interface, output directory
	mkdir -p $2
	n=10
	for c in $CHANNELS; do
		echo "# $c" >> $TRACE
		set_channel $1 $c || echo "$1: $c refused"
		usleep 60000
		dump_regs $2/$n-$c
		n=$((n + 1))
	done
	echo "# end" >> $TRACE
}

wait_phy() {
	i=0
	until [ -e /sys/class/ieee80211 ] && ls /sys/class/ieee80211 | grep -q phy; do
		i=$((i + 1)); [ $i -gt 100 ] && return 1
		sleep 0.1
	done
	PHY=phy$(ls /sys/class/ieee80211 | sed -n 's/^phy//p' | sort -n | tail -1)
	sleep 0.2
}

# The previous adapter may still be on its way out, so wait for the log first.
wait_gjallar() { wait_log 'gjallar .*cut [A-Z]' 150 && wait_phy; }

monitor_up() {	# optional: monitor flags. Makes the interface mon0.
	wait_gjallar || return 1
	iw phy $PHY interface add mon0 type monitor $1 && ip link set mon0 up &&
		# mac80211 drops injected frames if no channel has been chosen.
		# The radio is on this one already, so the driver is not asked.
		set_channel mon0 2412
}

stat() { cat /sys/kernel/debug/ieee80211/$PHY/gjallar/$1; }

# Print the registers where two dumps differ outside the allowed bits. The
# country may lower the power (1d00-1dff), but must never raise it.
compare_dumps() {	# dump, dump, allowed differences, may the power be lower
	paste -d' ' "$1" "$2" | awk -v allowed="$3" -v may_lower="$4" '
	function num(x,  i, v) {
		v = 0
		for (i = 1; i <= length(x); i++)
			v = v * 16 + index("0123456789abcdef", substr(x, i, 1)) - 1
		return v
	}
	function same(x, y, m,  i, b) {	# equal outside the mask
		for (i = 1; i <= 8; i++)
			for (b = 1; b < 16; b *= 2)
				if (bit(x, i, b) != bit(y, i, b) && !bit(m, i, b))
					return 0
		return 1
	}
	function bit(x, i, b) { return int(num(substr(x, i, 1)) / b) % 2 }
	function lower(x, y,  i) {
		for (i = 1; i <= 8; i += 2)
			if (num(substr(x, i, 2)) > num(substr(y, i, 2)))
				return 0
		return 1
	}
	BEGIN { while ((getline line < allowed) > 0) { split(line, w, " "); mask[w[1]] = w[2] } }
	{
		x = $2 ""; y = $4 ""
		if ($1 "" != $3 "") print "misaligned"
		if (x == y) next
		if (($1 in mask) && same(x, y, mask[$1])) next
		if (may_lower && $1 >= "1d00" && $1 <= "1dff" && lower(x, y)) next
		print $1, x, y
	}
	END { if (NR < 3000) print "too few registers:", NR }'
}

compare_radio() {	# may the power be lower
	grep -q BAD /tmp/gj/trace && { grep BAD /tmp/gj/trace | head -3; result radio-trace FAIL; }
	for f in /tmp/gj/[1-9]*; do
		b=$(basename $f)
		case ${b#*-} in
		5*) allowed=/tmp/allowed_5ghz ;;
		*) allowed=/tmp/allowed ;;
		esac
		compare_dumps $f /tmp/rtw/$b $allowed $1 > /tmp/d
		if [ -s /tmp/d ]; then
			result "same-registers-as-rtw88-${b#*-}" FAIL
			head -20 /tmp/d
		else
			result "same-registers-as-rtw88-${b#*-}" PASS
		fi
	done
	for d in gj rtw; do
		awk -v d=$d '/^#/ {if (l) printf " %s=%d", l, n; l = $2; n = 0} /^[RW]/ {n++}
			END {print " <- transfers per channel change,", d}' /tmp/$d/trace
	done
}

run_radio() {	# country, may the power be lower
	setup is_super_speed=1
	load_gjallar
	[ -z "$1" ] || { iw reg set $1; sleep 0.5; }
	plug normal
	monitor_up || { result radio-start FAIL; return; }
	visit_channels mon0 /tmp/gj
	cp $TRACE /tmp/gj/trace
	# The way to a channel must not matter: back from 80 MHz.
	set_channel mon0 2462; usleep 60000; dump_regs /tmp/again
	compare_dumps /tmp/gj/10-2462 /tmp/again /tmp/none > /tmp/d
	if [ -s /tmp/d ]; then
		result back-to-first-channel FAIL; head /tmp/d
	else
		result back-to-first-channel PASS
	fi
	ip link set mon0 down
	unplug
	rmmod gjallar
	load rtw88_8822bu
	plug normal
	wait_phy
	iw dev wlan0 set type monitor
	ip link set wlan0 up
	visit_channels wlan0 /tmp/rtw
	cp $TRACE /tmp/rtw/trace
	unplug
	compare_radio $2
}

group_radio() { run_radio "" 1; }
group_radious() { run_radio US 1; }

field() { echo "$1" | tr ' ' '\n' | sed -n "s/^$2=//p"; }

# Capture on one channel, and while changing channels. Each beacon says which
# channel it was sent on.
group_capture() {
	setup is_super_speed=1
	load_gjallar
	for m in normal no-channel; do
		plug $m
		monitor_up || { result capture-start FAIL; return; }
		l=$(lines)
		set_channel mon0 2437_HT20
		# The receive paths (0808) before the gain (0c50, 0e50). In the other
		# order a real radio is often deaf, see restart_receiver().
		tail -n +$l $TRACE | awk '$1 == "W" { last[$2] = NR }
			END { exit !(last["0808"] && last["0c50"] > last["0808"] && last["0e50"] > last["0808"]) }' &&
			result receive-mode-$m PASS || result receive-mode-$m FAIL
		out=$(/airtool capture mon0 1500); echo "$m, one channel: $out"
		if [ $? = 0 ] && [ $(field "$out" right) -gt 200 ] && [ $(field "$out" gaps) = 0 ] &&
		   [ $(field "$out" back) = 0 ] && [ $(field "$out" control) -gt 100 ] &&
		   [ $(field "$out" damaged) = 0 ] && [ $(field "$out" legacy) -gt 50 ] &&
		   [ $(field "$out" ht) -gt 50 ] && [ $(field "$out" vht) -gt 50 ]; then
			result capture-$m PASS
		else
			result capture-$m FAIL
		fi
		before=$(stat channel_switches)
		/airtool capture mon0 60000 > /tmp/out &
		tool=$!
		sleep 0.2
		for round in 1 2 3 4 5; do
			for c in 2412 5180_80MHz 2462 5825 5500_HT40+ 2437_HT40+; do
				set_channel mon0 $c 2>/dev/null; usleep 20000
			done
		done
		kill $tool; wait $tool; r=$?
		hops=$(($(stat channel_switches) - before))
		echo "$m, $hops changes: $(cat /tmp/out)"
		echo "dropped as uncertain: $(stat rx_unknown_channel), change: $(stat channel_switch_us) us"
		if [ $r = 0 ] && [ $hops = 30 ] && [ $(field "$(tail -1 /tmp/out)" right) -gt 100 ]; then
			result capture-while-hopping-$m PASS
		else
			result capture-while-hopping-$m FAIL
		fi
		# mac80211 asks for its default channel in between.
		before=$(stat channel_switches)
		for c in 2437 5180_80MHz 2412 2462; do set_channel mon0 $c; done
		hops=$(($(stat channel_switches) - before)); echo "$m, 4 requests: $hops changes"
		pass_if no-needless-change-$m [ $hops = 4 ]
		ip link set mon0 down
		unplug
	done
	plug normal
	monitor_up "flags fcsfail control otherbss" || { result capture-start FAIL; return; }
	out=$(/airtool capture mon0 1000); echo "damaged frames too: $out"
	[ $(field "$out" damaged) -gt 50 ] && [ $(field "$out" right) -gt 100 ] &&
		result capture-damaged PASS || result capture-damaged FAIL
	unplug
}

lines() { echo $(($(wc -l < $TRACE) + 1)); }

# Inject frames and check what reached the simulated adapter.
expect_sent() {	# name, first trace line, expected
	sleep 0.3
	/airtool sent $TRACE $2 > /tmp/sent; r=$?
	if [ $r = 0 ] && ! grep -q BAD $TRACE && [ $(wc -l < /tmp/sent) = 2 ] &&
	   head -1 /tmp/sent | grep -qx "$3"; then
		result inject-$1 PASS
	else
		result inject-$1 FAIL
		echo "expected: $3"; echo "got: $(head -5 /tmp/sent)"; grep BAD $TRACE | head -3
	fi
}

inject() {	# name, count, rate, retries, expected description
	l=$(lines)
	/airtool inject mon0 $2 $3 $4 > /tmp/out || cat /tmp/out
	expect_sent "$1" $l "$2 x $5"
}

group_inject() {
	setup is_super_speed=1
	load_gjallar
	plug normal
	monitor_up || { result inject-start FAIL; return; }
	# Some kernels ask for no ACK, and then there are no retries or reports,
	# unless the sender asks for retries.
	inject no-rate 20 none "" "ch1 rate=00 bw=0 sgi=0 retries=[06] report=[01]"
	inject 1mbit 20 2 2 "ch1 rate=00 bw=0 sgi=0 retries=2 report=1"
	inject 6mbit 20 12 30 "ch1 rate=04 bw=0 sgi=0 retries=30 report=1"
	inject 54mbit 20 108 0 "ch1 rate=0b bw=0 sgi=0 retries=0 report=[01]"
	inject ht13 20 ht13 1 "ch1 rate=19 bw=0 sgi=1 retries=1 report=1"
	inject vht-not-on-2ghz 20 vnt7 "" "ch1 rate=00 bw=0 sgi=0 retries=[06] report=[01]"
	set_channel mon0 5200
	inject vht7 20 vnt7 1 "ch40 rate=3d bw=0 sgi=1 retries=1 report=1"
	set_channel mon0 5180_80MHz
	inject 5ghz-no-rate 20 none "" "ch42 rate=04 bw=0 sgi=0 retries=[06] report=[01]"
	inject vht9 20 vht9 1 "ch42 rate=3f bw=2 sgi=1 retries=1 report=1"
	inject vht9-in-20-of-80 20 vnt8 1 "ch42 rate=3e bw=0 sgi=1 retries=1 report=1"
	set_channel mon0 2412
	inject many 3000 12 3 "ch1 rate=04 bw=0 sgi=0 retries=3 report=1"

	out=$(/airtool echo mon0 200); r=$?; echo "$out"
	[ $r = 0 ] && [ $(field "$out" acked) = 100 ] && [ $(field "$out" retries) = 500 ] &&
		result inject-ack-status PASS || result inject-ack-status FAIL
	echo "frames: $(stat tx_frames), refused: $(stat tx_refused), USB errors: $(stat tx_usb_errors)"
	[ $(stat tx_refused) = 0 ] && [ $(stat tx_usb_errors) = 0 ] && [ $(stat tx_reports_lost) = 0 ] &&
		result inject-counters PASS || result inject-counters FAIL
	unplug

	plug no-tx-report
	monitor_up
	out=$(/airtool echo mon0 100); echo "$out"
	[ $(field "$out" seen) = 100 ] && [ $(field "$out" acked) = 0 ] &&
		result inject-lost-reports PASS || result inject-lost-reports FAIL
	# It must stop waiting for them, and not go slowly forever.
	l=$(lines); start=$(cut -d. -f1 /proc/uptime)
	/airtool inject mon0 2000 12 3 > /dev/null; sleep 0.5
	took=$(($(cut -d. -f1 /proc/uptime) - start))
	/airtool sent $TRACE $l > /tmp/sent
	echo "2000 frames without reports in $took s"
	grep -q '^total=2000 misplaced=0 changed=0' /tmp/sent && [ $took -lt 8 ] &&
		dmesg | grep -q 'going on without' &&
		result inject-without-reports PASS || result inject-without-reports FAIL
	unplug

	# Everything sent before a channel change must go out before it.
	plug slow-air
	monitor_up
	set_channel mon0 2412
	ok=PASS
	for c in 2437 5500 2412 5180 2462; do
		l=$(lines)
		was=$(iw dev mon0 info | sed -n 's/.*channel \([0-9]*\) .*/\1/p')
		/airtool inject mon0 40 12 2 > /dev/null
		set_channel mon0 $c
		sleep 0.3
		/airtool sent $TRACE $l > /tmp/sent
		grep -q "^40 x ch$was " /tmp/sent && grep -q '^total=40 misplaced=0 changed=0' /tmp/sent ||
			{ ok=FAIL; echo "from channel $was to $c:"; cat /tmp/sent; }
	done
	result inject-before-channel-change $ok
	unplug
}

works() {	# capture and inject on mon0
	out=$(/airtool capture mon0 500)
	r=$?
	[ $r = 0 ] && [ $(field "$out" right) -gt 50 ] || { echo "capture: $out"; return 1; }
	out=$(/airtool echo mon0 20) || { echo "echo: $out"; return 1; }
}

busy() { /airtool capture mon0 $1 > /dev/null 2>&1 & /airtool inject mon0 100000 12 2 > /dev/null 2>&1 & }

recovered() {	# must work again within 20 s, after one restart
	t=$(date +%s)
	until dmesg | grep -q 'starting it again'; do
		[ $(($(date +%s) - t)) -lt 15 ] || return 1
		sleep 0.1
	done
	noticed=$(($(date +%s) - t))
	until works > /tmp/works; do
		[ $(($(date +%s) - t)) -lt 35 ] || { cat /tmp/works; return 1; }
	done
	echo "noticed after $noticed s, works after $(($(date +%s) - t)) s"
	[ $(stat restarts) = 1 ]
}

group_active() {
	setup is_super_speed=1
	load_gjallar
	plug normal
	monitor_up || { result active-start FAIL; return; }
	ok=PASS
	for n in 1 2 3 4; do
		set_channel mon0 5500; works || ok=FAIL
		ip link set mon0 down; ip link set mon0 up || ok=FAIL
	done
	result up-and-down $ok
	# Now it has no channel of its own, and hears what the radio hears.
	out=$(/airtool capture mon0 500)
	[ $(field "$out" right) -gt 50 ] && ! iw dev mon0 info | grep -q channel &&
		result up-without-channel PASS || { result up-without-channel FAIL; echo "$out"; }
	set_channel mon0 2412; dump_regs /tmp/loud
	iw dev mon0 set txpower fixed 300; dump_regs /tmp/quiet
	set -- $(sed -n 's/^1d04 \(..\).*/\1/p' /tmp/loud /tmp/quiet)
	echo "power index: $*"
	[ $((0x$1)) -gt $((0x$2 + 10)) ] && result user-limits-power PASS || result user-limits-power FAIL
	set_channel mon0 5180
	ip link set mon0 down
	[ "$(grep ^W $TRACE | tail -1 | cut -c1-6)" = "W 0090" ] && result off-when-down PASS || result off-when-down FAIL
	unplug
}

# The driver must notice a chip that stops working, and start it again.
group_recover() {
	setup is_super_speed=1
	load_gjallar
	plug normal
	monitor_up || { result recover-start FAIL; return; }
	set_channel mon0 5180_80MHz
	iw dev mon0 set txpower fixed 300; dump_regs /tmp/before
	kill -USR2 $ADAPTER
	recovered &&
		iw dev mon0 info | grep -q 'channel 36' &&
		dump_regs /tmp/after && compare_dumps /tmp/before /tmp/after /tmp/none > /tmp/d && [ ! -s /tmp/d ] &&
		result recover-from-lost-state PASS || { result recover-from-lost-state FAIL; head /tmp/d; dmesg | tail -5; }
	unplug

	plug tx-hang
	monitor_up
	works || echo "did not work before the hang"
	kill -USR2 $ADAPTER
	/airtool inject mon0 10 12 2 > /dev/null &
	recovered && result recover-from-stuck-usb PASS || { result recover-from-stuck-usb FAIL; dmesg | tail -5; }
	unplug

	# The chip sends, but keeps what it receives. That must not take a restart.
	plug rx-jam
	monitor_up
	ok=PASS
	for n in 1 2 3 4 5; do
		kill -USR2 $ADAPTER
		sleep 0.5
		works || ok=FAIL
	done
	echo "jams: $(stat rx_jams), restarts: $(stat restarts), damaged: $(stat rx_corrupt)"
	[ $ok = PASS ] && [ $(stat rx_jams) = 5 ] && [ $(stat restarts) = 0 ] &&
		[ $(stat rx_corrupt) = 5 ] &&
		result free-jammed-reception PASS || { result free-jammed-reception FAIL; dmesg | tail -5; }
	unplug

	# And here nothing less helps.
	plug rx-jam-hard
	monitor_up
	works || echo "did not work before the jam"
	kill -USR2 $ADAPTER
	recovered && dmesg | grep -q 'stopped giving frames' &&
		result recover-from-jam PASS || { result recover-from-jam FAIL; dmesg | tail -5; }
	unplug
}

# Unplug the adapter with frames going both ways.
group_unplug() {
	setup is_super_speed=1
	load_gjallar
	ok=PASS
	for n in 1 2 3 4 5; do
		plug normal; monitor_up || ok=FAIL
		busy 5000
		usleep $((n * 90000))
		unplug
		killall airtool 2>/dev/null
	done
	result unplug-in-use $ok
	plug normal
	monitor_up && works && result works-after-unplug PASS || result works-after-unplug FAIL
	unplug
}

# Unload the driver with frames going both ways.
group_unload() {
	setup is_super_speed=1
	load_gjallar
	ok=PASS
	for n in 1 2 3; do
		plug normal; monitor_up || ok=FAIL
		busy 5000
		usleep $((n * 90000))
		rmmod gjallar || ok=FAIL
		killall airtool 2>/dev/null
		load_gjallar
		unplug
	done
	result unload-in-use $ok
	plug normal
	monitor_up && works && result works-after-unload PASS || result works-after-unload FAIL
	unplug
}

# The adapter starts in USB 2 mode and is asked to come back in USB 3 mode.
group_usb() {
	setup
	load_gjallar
	plug usb2
	wait_log 'changing to USB 3' 100
	sleep 0.5
	if dmesg | grep -q 'changing to USB 3' && [ "$(grep ^W $TRACE | grep -v 'W 04e0' | tail -1 | cut -c1-6)" = "W 00c4" ] &&
	   ! ls /sys/class/ieee80211 2>/dev/null | grep -q phy; then
		result usb3-switch PASS
	else
		result usb3-switch FAIL; dmesg | grep gjallar | tail -3; grep ^W $TRACE | tail -8
	fi
	unplug
	plug usb2-quick
	wait_log 'changing to USB 3|probe .*failed' 100
	sleep 0.5
	if dmesg | grep -q 'changing to USB 3' && ! dmesg | grep -q 'probe .*failed' && grep -q GONE $TRACE; then
		result usb3-switch-without-answer PASS
	else
		result usb3-switch-without-answer FAIL; dmesg | grep gjallar | tail -3; tail -8 $TRACE
	fi
	unplug
	for m in usb2-port normal; do
		plug $m
		wait_gjallar && ! dmesg | grep -q 'changing to USB 3' && ! grep -q '^W 00c[4-7]' $TRACE &&
			result usb3-no-switch-$m PASS || result usb3-no-switch-$m FAIL
		unplug
	done
	rmmod gjallar
	insmod /m/gjallar.ko usb3=0
	plug usb2
	monitor_up && works && ! grep -q '^W 00c[4-7]' $TRACE &&
		result usb3-turned-off PASS || result usb3-turned-off FAIL
	unplug
}

# --- connected to an access point ---

# The access point is hostapd on a radio from mac80211_hwsim. The adapter is in
# a network namespace of its own, so that packets have to go through the air.
SSID=gjallar-test
SECRET=only-for-this-test
BSSID=02:00:00:00:00:00

ap_start() {	# settings for hostapd, one per line
	if [ ! -e /sys/module/mac80211_hwsim ]; then
		for m in mac80211 ccm ctr cmac gcm af_packet; do load $m; done
		insmod /m/mac80211_hwsim.ko radios=1
		ip link set wlan0 name ap0
		AP_PHY=$(ls /sys/class/ieee80211)
		unshare -n sleep 100000 &
		NS=$!
		sleep 0.3
		ip link set lo up
	fi
	cat > /tmp/hostapd.conf <<-END
		interface=ap0
		driver=nl80211
		ctrl_interface=/tmp/hostapd
		ssid=$SSID
		country_code=NO
		wmm_enabled=1
		ieee80211n=1
		$1
	END
	hostapd -t /tmp/hostapd.conf > /tmp/hostapd.log 2>&1 &
	HOSTAPD=$!
	i=0
	until grep -q AP-ENABLED /tmp/hostapd.log; do
		i=$((i + 1)); [ $i -gt 200 ] && { echo "hostapd did not start"; tail -5 /tmp/hostapd.log; return 1; }
		sleep 0.1
	done
	ip addr add 10.9.0.1/24 dev ap0 2>/dev/null
	return 0
}

ap_stop() { kill $HOSTAPD 2>/dev/null; wait $HOSTAPD 2>/dev/null; }

# With a real adapter, there is no access point here to keep apart from.
NS=
sta() { ${NS:+nsenter -t $NS -n} "$@"; }

plug_station() {	# makes the station interface wlan0 in the namespace
	plug ap || return 1
	i=0
	until PHY=$(ls /sys/class/ieee80211 | grep -vx $AP_PHY); do
		i=$((i + 1)); [ $i -gt 150 ] && { echo "no radio"; return 1; }
		sleep 0.1
	done
	sleep 0.5
	iw phy $PHY set netns $NS
	sleep 0.2
}

wpa() { sta wpa_cli -p /tmp/wpa -i wlan0 "$@"; }

supplicant() {	# settings for the network, one per line
	cat > /tmp/wpa.conf <<-END
		ctrl_interface=/tmp/wpa
		country=NO
		network={
		ssid="$SSID"
		$1
		}
	END
	sta wpa_supplicant -t -i wlan0 -D nl80211 -c /tmp/wpa.conf > /tmp/wpa.log 2>&1 &
}

supplicant_stop() {
	killall wpa_supplicant 2>/dev/null
	while pidof wpa_supplicant > /dev/null; do sleep 0.05; done
}

wait_connected() {	# tenths of a second
	i=0
	until wpa status 2>/dev/null | grep -q wpa_state=COMPLETED; do
		i=$((i + 1)); [ $i -gt $1 ] && { echo "not connected"; tail -12 /tmp/wpa.log; tail -5 /tmp/hostapd.log; return 1; }
		sleep 0.1
	done
	sta ip addr add 10.9.0.2/24 dev wlan0 2>/dev/null
	return 0
}

# Send a file each way and compare it.
transfer() {	# bytes
	head -c $1 /dev/urandom > /tmp/data
	rm -f /tmp/up /tmp/down
	# A listener whose input ends would close the connection.
	[ -e /tmp/open ] || { mkfifo /tmp/open; exec 3<>/tmp/open; }
	nc -l -p 5000 <&3 > /tmp/up &
	sleep 0.2
	t0=$(cut -d' ' -f1 /proc/uptime)
	timeout 60 nsenter -t $NS -n nc 10.9.0.1 5000 < /tmp/data
	t1=$(cut -d' ' -f1 /proc/uptime)
	sleep 0.3
	sta nc -l -p 5001 <&3 > /tmp/down &
	sleep 0.2
	t2=$(cut -d' ' -f1 /proc/uptime)
	timeout 60 nc 10.9.0.2 5001 < /tmp/data
	t3=$(cut -d' ' -f1 /proc/uptime)
	sleep 0.3
	killall nc 2>/dev/null
	echo "$1 bytes: $(echo "$t0 $t1 $t2 $t3" | awk '{printf "%.2f s out, %.2f s in", $2 - $1, $4 - $3}')"
	cmp /tmp/data /tmp/up && cmp /tmp/data /tmp/down
}

pass_if() {	# name, command
	n=$1; shift
	if "$@"; then result $n PASS; else result $n FAIL; fi
}

clean_trace() {
	grep BAD $TRACE | sort | uniq -c | head -5
	! grep -q BAD $TRACE
}

connected_registers() {
	dump_regs /tmp/regs
	echo "state $(reg /tmp/regs 0100), network $(reg /tmp/regs 0618) $(reg /tmp/regs 061c), id $(reg /tmp/regs 06a8)"
	[ $((0x$(reg /tmp/regs 0100) >> 16 & 3)) = 2 ] && [ "$(reg /tmp/regs 0618)" = 00000002 ] &&
		[ $((0x$(reg /tmp/regs 06a8) & 0x7ff)) = 1 ]
}

# A connection with traffic, and then disconnect.
# Frames to all may come before the station has the key. After that, the chip
# decrypts everything.
chip_decrypts() {
	awk '/^W 0670/ { early = 0; keys = 1 } /^E .* software/ { early = 1 }
		END { exit !keys || early }' $TRACE
}

try_connection() {	# name, who decrypts frames for this station
	pass_if $1-connect wait_connected 400 || return
	# This is what the simulated firmware says it has picked, and it says so at once.
	sta iw dev wlan0 link | grep -q 'tx bitrate: 72.2 MBit/s' &&
		result $1-rate PASS || result $1-rate FAIL
	pass_if $1-registers connected_registers
	pass_if $1-ping sta ping -q -c 10 -i 0.2 -s 1400 10.9.0.1
	pass_if $1-transfer transfer 2000000
	sta iw dev wlan0 link | grep -E 'freq|signal|bitrate'
	echo "transfers with 2 and 3 frames: $(grep -c '^A 2' $TRACE) and $(grep -c '^A 3' $TRACE), decrypted:"
	grep '^E' $TRACE | sort | uniq -c
	echo "gain $(stat gain), alarms $(stat false_alarms), thermometer $(stat thermometer), signal $(stat signal), calibrations $(stat calibrations)"
	echo "frames: $(stat tx_frames), refused: $(stat tx_refused), USB errors: $(stat tx_usb_errors), lost reports: $(stat tx_reports_lost)"
	pass_if $1-counters [ "$(stat tx_refused) $(stat tx_usb_errors) $(stat tx_reports_lost)" = "0 0 0" ]
	pass_if $1-trace clean_trace
	chip_decrypts && [ $(stat signal) -gt 0 ] && [ $(stat calibrations) = 1 ] &&
		result $1-in-hardware PASS || result $1-in-hardware FAIL
	wpa disconnect > /dev/null
	sleep 0.5
	dump_regs /tmp/regs
	pass_if $1-disconnect [ $((0x$(reg /tmp/regs 0100) >> 16 & 3)) = 0 ]
	supplicant_stop
}

AP_WPA2="hw_mode=g
channel=6
wpa=2
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
wpa_passphrase=$SECRET"
STA_WPA2="psk=\"$SECRET\"
scan_freq=2437"
AP_WPA3="hw_mode=a
channel=36
ht_capab=[HT40+][SHORT-GI-20][SHORT-GI-40]
ieee80211ac=1
vht_oper_chwidth=1
vht_oper_centr_freq_seg0_idx=42
vht_capab=[SHORT-GI-80]
wpa=2
wpa_key_mgmt=SAE
rsn_pairwise=CCMP
ieee80211w=2
sae_pwe=2
wpa_passphrase=$SECRET"
STA_WPA3="psk=\"$SECRET\"
key_mgmt=SAE
ieee80211w=2
scan_freq=5180"

group_wpatwo() {
	setup is_super_speed=1
	load_gjallar
	ap_start "$AP_WPA2" || { result ap FAIL; return; }
	plug_station || { result station FAIL; return; }
	supplicant "$STA_WPA2"
	try_connection wpa2
	unplug
	ap_stop
}

group_wpathree() {
	setup is_super_speed=1
	load_gjallar
	ap_start "$AP_WPA3" || { result ap FAIL; return; }
	plug_station || { result station FAIL; return; }
	supplicant "$STA_WPA3"
	try_connection wpa3
	unplug
	ap_stop
}

# Without encryption, and with a cipher that the driver leaves to the kernel.
group_ciphers() {
	setup is_super_speed=1
	load_gjallar
	for c in open GCMP; do
		if [ $c = open ]; then
			ap_start "hw_mode=g
channel=11"
			plug_station
			supplicant "key_mgmt=NONE
scan_freq=2462"
		else
			ap_start "$(echo "$AP_WPA2" | sed s/CCMP/$c/)"
			plug_station
			supplicant "$STA_WPA2
pairwise=$c
group=$c"
		fi
		pass_if $c-connect wait_connected 300
		wpa status | grep cipher | tr '\n' ' '; echo
		pass_if $c-ping sta ping -q -c 10 -i 0.1 -s 1400 10.9.0.1
		pass_if $c-transfer transfer 300000
		pass_if $c-trace clean_trace
		grep '^E' $TRACE | sort | uniq -c
		supplicant_stop
		unplug
		ap_stop
	done
}

# Registers and messages must be the same as with the in-kernel driver.
connect_and_dump() {	# output directory, settings for the network
	mkdir -p $1
	plug_station || return 1
	sta ip link set wlan0 up
	sta iw dev wlan0 set power_save off 2>/dev/null
	supplicant "$2"
	wait_connected 300 || return 1
	sta ping -q -c 10 -i 0.3 10.9.0.1 | grep loss
	transfer 1000000 || return 1
	sleep 4
	if grep -q CTRL-EVENT-DISCONNECTED /tmp/wpa.log; then
		echo "the connection was lost on the way:"
		grep -n '' /tmp/wpa.log | grep -B12 -A8 -m1 CTRL-EVENT-DISCONNECTED
		grep -E 'STA|wlan0' /tmp/hostapd.log | tail -15
		dmesg | grep -E 'wlan0|gjallar|rtw88' | tail -12
	fi
	dump_regs $1/regs
	cp $TRACE $1/trace
	supplicant_stop
	unplug
	return 0
}

messages() { grep '^M' $1 | cut -d' ' -f3- | grep -E "$2" | uniq; }

versus() {	# name, access point, network
	ap_start "$2" || { result $1-ap FAIL; return; }
	RTW=
	load_gjallar
	connect_and_dump /tmp/gj "$3" || { result $1-gjallar FAIL; return; }
	rmmod gjallar
	RTW=1
	load rtw88_8822bu
	connect_and_dump /tmp/rtw "$3" || { result $1-rtw88 FAIL; dmesg | tail -20; sta ip link; return; }
	rmmod rtw88_8822bu
	ap_stop
	grep BAD /tmp/gj/trace && result $1-trace FAIL
	compare_dumps /tmp/gj/regs /tmp/rtw/regs /tmp/allowed_connected 1 > /tmp/d
	if [ -s /tmp/d ]; then
		result $1-same-registers-as-rtw88 FAIL; head -30 /tmp/d
	else
		result $1-same-registers-as-rtw88 PASS
	fi
	# The rates and the station, but not the signal, which is an average.
	for d in gj rtw; do messages /tmp/$d/trace '^......(40|01|2c) ' > /tmp/$d/messages; done
	if cmp -s /tmp/gj/messages /tmp/rtw/messages; then
		result $1-same-messages-as-rtw88 PASS
	else
		result $1-same-messages-as-rtw88 FAIL
		diff /tmp/gj/messages /tmp/rtw/messages
	fi
	for d in gj rtw; do
		echo "$d signal messages:" $(messages /tmp/$d/trace '^......42 ' | tail -3)
		echo "$d batches of 2 and 3: $(grep -c '^A 2' /tmp/$d/trace) $(grep -c '^A 3' /tmp/$d/trace), frames $(grep -c '^T' /tmp/$d/trace), register transfers $(grep -c '^[RW]' /tmp/$d/trace)"
	done
}

group_versustwo() { setup is_super_speed=1; versus wpa2 "$AP_WPA2" "$STA_WPA2"; }
group_versusthree() { setup is_super_speed=1; versus wpa3 "$AP_WPA3" "$STA_WPA3"; }

# How much work the drivers need for the same transfer. The simulated radio has
# no speed limit, so this shows the cost in the computer and not the speed in
# the air. Run it alone, it is not one of the default groups.
group_speed() {
	setup is_super_speed=1
	ap_start "$AP_WPA3" || return
	load_gjallar
	load rtw88_8822bu
	rmmod gjallar; rmmod rtw88_8822bu
	for round in 1 2; do
		for d in gjallar rtw88_8822bu; do
			RTW=; [ $d = gjallar ] || RTW=1
			insmod /m/$d.ko
			plug_station && sta ip link set wlan0 up
			sta iw dev wlan0 set power_save off 2>/dev/null
			supplicant "$STA_WPA3"
			wait_connected 300
			transfer 3000000 > /tmp/out
			echo "$d: $(cat /tmp/out)"
			supplicant_stop
			unplug
			rmmod $d
		done
	done
}

reachable() { sta ping -q -c 3 -W 2 -i 0.2 10.9.0.1 > /dev/null; }

# Use a network like a person would: get an address, send, search, and look at the
# traffic at the same time. Prints no names, addresses or keys.
use_network() {	# settings for wpa_supplicant, milliseconds of full load
	cat > /tmp/dhcp <<-'END'
		#!/bin/sh
		[ "$1" = bound ] || exit 0
		ip addr flush dev $interface
		ip addr add $ip/$mask dev $interface
		echo ${router%% *} > /tmp/router
	END
	chmod +x /tmp/dhcp
	for round in 1 2 3; do
		rm -f /tmp/router
		a=$(cut -d' ' -f1 /proc/uptime | tr -d .)
		sta wpa_supplicant -t -i wlan0 -D nl80211 -c $1 > /tmp/wpa.log 2>&1 &
		i=0
		until grep -q CTRL-EVENT-CONNECTED /tmp/wpa.log; do
			i=$((i + 1)); [ $i -gt 300 ] && break
			sleep 0.1
		done
		b=$(cut -d' ' -f1 /proc/uptime | tr -d .)
		if ! grep -q CTRL-EVENT-CONNECTED /tmp/wpa.log; then
			grep -oE 'WRONG_KEY|CTRL-EVENT-[A-Z-]*|reason=[0-9]*|status_code=[0-9]*' /tmp/wpa.log | tail -12
			result connected-$round FAIL; supplicant_stop; return
		fi
		result connected-$round PASS; echo "after $((b - a))0 ms"
		sta udhcpc -i wlan0 -n -q -t 10 -s /tmp/dhcp > /tmp/udhcpc.log 2>&1
		pass_if address-$round [ -s /tmp/router ]
		[ -s /tmp/router ] || { supplicant_stop; return; }
		[ $round = 3 ] || supplicant_stop
	done
	sta iw dev wlan0 link | grep -E 'freq|signal|bitrate'
	few_lost() {	# name, number of packets, their size
		sta ping -q -c $2 -i 0.1 -s $3 -W 2 $(cat /tmp/router) > /tmp/ping
		echo "$1: $(grep -E 'loss|round-trip' /tmp/ping | tr '\n' ' ')"
		lost=$(sed -n 's/.* \([0-9]*\)% packet loss.*/\1/p' /tmp/ping)
		pass_if $1 [ ${lost:-100} -lt 10 ]
	}
	few_lost small-packets 100 56
	few_lost large-packets 100 1400
	# As much as possible, first out and then both ways.
	sta /airtool load $(cat /tmp/router) ${2:-3000} send
	few_lost after-sending 50 1400
	sta /airtool load $(cat /tmp/router) ${2:-3000} echo
	few_lost after-both-ways 50 1400
	sta iw dev wlan0 station dump | grep -E 'tx (packets|retries|failed)|rx packets'
	sta iw dev wlan0 link | grep -E 'signal|bitrate'
	if [ -d /sys/kernel/debug/ieee80211/$PHY/gjallar ]; then
		echo "stopped endpoints: $(stat usb_resets), restarts: $(stat restarts), USB errors: $(stat tx_usb_errors) and $(stat rx_usb_errors), jams: $(stat rx_jams)"
		pass_if no-restart-under-load [ $(stat restarts) = 0 ]
	fi
	sta iw dev wlan0 scan > /tmp/scan && echo "search: $(grep -c '^BSS ' /tmp/scan) access points"
	few_lost after-search 50 1400
	sta iw dev wlan0 interface add mon0 type monitor && sta ip link set mon0 up || result monitor-beside FAIL
	sta /airtool count mon0 6000 > /tmp/out &
	few_lost monitor-beside 50 1400
	sleep 1.5; cat /tmp/out
	[ $(field "$(cat /tmp/out)" beacons) -gt 10 ] && result monitor-hears PASS || result monitor-hears FAIL
	sta ip link set mon0 down; sta iw dev mon0 del
	pass_if never-disconnected [ $(grep -c CTRL-EVENT-DISCONNECTED /tmp/wpa.log) = 0 ]
	# Why, without the names and addresses of a real network
	grep -oE 'CTRL-EVENT-(BEACON-LOSS|DISCONNECTED)|reason=[0-9]*( locally_generated=1)?|authentication with .* timed out' /tmp/wpa.log |
		sed -E 's/([0-9a-f]{2}:){5}[0-9a-f]{2}/it/' | head -20
	supplicant_stop
}

group_ordinary() {
	setup is_super_speed=1
	load_gjallar
	ap_start "$AP_WPA2" || { result ap FAIL; return; }
	printf '%s\n' 'start 10.9.0.20' 'end 10.9.0.30' 'interface ap0' 'option subnet 255.255.255.0' \
		'option router 10.9.0.1' 'lease_file /tmp/leases' 'pidfile /tmp/udhcpd.pid' > /tmp/udhcpd.conf
	: > /tmp/leases
	udhcpd -f /tmp/udhcpd.conf > /tmp/udhcpd.log 2>&1 & server=$!
	plug_station || { result station FAIL; return; }
	printf '%s\n' 'country=NO' 'network={' "ssid=\"$SSID\"" "$STA_WPA2" '}' > /tmp/net.conf
	use_network /tmp/net.conf
	pass_if trace clean_trace
	kill $server
	unplug
	ap_stop
}

# A wrong password, and new keys during the connection.
group_keys() {
	setup is_super_speed=1
	load_gjallar
	# Own keys and group keys apart. If hostapd changes both at the same moment,
	# it never finishes the group key.
	for kind in own group; do
		case $kind in
		own) every=wpa_ptk_rekey=4 log='pairwise key handshake completed' ;;
		group) every=wpa_group_rekey=3 log='group key handshake completed' ;;
		esac
		ap_start "$AP_WPA2
$every" || { result ap FAIL; return; }
		if [ $kind = own ]; then
			plug_station || { result station FAIL; return; }
			supplicant "psk=\"not-the-password\"
scan_freq=2437"
			i=0
			until grep -q WRONG_KEY /tmp/wpa.log; do i=$((i + 1)); [ $i -gt 300 ] && break; sleep 0.1; done
			grep -q WRONG_KEY /tmp/wpa.log && ! wpa status | grep -q COMPLETED &&
				result wrong-password PASS || result wrong-password FAIL
			supplicant_stop
		fi

		supplicant "$STA_WPA2"
		pass_if right-password-$kind wait_connected 300
		# New keys arrive several times during this.
		sta ping -q -c 100 -i 0.1 -s 1000 10.9.0.1 > /tmp/ping
		keys=$(grep -c "$log" /tmp/hostapd.log)
		lost=$(sed -n 's/.* \([0-9]*\)% packet loss.*/\1/p' /tmp/ping)
		echo "$kind keys: $keys, lost ${lost:-all} of 100 packets"
		pass_if new-$kind-keys [ $keys -ge 3 ]
		# A few are lost, because one side gets the new key before the other.
		pass_if traffic-with-new-$kind-keys [ ${lost:-100} -lt 8 ]
		pass_if new-$kind-keys-trace clean_trace
		if grep -q CTRL-EVENT-DISCONNECTED /tmp/wpa.log || ! { reachable || reachable; }; then
			result still-connected-$kind FAIL; tail -25 /tmp/wpa.log; echo; tail -25 /tmp/hostapd.log
		else
			result still-connected-$kind PASS
		fi
		supplicant_stop
		ap_stop
	done
	unplug
}

# Scanning, and an access point that disappears.
group_roam() {
	connect roam || return
	# Scanning leaves the channel, but not the connection.
	sta iw dev wlan0 scan > /tmp/scan; r=$?
	[ $r = 0 ] && grep -q "SSID: $SSID" /tmp/scan && reachable && wpa status | grep -q COMPLETED &&
		result scan-while-connected PASS || result scan-while-connected FAIL

	# The access point disappears and comes back.
	kill -9 $HOSTAPD; ip link set ap0 down
	i=0
	while wpa status | grep -q COMPLETED; do i=$((i + 1)); [ $i -gt 250 ] && break; sleep 0.1; done
	echo "noticed after $((i / 10)) s"
	[ $i -le 250 ] && result lost-access-point PASS || result lost-access-point FAIL
	ap_start "$AP_WPA2"
	wait_connected 400 && reachable && result found-access-point PASS || result found-access-point FAIL
	pass_if roam-trace clean_trace
	supplicant_stop
	unplug
	ap_stop
}

traffic() { sta ping -q -i 0.01 -s 1400 10.9.0.1 > /dev/null 2>&1 & }

connect() {	# name; WPA2 on channel 6
	setup is_super_speed=1
	load_gjallar
	ap_start "$AP_WPA2" || { result $1-ap FAIL; return 1; }
	plug_station && supplicant "$STA_WPA2" && wait_connected 300 && reachable &&
		result $1-connect PASS || { result $1-connect FAIL; return 1; }
}

# The adapter gets 20 steps warmer during a connection.
group_warm() {
	connect warm || return
	sleep 3
	dump_regs /tmp/cool
	was=$(stat calibrations)
	kill -ALRM $ADAPTER; sleep 0.1; kill -ALRM $ADAPTER
	sleep 13
	dump_regs /tmp/warm
	compare_dumps /tmp/cool /tmp/warm /tmp/none | tr '\n' ';'; echo
	echo "thermometer $(stat thermometer), calibrations $was then $(stat calibrations)"
	[ "$(reg /tmp/cool 0c1c) $(reg /tmp/cool 0c94)" != "$(reg /tmp/warm 0c1c) $(reg /tmp/warm 0c94)" ] &&
		[ $(stat calibrations) = $((was + 1)) ] && reachable && clean_trace &&
		result warmer PASS || result warmer FAIL
	supplicant_stop
	unplug
	ap_stop
}

# The adapter loses its state during a connection.
group_crash() {
	connect crash || return
	traffic
	kill -USR2 $ADAPTER
	i=0
	until dmesg | grep -q 'starting it again'; do i=$((i + 1)); [ $i -gt 100 ] && break; sleep 0.1; done
	sleep 3
	i=0
	until reachable; do i=$((i + 1)); [ $i -gt 20 ] && break; sleep 0.5; done
	reachable && [ $(stat restarts) = 1 ] && ! grep -q CTRL-EVENT-DISCONNECTED /tmp/wpa.log &&
		result crash-while-connected PASS ||
		{ result crash-while-connected FAIL; cat /tmp/wpa.log; dmesg | tail -18; echo "restarts: $(stat restarts)"; sed '1,/CRASH/d' $TRACE | sed '1,/FWOK/d' | grep -v '^[RSB]' | cut -c1-24,108-200 | uniq -c -w 7 | tail -n +400 | head -150; }
	killall ping
	supplicant_stop
	unplug
	ap_stop
}

# Unplug and unload during a connection.
group_leave() {
	setup is_super_speed=1
	load_gjallar
	ap_start "$AP_WPA2" || { result ap FAIL; return; }
	ok=PASS
	for n in 1 2 3; do
		plug_station && supplicant "$STA_WPA2" && wait_connected 300 || ok=FAIL
		traffic
		usleep $((n * 150000))
		if [ $n = 2 ]; then rmmod gjallar || ok=FAIL; load_gjallar; fi
		unplug
		killall ping 2>/dev/null
		supplicant_stop
	done
	result unplug-and-unload-while-connected $ok
	plug_station && supplicant "$STA_WPA2" && wait_connected 300 && reachable &&
		result works-after-unplug PASS || result works-after-unplug FAIL
	supplicant_stop
	unplug
	ap_stop
}

# A monitor interface next to a connection, on the same channel.
group_both() {
	connect both || return
	sta iw dev wlan0 interface add mon0 type monitor && sta ip link set mon0 up || result both-monitor FAIL
	traffic
	sta /airtool count mon0 3000 > /tmp/out; cat /tmp/out
	killall ping
	[ $(field "$(cat /tmp/out)" beacons) -gt 10 ] && [ $(field "$(cat /tmp/out)" data) -gt 50 ] &&
		result both-capture PASS || result both-capture FAIL
	l=$(lines)
	sta /airtool inject mon0 200 12 3 > /tmp/out || cat /tmp/out
	# None may be lost, but a slow machine needs time to send them all.
	i=0; first=
	while :; do
		n=$(tail -n +$l $TRACE | grep '^T 2 ' | grep -c '020000000099')
		first=${first:-$n}
		[ $n -ge 200 ] || [ $i -ge 50 ] && break
		i=$((i + 1)); sleep 0.1
	done
	echo "injected: $first at once, $n after $i more rounds, refused: $(stat tx_refused), USB errors: $(stat tx_usb_errors)"
	[ $n = 200 ] && result both-inject PASS || result both-inject FAIL
	pass_if both-still-connected reachable
	sta ip link set mon0 down
	pass_if both-monitor-gone reachable
	supplicant_stop
	unplug
	ap_stop
}

# --- one radio for a monitor interface and a connection ---

# The channel in the radio itself, and the one that the kernel tells.
radio_on() {
	dump_regs /tmp/tuned
	t=$((0x$(reg /tmp/tuned 2860) & 0xff))
	[ $t = $1 ] || { echo "the radio is on channel $t and not $1"; return 1; }
}
on_channel() {	# channel
	radio_on $1 && $IN iw dev mon0 info | grep -q "channel $1 " ||
		{ $IN iw dev mon0 info; return 1; }
}
refused() { ! "$@" 2>/tmp/err && grep -q busy /tmp/err; }
receive_filter() { dump_regs /tmp/filter; echo "$(reg /tmp/filter 0608) $(reg /tmp/filter 06a0)"; }

# A station interface that is open, but not connected.
group_neighbour() {
	setup is_super_speed=1
	load_gjallar
	IN=
	plug normal
	monitor_up "flags control otherbss" || { result neighbour-start FAIL; return; }
	set_channel mon0 5180
	ip link set wlan0 up
	pass_if keeps-channel-when-other-opens on_channel 36
	ok=PASS
	for c in "2412 1" "5500 100" "2462 11" "5825 165" "2437 6"; do
		set_channel mon0 ${c% *} && on_channel ${c#* } || ok=FAIL
	done
	result hops-beside-other $ok
	pass_if works-beside-other works
	iw dev wlan0 scan > /dev/null
	pass_if back-after-scan on_channel 6
	iw dev wlan0 scan > /dev/null &
	usleep 700000
	set_channel mon0 5500; r=$?
	wait $!
	echo "answer during a scan: $r"
	[ $r = 0 ] && pass_if change-during-scan on_channel 100 || pass_if change-during-scan on_channel 6

	set_channel mon0 2412
	iw dev mon0 set txpower fixed 300; dump_regs /tmp/quiet
	iw phy $PHY interface add mon1 type monitor; ip link set mon1 up
	[ $(field "$(/airtool capture mon1 500)" right) -gt 50 ] && result second-monitor-hears PASS || result second-monitor-hears FAIL
	ok=PASS
	for n in 1 2; do refused set_channel mon1 5180 && on_channel 1 || ok=FAIL; done
	set_channel mon1 2412 && on_channel 1 || ok=FAIL
	result second-monitor-shares $ok
	ip link set mon1 down; dump_regs /tmp/still
	pass_if keeps-power-limit [ "$(reg /tmp/quiet 1d04)" = "$(reg /tmp/still 1d04)" ]

	# The channel of an interface that is gone must not remain in use.
	set_channel mon0 5180
	iw dev mon0 del
	iw phy $PHY interface add mon0 type monitor; ip link set mon0 up
	pass_if channel-is-given-back eval 'set_channel mon0 2437 && on_channel 6'
	iw dev wlan0 scan > /dev/null
	pass_if still-after-scan on_channel 6
	unplug
}

# A station interface that is connected on channel 6.
group_shared() {
	connect shared || return
	IN="nsenter -t $NS -n"
	alone=$(receive_filter)
	sta iw dev wlan0 interface add mon0 type monitor flags control otherbss
	sta ip link set mon0 up
	open=$(receive_filter)
	ok=PASS
	for c in 5180 5180 2412 5500; do refused sta iw dev mon0 set freq $c || ok=FAIL; done
	result connection-keeps-channel $ok
	pass_if connection-undisturbed eval 'radio_on 6 && reachable'
	pass_if same-channel-is-fine eval 'sta iw dev mon0 set freq 2437 && on_channel 6 && reachable'
	sta /airtool count mon0 1500 > /tmp/out; cat /tmp/out
	pass_if captures-connection [ $(field "$(cat /tmp/out)" beacons) -gt 5 ]
	sta ip link set mon0 down
	closed=$(receive_filter)
	echo "receive filter: $alone, with a monitor: $open, after: $closed"
	[ "$alone" = "$closed" ] && [ "$alone" != "$open" ] && result filter-returns PASS || result filter-returns FAIL
	supplicant_stop

	# The other way: the monitor was first.
	sta ip link set mon0 up
	sta iw dev mon0 set freq 5180
	sta ip link set wlan0 up
	supplicant "$STA_WPA2"
	sleep 8
	echo "supplicant: $(wpa status | grep wpa_state) $(grep -c 'busy' /tmp/wpa.log) times busy"
	# A search on the other interface visits its channel now and then.
	on_channel 36 || { sleep 0.5; on_channel 36; } &&
		[ "$(wpa status | grep -c COMPLETED)" = 0 ] &&
		result monitor-keeps-channel PASS || result monitor-keeps-channel FAIL
	sta ip link set mon0 down
	pass_if connects-afterwards eval 'wait_connected 400 && radio_on 6 && reachable'
	supplicant_stop
	unplug
	ap_stop
}

# The access point changes channel, and the station must come along.
group_follow() {
	connect follow || return
	IN="nsenter -t $NS -n"
	move() { hostapd_cli -p /tmp/hostapd chan_switch 5 $1 ht > /dev/null; sleep 2; }
	came_along() { radio_on $1 && reachable && [ "$(wpa status | grep -c COMPLETED)" = 1 ]; }
	n=$(grep -c CTRL-EVENT-CONNECTED /tmp/wpa.log)
	move 2462
	pass_if follows-access-point came_along 11
	sta iw dev wlan0 interface add mon0 type monitor
	sta ip link set mon0 up
	move 2412
	pass_if follows-with-monitor came_along 1
	echo "connected $n and $(grep -c CTRL-EVENT-CONNECTED /tmp/wpa.log) times"
	sta iw dev mon0 set freq 2412
	move 2437
	# mac80211 can not take along a monitor that has chosen a channel.
	echo "with a chosen channel: $(wpa status | grep wpa_state), $(sta iw dev mon0 info | grep channel)"
	sta ip link set mon0 down
	pass_if comes-back-in-the-end eval 'wait_connected 400 && sleep 1 && radio_on 6 && reachable'
	supplicant_stop
	unplug
	ap_stop
}

# --- USB endpoints that stop ---

FAULT=/sys/kernel/debug/usb_fault

# In USB 3 mode this can happen when the adapter is busy, see
# docs/forundersokelse.md. Nothing gets through until the driver resets the
# endpoint, while the other endpoints may go on working.
group_stopped() {
	connect stopped || return
	insmod /m/usb_fault.ko || { result fault-module FAIL; return; }
	pass_if chip-lets-transfers-wait grep -q '^W fe5b [13579bdf]' $TRACE
	# The highest priority comes first, see find_endpoints() in gj_usb.c.
	in=$(cat /sys/bus/usb/devices/*/ep_*/bEndpointAddress | grep '^8[1-9]' | head -1)
	set -- $(cat /sys/bus/usb/devices/*:1.0/ep_*/bEndpointAddress | grep '^0' | sort)
	echo "endpoints: $in, $*"
	high=$1
	for ep in $in $2 $3; do
		echo "0x$ep 1" > $FAULT
		traffic
		echo "answers with priority: $(sta /airtool ping 10.9.0.1 0xb8 30)"
		killall ping
		echo "endpoint $ep: $(cat $FAULT)"
		[ $(field "$(cat $FAULT)" left) = 0 ] && [ $(field "$(cat $FAULT)" too_early) = 0 ] &&
			sta /airtool ping 10.9.0.1 0xb8 5 && reachable &&
			result recovers-$ep PASS || result recovers-$ep FAIL
	done
	pass_if stopped-transfer transfer 500000
	# Login goes through this one. It must work again before the login ends.
	echo "0x$high 1" > $FAULT
	wpa reassociate > /dev/null
	sleep 3
	echo "endpoint $high: $(cat $FAULT)"
	pass_if recovers-$high-at-login eval 'wait_connected 100 && [ $(field "$(cat $FAULT)" left) = 0 ] && reachable'
	pass_if without-restart [ "$(stat restarts)" = 0 ]
	echo "0x$3 70" > $FAULT
	traffic
	i=0
	until [ "$(stat restarts)" != 0 ] || [ $i -gt 100 ]; do sleep 0.1; i=$((i + 1)); done
	sleep 3
	killall ping
	echo "$(cat $FAULT), restarts: $(stat restarts)"
	pass_if restarts-when-resets-do-not-help [ "$(stat restarts)" = 1 ]
	# Each of the resets that are left costs a frame.
	sta /airtool ping 10.9.0.1 0 40 > /dev/null
	pass_if works-after-that eval 'wait_connected 200 && reachable'
	supplicant_stop
	unplug
	# While the firmware is loaded
	echo "0x$high 1" > $FAULT
	pass_if firmware-is-sent-again eval 'plug_station && [ $(field "$(cat $FAULT)" left) = 0 ]'
	unplug
	ap_stop
}

# --- a real adapter ---

real_start() {	# driver, options for its USB module that keep the adapter in USB 2
	load xhci-pci
	while read -r m; do
		case $m in
		rtw88_usb.ko) insmod /m/$m switch_usb_mode=N ;;
		*) insmod /m/$m 2>/dev/null ;;
		esac
	done < /m/${2:-mac80211}.list
	[ $1 = gjallar ] && insmod /m/gjallar.ko usb3=0 'dyndbg="format damaged +p"'
	wait_log "usb [0-9]+-[0-9]+: New USB device found" 100 || { result real-adapter-is-there FAIL; dmesg | tail -20; return 1; }
	wait_log "$1 .*(cut [A-Z]|failed|unsupported|no answer)|$1 .*Firmware version" 200
	wait_phy; r=$?
	dmesg | grep -iE "usb [0-9]|$1"
	[ $r = 0 ] || { result real-start FAIL; return 1; }
	[ -z "$(cat /country)" ] || { iw reg set $(cat /country); sleep 0.5; }
	iw reg get | grep country
	iw phy $PHY interface add mon0 type monitor $3 && ip link set mon0 up || { result real-start FAIL; dmesg | tail -20; return 1; }
	echo "speed: $(cat /sys/bus/usb/devices/[0-9]*-[0-9]*/speed | head -1) Mbit/s"
	result real-start PASS
}

# Ask the adapter to change to USB 3. It comes back as a new device, which must be
# lent to the machine again. The other groups then use it as it is.
group_realswitch() {
	load xhci-pci
	while read -r m; do insmod /m/$m 2>/dev/null; done < /m/mac80211.list
	insmod /m/gjallar.ko
	wait_log "usb [0-9]+-[0-9]+: New USB device found" 100 || { result real-adapter-is-there FAIL; return; }
	speed=$(cat /sys/bus/usb/devices/[0-9]*-[0-9]*/speed 2>/dev/null | head -1); echo "speed: $speed Mbit/s"
	wait_log "changing to USB 3|gjallar .*(cut [A-Z]|failed)" 200
	sleep 3
	dmesg | grep -iE 'usb [0-9]|gjallar'
	if [ $speed -ge 5000 ]; then
		result already-usb3 PASS
	else
		pass_if asked-for-usb3 [ $(dmesg | grep -c 'changing to USB 3') = 1 ]
	fi
}

real_stop() {	# driver, its USB module
	if [ $1 = gjallar ]; then
		for f in /sys/kernel/debug/ieee80211/$PHY/gjallar/*; do printf '%s=%s ' ${f##*/} $(cat $f); done; echo
	fi
	ip link set mon0 down
	rmmod ${2:-gjallar}
	dmesg | grep -iE "$1" | tail -5
}

real_listen() {
	real_start "$1" "$2" || return
	for c in 2412 2437 2462 5180 5220 5500 5745; do
		set_channel mon0 $c || continue
		echo "$c: $(/airtool listen mon0 3000 "$(cat /ssid)")"
	done
	real_stop "$1" "$2"
}
group_realgj() { real_listen gjallar; }
group_realrtw() { real_listen rtw88 rtw88_8822bu; }

# Change channel as fast as possible, and check what the frames say.
real_hop() {
	real_start "$1" "$2" || return
	/airtool labels mon0 40000 > /tmp/out & tool=$!
	n=0; slow=0
	while kill -0 $tool 2>/dev/null; do
		for c in 2412 5180 2462 5180_80MHz 2437 5500 2462_HT40- 5180_HT40+; do
			a=$(cut -d' ' -f1 /proc/uptime | tr -d .)
			set_channel mon0 $c 2>/dev/null || echo "$c refused"
			b=$(cut -d' ' -f1 /proc/uptime | tr -d .)
			[ $((b - a)) -gt $slow ] && slow=$((b - a))
			n=$((n + 1)); usleep 150000
		done
	done
	echo "$n changes, the slowest command took ${slow}0 ms"
	tail -12 /tmp/out
	real_stop "$1" "$2"
}
group_realhopgj() { real_hop gjallar; }
group_realhoprtw() { real_hop rtw88 rtw88_8822bu; }

# Every channel that the country allows, with every width. A channel where nobody
# sends is silent, but the radio must go there without an error.
real_all() {
	real_start "$1" "$2" || return
	iw phy $PHY channels | awk '/^\t\* / { f = $2; off = /disabled/; if (!off) print f }
		/Channel widths:/ && !off { for (i = 3; i <= NF; i++) {
			if ($i ~ /^HT40[-+]$/) print f "_" $i
			if ($i == "VHT80") print f "_80MHz"
		} }' |
		grep -v '\.' > /tmp/list
	n=0; bad=0; heard=0
	while read -r c; do
		if ! set_channel mon0 $c 2>/tmp/err && grep -q 'invalid channel definition' /tmp/err; then
			continue	# iw lists 80 MHz on channel 165, which does not exist
		fi
		n=$((n + 1))
		[ ! -s /tmp/err ] || { bad=$((bad + 1)); echo "$c refused: $(cat /tmp/err)"; continue; }
		now=$(iw dev mon0 info | sed -n 's/.*channel \([0-9]* ([0-9]* MHz), width: [0-9]* MHz\).*/\1/p')
		out=$(/airtool listen mon0 350 "" | sed 's/ damaged.*beacons=/ beacons=/; s/ same.*strongest=/ strongest=/')
		[ "$(field "$out" frames)" = 0 ] || heard=$((heard + 1))
		echo "$c: channel $now, $out"
	done < /tmp/list
	echo "$n settings, $bad refused, somebody heard on $heard"
	pass_if every-channel [ $n -gt 60 -a $bad = 0 ] && grep -q 80MHz /tmp/list || result every-width FAIL
	real_stop "$1" "$2"
}
group_realallgj() { real_all gjallar; }
group_realallrtw() { real_all rtw88 rtw88_8822bu; }

# Does the radio hear anything after each change? Choose channels where somebody
# always sends. See restart_receiver().
real_deaf() {
	real_start "$1" "$2" || return
	for round in 1 2 3 4 5 6 7 8; do
		for c in 2462 2412 2437 2462 5180 2412 2462 5180 2437; do
			set_channel mon0 $c && echo "$c $(/airtool listen mon0 500 "")"
		done
	done | tee /tmp/out | sed 's/ damaged.*//'
	awk '{ b = $1 > 4000; n[b]++; d[b] += $2 == "frames=0" }
		END { printf "heard nothing: %d of %d visits on 2.4 GHz, %d of %d on 5 GHz\n", d[0], n[0], d[1], n[1] }' /tmp/out
	real_stop "$1" "$2"
}
group_realdeafgj() { real_deaf gjallar; }
group_realdeafrtw() { real_deaf rtw88 rtw88_8822bu; }

# Listen for a long time, in parts of 10 s. Every part should be like the first.
real_long() {
	real_start "$1" "$2" || return
	for c in 2462 5180; do
		set_channel mon0 $c || continue
		i=0
		while [ $i -lt $(($(cat /minutes) * 6)) ]; do
			i=$((i + 1))
			echo "$c, part $i: $(/airtool listen mon0 10000 "$(cat /ssid)")"
		done
	done
	real_stop "$1" "$2"
}
group_reallonggj() { real_long gjallar; }
group_reallongrtw() { real_long rtw88 rtw88_8822bu; }

real_hears() {	# name: must hear somebody on channel 11 within some tries
	try=0
	while [ $try -lt 3 ]; do
		try=$((try + 1))
		out=$(set_channel mon0 2462 && /airtool listen mon0 1000 "$(cat /ssid)")
		heard=$(field "$out" beacons)
		[ ${heard:-0} -gt 0 ] && break
	done
	echo "$1: try $try, $out"
	pass_if $1 [ ${heard:-0} -gt 0 ]
}

# Everything that stops and starts the adapter.
real_cycle() {
	real_start gjallar || return
	real_hears hears-at-first
	round=0
	while [ $round -lt 8 ]; do
		round=$((round + 1))
		ip link set mon0 down && ip link set mon0 up || { result up-again FAIL; break; }
		real_hears up-again-$round
	done
	/airtool listen mon0 4000 > /tmp/out & tool=$!
	sleep 0.5; echo 1 > /sys/kernel/debug/ieee80211/$PHY/reset; wait $tool
	sleep 1; real_hears after-restart
	usb=$(basename $(readlink -f /sys/class/ieee80211/$PHY/device))
	for round in 1 2; do
		/airtool listen mon0 3000 > /tmp/out & tool=$!
		sleep 0.5; echo $usb > /sys/bus/usb/drivers/gjallar/unbind; wait $tool
		echo $usb > /sys/bus/usb/drivers/gjallar/bind; wait_phy
		iw phy $PHY interface add mon0 type monitor && ip link set mon0 up
		real_hears after-unbind-$round
	done
	for round in 1 2 3; do
		rmmod gjallar && insmod /m/gjallar.ko usb3=0; wait_phy
		iw phy $PHY interface add mon0 type monitor && ip link set mon0 up
		real_hears after-reload-$round
	done
	real_stop gjallar
}
group_realcycle() { real_cycle; }

# What ordinary Wi-Fi can do without a password: search, and authentication,
# which is the step before the password is needed.
real_wifi() {
	real_start "$1" "$2" || return
	ip link set mon0 down; iw dev mon0 del; ip link set wlan0 up
	for n in 1 2 3 4; do
		a=$(cut -d' ' -f1 /proc/uptime | tr -d .)
		iw dev wlan0 scan flush > /tmp/scan || echo "scan failed"
		b=$(cut -d' ' -f1 /proc/uptime | tr -d .)
		awk -v t=$((b - a)) '/^BSS / { n++ } /freq:/ { f[$2 > 4000]++ }
			END { printf "search: %d access points, %d on 2.4 GHz and %d on 5 GHz, in %d ms\n", n, f[0], f[1], t * 10 }' /tmp/scan
	done
	awk -v want="$(cat /ssid)" '/^BSS / { b = substr($2, 1, 17) } /freq:/ { f = int($2) }
		/^\tSSID: / { if (substr($0, 8) == want) print b, f }' /tmp/scan > /tmp/own
	while read -r b f; do
		dmesg -c > /dev/null
		iw dev wlan0 auth "$(cat /ssid)" $b open $f; sleep 1
		dmesg | grep -oE 'wlan0: (authenticat|send auth|.*timed out|.*denied).*' | sed 's/..:..:..:..:..:../<ap>/g'
		dmesg | grep -q 'wlan0: authenticated' && result authenticated-$f PASS || result authenticated-$f FAIL
		ip link set wlan0 down; ip link set wlan0 up; iw dev wlan0 scan > /dev/null
	done < /tmp/own
	ip link set wlan0 down; iw phy $PHY interface add mon0 type monitor
	real_stop "$1" "$2"
}
group_realwifigj() { real_wifi gjallar; }
group_realwifirtw() { real_wifi rtw88 rtw88_8822bu; }

# A complete connection to the network in /wpa.conf, see connect.sh.
real_net() {
	[ -s /wpa.conf ] || { result network-given FAIL; return; }
	for m in ccm ctr cmac gcm; do load $m; done
	real_start "$1" "$2" || return
	ip link set mon0 down; iw dev mon0 del; ip link set wlan0 up
	use_network /wpa.conf 15000
	ip link set wlan0 down; iw phy $PHY interface add mon0 type monitor
	real_stop "$1" "$2"
}
group_realnetgj() { real_net gjallar; }
group_realnetrtw() { real_net rtw88 rtw88_8822bu; }

# Sends 20 questions with each rate to the network in SSID. Only use your own.
real_ask() {
	real_start "$1" "$2" "flags control otherbss" || return
	for c in $(cat /channels); do
		set_channel mon0 $c || continue
		sleep 1
		for r in 2 11 12 48 108 ht0 ht7; do
			echo "$c: $(/airtool ask mon0 "$(cat /ssid)" $r 20)"
		done
	done
	real_stop "$1" "$2"
}
group_realaskgj() { real_ask gjallar; }
group_realaskrtw() { real_ask rtw88 rtw88_8822bu; }

# Tell what everybody is waiting for, if the test hangs until run.sh ends it.
(
	sleep $((155 + $(cat /minutes) * 120))
	echo "HANGS. All programs, and the last lines of the trace:"
	dmesg -n 8
	for p in /proc/[0-9]*; do
		[ -s $p/cmdline ] || grep -q ' D ' $p/stat 2>/dev/null || continue
		echo "$(cut -d' ' -f1-3 $p/stat): $(tr '\0' ' ' < $p/cmdline | cut -c1-60)"
		cat $p/stack 2>/dev/null
	done
	tail -5 $TRACE
	echo w > /proc/sysrq-trigger
) &
group=$(sed 's/.*gjtest=\([a-z]*\).*/\1/' /proc/cmdline)
"group_$group"
dmesg -c >> /tmp/all
# The simulated access point in the kernel reads the length of a frame after it
# has put it in a queue, where another processor may already have freed it.
known='KFENCE: use-after-free read in mac80211_hwsim_tx_frame_nl'
if grep -q "$known" /tmp/all; then
	echo "ignored a known fault in mac80211_hwsim"
	sed -i "/$known/,/======/d" /tmp/all
fi
if grep -E 'BUG|WARNING|Oops|KFENCE|UBSAN|Call trace|Unable to handle|blocked for more' /tmp/all; then
	result kernel-log FAIL
	grep -A25 -E 'BUG|WARNING|Oops|KFENCE|UBSAN' /tmp/all | head -60
else
	result kernel-log PASS
fi
echo "GROUP DONE after $(cut -d. -f1 /proc/uptime) s"
poweroff -f
