#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Frema01
# Connect to a real network with a real adapter, in a throwaway VM.
#
# usage: connect.sh <network> [gj|rtw]
#
# gj is this driver (default) and rtw is rtw88. Asks for the password, for WPA2 or
# WPA3. It is not shown and not logged, and it is removed when the test is over.
# ADAPTER and COUNTRY are as in run.sh.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
[ $# -gt 0 ] || { sed -n '3,9s/^# \{0,1\}//p' "$0" >&2; exit 1; }
network=$1
group=realnet${2:-gj}
export ADAPTER="${ADAPTER:-2357:0138}"
"$here/find_adapter.sh" "$ADAPTER"

umask 077
dir=$(mktemp -d)
watcher=
clean() {
	stty echo 2>/dev/null || true
	[ -z "$watcher" ] || kill "$watcher" 2>/dev/null || true
	rm -rf "$dir"
}
trap clean EXIT
trap 'exit 1' HUP INT TERM

printf 'Password for %s: ' "$network" >&2
stty -echo 2>/dev/null || true
IFS= read -r password || true
stty echo 2>/dev/null || true
echo >&2
[ ${#password} -ge 8 ] && [ ${#password} -le 63 ] ||
	{ echo "A password has 8 to 63 characters." >&2; exit 1; }

cat > "$dir/wpa.conf" <<END
${COUNTRY:+country=$COUNTRY}
sae_pwe=2
network={
	ssid=$(printf %s "$network" | od -An -v -tx1 | tr -d ' \n')
	scan_ssid=1
	key_mgmt=WPA-PSK SAE
	ieee80211w=1
	psk="$password"
}
END
unset password

export WPA_CONF="$dir/wpa.conf"
log=$dir/vm/vm-$group.log
shown=0
show() {	# the results that have come since the last time
	[ -f "$log" ] || return 0
	tr -d '\r' < "$log" | sed -n 's/^RESULT //p' > "$dir/results"
	tail -n +$((shown + 1)) "$dir/results"
	shown=$(wc -l < "$dir/results")
}
echo "This takes about three minutes, and loads the network fully for half a minute. The results appear as they come." >&2
(while sleep 1; do show; echo "$shown" > "$dir/shown"; done) &
watcher=$!
status=0
"$here/run.sh" "$dir/vm" "$group" > "$dir/summary" || status=$?
kill "$watcher" 2>/dev/null || true
wait "$watcher" 2>/dev/null || true
watcher=
shown=$(cat "$dir/shown" 2>/dev/null || true); shown=${shown:-0}
show
grep 'did not finish' "$dir/summary" || true
[ $status = 0 ] && echo "Everything passed." || echo "Something failed."
mkdir -p "$here/../../build"
[ ! -f "$log" ] || { cp "$log" "$here/../../build/"; echo "The log is build/vm-$group.log" >&2; }
exit $status
