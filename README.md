# Gjallar

A Linux driver for USB Wi-Fi adapters with the Realtek RTL8812BU or RTL8822BU chip. It is made for monitor mode and frame injection first, and ordinary Wi-Fi second. It is an independent driver built on mac80211, so `iw`, NetworkManager, Wireshark and aircrack-ng see an ordinary interface.

> **Status: early.** On a real adapter, monitor mode works on 2.4 and 5 GHz in both USB 2 and USB 3, with fast channel changes and with injected frames that an access point acknowledges. In USB 2 it also connects to an ordinary home network with a password. That has not been tried in USB 3 yet. Speed has not been measured, and all of this was done from a virtual machine with one adapter. Do not use it on a machine that you depend on.

In Norse mythology, Gjallarhorn is the horn that is heard in all worlds.

## What it does

**Monitor mode**

- Captures on 2.4 and 5 GHz with 20, 40 and 80 MHz channels.
- Marks each frame with the channel it was received on. Frames that arrive around a channel change and cannot be placed safely are dropped and counted.
- Injects frames with the rate, number of attempts and sequence number that the program asks for, and reports whether an ACK came back.
- Works next to a connection, on the channel of that connection.
- Keeps its channel when an ordinary interface such as `wlan0` is opened.

**Ordinary Wi-Fi**

- Connects to open, WPA2 and WPA3 networks, with 802.11n and 802.11ac.
- Encrypts CCMP in the chip. The kernel takes care of the other ciphers.
- Adjusts rates, gain and transmit power to the signal and the temperature.

**When something goes wrong**

- Resets a USB endpoint that has stopped, and goes on without a restart.
- Starts the adapter again if the chip loses its state or USB stops working, and keeps the connection if it can.
- Shows lost frames, errors and restarts as counters.

Not supported: access point, Wi-Fi Direct, mesh, Bluetooth and power saving.

## Hardware

| Adapter | USB ID | State |
|---|---|---|
| TP-Link Archer T3U Plus | `2357:0138` | First target. Monitor mode and injection work in USB 2 and USB 3, ordinary Wi-Fi in USB 2 |

Other adapters with the same chip may work, but the wiring of the radio differs between them. The driver refuses types it has no tables for. To try one, load the driver and run this with the ID from `lsusb`:

```
echo 1234 5678 | sudo tee /sys/bus/usb/drivers/gjallar/new_id
```

## Install

You need Linux 6.18 or newer, the kernel headers, a compiler, and the firmware file `rtw88/rtw8822b_fw.bin`. The firmware is in `firmware-realtek` on Debian and Kali, and in `linux-firmware` on most others.

```
make
sudo make install
```

Unplug the adapter and plug it in again. `make install` also stops `rtw88_8822bu` from loading automatically, because both drivers want the same adapter. `sudo make uninstall` removes everything again.

A `dkms.conf` is included for those who want the driver rebuilt with each new kernel. With Secure Boot, the module must be signed with a key that your machine trusts. `make install` may complain about `signing_key.pem`. Without Secure Boot, that does not matter.

To try the driver without installing it:

```
sudo modprobe mac80211
sudo modprobe -r rtw88_8822bu
sudo insmod src/gjallar.ko
```

## Use

Ordinary Wi-Fi works through NetworkManager or wpa_supplicant as with any other adapter.

Monitor mode, where `phy0` may have another number on your machine:

```
sudo iw phy phy0 interface add mon0 type monitor
sudo ip link set mon0 up
sudo iw dev mon0 set freq 5180 80MHz
```

Things to know about channels:

- Bring the interface up first, and then choose the channel. The other way round gives an error, and on Kali also a warning from mac80211 in the kernel log. It is harmless.
- Choose a channel before you inject, and again if the interface has been down. Without one, the interface hears the channel the radio is on, but the kernel drops injected frames without telling.
- Give injected frames a rate and at least one retry in the radiotap header if you want to know whether an ACK came back. The Kali kernel does not wait for ACKs otherwise.
- There is one radio. If a connection and a monitor interface want different channels, the first one keeps its channel and the other gets "Device or resource busy".
- Most kernels refuse to change the channel of a monitor interface while an ordinary interface is up, with any driver. Take it down first, for example with `sudo ip link set wlan0 down`. The Kali kernel allows it as long as the ordinary interface is not connected.
- A scan on the ordinary interface leaves the channel for a moment.
- If the access point moves to another channel, a monitor interface that has chosen the old one keeps the connection from following. It comes back when the monitor interface is closed. One without a chosen channel does not get in the way.

