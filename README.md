# Gjallar

A Linux driver for USB Wi-Fi adapters with the Realtek RTL8812BU or RTL8822BU chip. I made it for monitor mode and packet injection first. It does ordinary Wi-Fi too.

In Norse mythology, Gjallarhorn is the horn that can be heard in all worlds.

> **Status: early.** It works with the one adapter I have, a TP-Link Archer T3U Plus, mostly from a virtual machine, and briefly on a Raspberry Pi 5. I have not measured the speed yet. Please don't use it on a machine you depend on.

| | USB 2 | USB 3 |
|---|---|---|
| Monitor mode, 2.4 and 5 GHz | Works | Works |
| Packet injection | Works | Works |
| Wi-Fi with a password | Works | Works |

It can't be an access point, and Wi-Fi Direct, mesh, Bluetooth and power saving are not supported.

## Install

You need Linux 6.18 or newer. So far I have used it on Kali with Linux 7.3, and on a Raspberry Pi 5 with Linux 6.18 (USB 2 and monitor mode only). Both are arm64. On Kali and Debian, this gets what the build needs, and the firmware:

```
sudo apt install build-essential linux-headers-$(uname -r) firmware-realtek iw
```

On most other distributions the firmware is in a package called `linux-firmware`.

Get the code, open a terminal in its folder, and run:

```
make
sudo make install
```

The kernel already has a driver for this chip, `rtw88_8822bu`. Only one of them can have the adapter, and the one that is loaded first gets it. So take the old one out, and load this one:

```
sudo modprobe -r rtw88_8822bu
sudo modprobe gjallar
```

You only do that once. `make install` also stops `rtw88_8822bu` from loading by itself, by adding `/etc/modprobe.d/gjallar.conf`. **That goes for every adapter that uses `rtw88_8822bu`, not only the one below.** If you have another one with this chip, it will not work until you load that driver by hand or go back.

To go back:

```
sudo modprobe -r gjallar
sudo make uninstall
sudo modprobe rtw88_8822bu
```

## Use

For ordinary Wi-Fi there is nothing special to do. The adapter shows up like any other.

For monitor mode, find the number of your adapter with `iw dev`. If it says `phy#0`, use `phy0`:

```
sudo iw phy phy0 interface add mon0 type monitor
sudo ip link set mon0 up
sudo iw dev mon0 set freq 2437
```

That is channel 6. For channel 36 with 80 MHz, use `set freq 5180 80MHz`. Now `mon0` is ready for Wireshark, aircrack-ng and similar tools.

Only inject into networks and devices that you own or have permission to test. The driver follows the channel and power limits of the country you set with `iw reg set`.

## If something is wrong

**The channel can't be set.** Bring `mon0` up first, and choose the channel after that. If it says "Device or resource busy", another interface on the same adapter is using a different channel. Take it down, for example with `sudo ip link set wlan0 down`.

**Nothing is sent when I inject.** Choose a channel first, and do it again if the interface has been down. The kernel drops the packets without a word if there is no channel.

**The adapter disappears from my virtual machine.** The driver moves the adapter from USB 2 to USB 3, and to the virtual machine that looks as if it was unplugged. Connect it to the machine again, or tell the driver to stay in USB 2:

```
echo "options gjallar usb3=0" | sudo tee /etc/modprobe.d/gjallar-usb2.conf
```

Unplug the adapter, run `sudo modprobe -r gjallar`, and plug it in again. Delete the file if you change your mind.

**Reception is poor on 2.4 GHz.** USB 3 disturbs that band. On channel 11 I heard about a third as many packets in USB 3 as in USB 2. For capture on 2.4 GHz, stay in USB 2, as described above.

**The module will not load, and Secure Boot is on.** It has to be signed with a key that your machine trusts. If Secure Boot is off, you can ignore what `make install` says about `signing_key.pem`.

Anything else: open an issue, and include what the template asks for.

## Other adapters

| Adapter | USB ID | State |
|---|---|---|
| TP-Link Archer T3U Plus | `2357:0138` | This is the one I use |

Others with the same chip may work, but the radio is wired differently from one to the next. The driver refuses the types it has no settings for. To try one, take the ID from `lsusb` and write it like this:

```
echo 1234 5678 | sudo tee /sys/bus/usb/drivers/gjallar/new_id
```

I would like to hear how it went, also if it worked.

---

The rest is for those who want to know more.

## Why another driver?

I use this adapter mostly for monitor mode, and it kept locking up. While looking for the reason I found several things in `rtw88`, the driver in the kernel, that hurt monitor mode in particular. These numbers are from the same adapter in USB 2, with both drivers running in the same kind of virtual machine:

| | rtw88 | Gjallar |
|---|---|---|
| Heard nothing after a channel change on 2.4 GHz | 16 of 56 times | 0 of 56 |
| Beacons marked with the wrong channel while hopping | 40 of 705 | 0 of 1,217 |
| Rate of injected frames on 2.4 GHz | 1 Mbit/s, whatever was asked for | As asked |

On a Raspberry Pi 5 it was the same story, and a channel change took 13 ms instead of 85. On a channel it stays on, the two hear about the same. I have not compared speed or CPU use.

In USB 3 I found something worse. With much traffic in both directions, the chip stops handing over what it receives, and it stays that way. That happened with both drivers, within seconds. With `rtw88` the connection was gone 4 of 4 times. Gjallar notices it after about a tenth of a second and gets the chip going again, and the connection survived 33 of 33 times. The same happens in monitor mode on 2.4 GHz if you also ask for damaged frames (`fcsfail`): `rtw88` went deaf within seconds 4 of 4 times, while Gjallar kept hearing. I don't know what makes the chip do this, and I have only seen it from a virtual machine.

