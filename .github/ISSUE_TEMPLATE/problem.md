---
name: Something does not work
about: The driver does not load, stops, or does something wrong
---

**What happened, and what did you expect?**

**How can it be repeated?** The commands, and whether it happens every time.

**Does the same thing work with `rtw88` on the same machine?**

**Machine**

- Adapter, and its line from `lsusb`:
- Kernel (`uname -r`) and distribution:
- Virtual machine or directly on the hardware:
- USB speed (`lsusb -t`, 480M or 5000M):
- Country (`iw reg get`):

**Kernel log** from the moment the adapter was plugged in (`sudo dmesg | grep -iE 'gjallar|usb|firmware'`)

**Counters**, if the interface exists (`sudo grep -r . /sys/kernel/debug/ieee80211/phy*/gjallar/`)

The kernel log has the MAC address and serial number of your adapter. Remove them, and network names, if you do not want them to be public.