Load the module with `usb3=0` to keep the adapter in USB 2. This can help if USB 3 disturbs reception on 2.4 GHz.

In a virtual machine, the change from USB 2 to USB 3 looks as if the adapter was unplugged, and you may have to connect it to the machine again. `usb3=0` avoids that too.

Counters and measurements are in `/sys/kernel/debug/ieee80211/phy0/gjallar/`.

Only inject frames into networks and devices that you own or have permission to test. The driver follows the channel and power limits of the country set with `iw reg set`.

## Tests

| Command | What it does |
|---|---|
| `make test` | Unit tests with address and undefined behaviour checks |
| `make fuzz` | Random input to everything that reads data from the adapter or from programs |
| `make sparse` | Static check of the kernel module |
| `make vmtest` | The driver against a simulated adapter in throwaway virtual machines |

`make vmtest` never loads anything into the kernel of your machine. It boots small virtual machines where a program plays the role of the USB adapter. It checks that each frame, register and firmware message is as expected, and compares many of them with the in-kernel driver rtw88. For ordinary Wi-Fi, hostapd is the access point.

What is tested there: capture and injection while changing channels, WPA2 and WPA3 with traffic, new keys, scanning during a connection, a lost access point, unplugging and unloading at bad moments, damaged USB data, USB endpoints that stop, a chip that crashes, and a monitor interface and a connection that want different channels.

With `ADAPTER=2357:0138 tests/vm/run.sh build realgj`, the virtual machine borrows a real adapter and listens on some channels. Other groups change channel quickly, start and stop the adapter, search for networks, or send a few frames to your own access point. Most of them can run with rtw88 too, for comparison. See the top of `tests/vm/run.sh`.

`tests/vm/connect.sh <network>` makes a complete connection with a real adapter in the virtual machine. It asks for the password, and removes it when the test is over.

`make vmtest` needs `qemu-system` for the architecture of your machine, `busybox`, `cpio`, `iw`, `hostapd`, `wpasupplicant`, `wireless-regdb`, the firmware and a kernel with kprobes. It has been run on arm64. Support for x86_64 is written but not tried.

See [CONTRIBUTING.md](CONTRIBUTING.md) if you want to report a problem or change something.

## How it is built

| Path | Content |
|---|---|
| `src/gj_wifi.c` | The connection to mac80211 |
| `src/gj_data.c` | Frames in and out over USB, and recovery |
| `src/gj_link.c`, `src/gj_track.c` | Connections, and adjustments while the radio runs |
| `src/gj_chip.c`, `src/gj_fwload.c`, `src/gj_mac.c`, `src/gj_phy.c` | Power, firmware, MAC and radio |
| `src/gj_usb.c` | Finding the adapter, and access to its registers |
| `src/gj_{rx,tx,efuse,fw,chan,power,gain,heat,ra,rate}.c` | Parsers and calculations without any kernel calls, which are also built as ordinary programs for unit tests and fuzzing |
| `src/gj_tables_8822b.c` | Radio settings, generated by `tools/gen_tables.py` |
| `tests/` | Unit tests, fuzzing, and the simulated adapter |
| `docs/` | Background and plan, in Norwegian |

## Credits and licence

Gjallar is licensed under GPL-2.0, see [LICENSE](LICENSE).

The code is written from scratch, but the knowledge of the chip is not. Register meanings, start-up sequences and limits come from the [rtw88](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/net/wireless/realtek/rtw88) driver in Linux, Copyright(c) 2018-2019 Realtek Corporation. The radio tables are generated from its source, which is available under GPL-2.0 or BSD-3-Clause.

The firmware belongs to Realtek. It is not included here, and is loaded unchanged from your system.

This project is not connected to Realtek or TP-Link.
