#!/usr/bin/python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2027 Frema01
# How long the kernel takes to change channel: one netlink request, timed until its answer.
import socket, struct, sys, time
dev, rounds = sys.argv[1], int(sys.argv[2])
s = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16); s.bind((0, 0)); s.settimeout(5)
def attr(t, v): return struct.pack('HH', 4 + len(v), t) + v + b'\0' * (-len(v) % 4)
def ask(fam, flags, cmd, body):
    m = struct.pack('BBH', cmd, 0, 0) + body
    s.send(struct.pack('IHHII', 16 + len(m), fam, flags, 1, 0) + m)
    return s.recv(65536)
r = ask(16, 1, 3, attr(2, b'nl80211\0'))
p, fam = 20, None
while p < len(r):
    l, t = struct.unpack_from('HH', r, p)
    if t & 0x3fff == 1: fam = struct.unpack_from('H', r, p + 4)[0]
    if l < 4: break
    p += (l + 3) & ~3
ix = socket.if_nametoindex(dev)
def tune(f):	# 20 MHz wide
    a = time.perf_counter()
    r = ask(fam, 5, 2, attr(3, struct.pack('I', ix)) + attr(38, struct.pack('I', f)) + attr(159, struct.pack('I', 1)) + attr(160, struct.pack('I', f)))
    ms = (time.perf_counter() - a) * 1e3
    e = struct.unpack_from('i', r, 16)[0]
    if e: sys.exit(f'{f}: error {e}')
    return ms
for name, fs in (('same-band-2.4', (2412, 2437, 2462)), ('same-band-5', (5180, 5200, 5220)), ('other-band', (2462, 5180))):
    tune(fs[-1]); print('switch', name, *(f'{tune(fs[i % len(fs)]):.2f}' for i in range(rounds)))