## Details about monitor mode

- Frames that arrive around a channel change, and can't be placed for certain, are dropped and counted.
- Injected frames get the rate and number of attempts from the radiotap header, and keep the sequence number in their own 802.11 header. But if another interface that is up has the address of the sender, the kernel puts in its own number, unless the radiotap header asks it not to (`TX_NOSEQNO`). The driver reports whether an ACK came back. On the Kali kernel, ask for a rate and at least one retry, or it will not wait for the ACK.
- A monitor interface can run next to a connection, on the channel of that connection. There is only one radio, so whoever comes first keeps its channel.
- Most kernels don't let a monitor interface change channel while an ordinary interface is up, whatever the driver is. Kali's kernel does, as long as the ordinary one is not connected.
- If you set the channel before the interface is up, Kali also writes a warning from mac80211 to the kernel log. It is harmless.
- A scan on the ordinary interface leaves the channel for a moment.
- If your access point moves to another channel, a monitor interface that has chosen the old one keeps the connection from following. Close it, and the connection comes back.

## Details about ordinary Wi-Fi

It connects to open, WPA2 and WPA3 networks with 802.11n and 802.11ac. The chip encrypts CCMP, and the kernel takes care of the other ciphers.

If the chip loses its state or USB stops, the driver starts the adapter again and keeps the connection if it can. Now and then the chip damages a frame when it stops like that in USB 3. The driver checks every frame that the chip has not decrypted, and drops the bad ones. For the rest it is up to TCP and UDP to notice.

Counters for lost frames, errors and restarts are in `/sys/kernel/debug/ieee80211/phy0/gjallar/`.

## More ways to install

To try the driver without installing it:

```
sudo modprobe mac80211
sudo modprobe -r rtw88_8822bu
sudo insmod src/gjallar.ko
```

There is a `dkms.conf` for building the driver again for each new kernel, but I have not tried it yet. DKMS does not stop `rtw88_8822bu` from loading, so copy `gjallar.conf` to `/etc/modprobe.d/` as well.

## Tests

| Command | What it does |
|---|---|
| `make test` | Unit tests with address and undefined behaviour checks |
| `make fuzz` | Random input to everything that reads data from the adapter or from programs |
| `make sparse` | Static check of the kernel module |
| `make vmtest` | The driver against a simulated adapter in throwaway virtual machines |

GitHub runs the first two on every change, and builds the module for x86_64, both for the newest Kali kernel and for Linux 6.18. Nothing there uses an adapter.

`make vmtest` is the big one. It boots small virtual machines where a program plays the role of the USB adapter, so nothing is loaded into your own kernel. It checks what the driver writes to the chip, compares much of it with rtw88, and then makes trouble: it pulls the adapter out at bad moments, damages USB data, crashes the chip and takes the access point away. The access point is hostapd.

It needs `qemu-system` for the architecture of your machine, `busybox`, `cpio`, `iw`, `hostapd`, `wpasupplicant`, `wireless-regdb`, the firmware and a kernel with kprobes. I have run it on arm64. There is support for x86_64, but I have not tried it.

A virtual machine can also borrow a real adapter:

```
ADAPTER=2357:0138 tests/vm/run.sh build realgj
```

This one listens on a few channels. The other tests are listed at the top of `tests/vm/run.sh`, and most of them can run with rtw88 for comparison. `tests/vm/connect.sh <network>` makes a full connection. It asks for the password, and removes it afterwards.

`sudo tests/radio/run.sh compare` measures monitor mode next to rtw88 on an ordinary machine. It loads the driver into your own kernel, and gives the adapter back afterwards.

## Source code

| Path | Content |
|---|---|
| `src/gj_wifi.c` | The connection to mac80211 |
| `src/gj_data.c` | Frames in and out over USB, and recovery |
| `src/gj_link.c`, `src/gj_track.c` | Connections, and adjustments while the radio runs |
| `src/gj_chip.c`, `src/gj_fwload.c`, `src/gj_mac.c`, `src/gj_phy.c` | Power, firmware, MAC and radio |
| `src/gj_usb.c` | Finding the adapter, and access to its registers |
| `src/gj_{rx,tx,efuse,fw,chan,power,gain,heat,ra,rate}.c` | Parsers and calculations without kernel calls, so they can be tested and fuzzed as ordinary programs |
| `src/gj_tables_8822b.c` | Radio settings, generated by `tools/gen_tables.py` |
| `tests/` | Unit tests, fuzzing, the simulated adapter and measurements with a real one |
| `docs/` | Background, plan and all measurements, in Norwegian |

See [CONTRIBUTING.md](CONTRIBUTING.md) if you want to change something.

## Credits and licence

Copyright (c) 2026 Frema01. Gjallar is licensed under GPL-2.0-only, see [LICENSE](LICENSE).

The code is new, but the knowledge of the chip is not. Register meanings, start-up sequences and limits come from the [rtw88](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/net/wireless/realtek/rtw88) driver in Linux, Copyright(c) 2018-2019 Realtek Corporation. The radio tables are generated from its source, which is available under GPL-2.0 or BSD-3-Clause. `src/gj_tables_8822b.c` names the exact version, and what was changed.

The firmware belongs to Realtek. It is not included here, and is loaded unchanged from your system.

This project is not connected to Realtek or TP-Link.
