#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Make the stock GenieZone hypervisor keep the PSCI context_id.

The T70 Pro (G3D1 V1.08) gz.img runs at EL2 under every OS the tablet boots
and handles the host's PSCI calls itself. Two of them break the PSCI rule
(Arm DEN0022, CPU_ON / CPU_SUSPEND / SYSTEM_SUSPEND: the core enters
entry_point_address with context_id in x0):

  CPU_ON              0x4969c: the target core's saved register frame is
                      cleared with memset (0x49728), ELR/SPSR are set, and the
                      caller's context_id (x3) is never read, so the core
                      enters the OS with x0 = 0.
  CPU_SUSPEND /       0x474b8: same clear (0x47588) before a power-down state;
  SYSTEM_SUSPEND      the warm entry (0x34c -> 0x3d4) ignores the x0 that the
                      secure monitor hands back, so a core that really powered
                      down wakes in the OS with x0 = 0.

Linux passes context_id 0 and never reads x0 there, so Android and Ubuntu
Touch did not notice. Windows does: its startup code takes the per-core
start block from x0, so every secondary core died and Setup saw one core.

The fix keeps everything GenieZone does and adds the missing store: each of
the two memset calls goes to a small routine in the zero padding at the end
of the executable region (0x6e5e4..0x6f000, inside [0, 0x70000) that the
start code maps read-only and executable) that calls the same memset and
then writes the caller's context_id into the frame's x0 slot (frame + 0, the
slot the guest-return path 0x1bf4/0x1c7c loads x0 from):

  CPU_ON:  x21 = caller's frame, [x21 + 24] = its x3 = context_id;
           x20 + 0x1000 = target core's frame.
  SUSPEND: x27 = context_id (CPU_SUSPEND x3, SYSTEM_SUSPEND x2);
           x21 + 0x1000 = this core's frame.

If the suspend call returns (standby, or denied) GenieZone restores the
saved frame copy and puts the return value in x0, as before.

Only the 'gz' image's code changes; the header, its certificates and the
'unmap2' image are copied unchanged. The gz partition itself stays stock:
the fix is applied in memory by the tablet's bl2_ext right after it loads gz
(see Docs/gz-psci-context.md, "LK 쪽 구현 명세"); EXPECTED, CODE and CALLS
below are that patch. Writing a patched image is kept for host tests.

Usage: gz-psci-context.py STOCK_GZ_IMG OUT_GZ_IMG   (or --check STOCK_GZ_IMG)
"""
import hashlib
import struct
import sys

STOCK_SHA256 = '7fe3c74e7ef689660b703760a8d0cd8109b75cb93b29d6ff897e367e6d1f9148'
HEADER = 0x200          # MediaTek image header before the 'gz' payload
PAYLOAD_SIZE = 0x263710
MEMSET = 0x6d39c

CAVE_START, CAVE_END = 0x6e5e4, 0x6f000
CAVE_ON = 0x6e600
CAVE_SUSPEND = 0x6e620

# Payload offset -> stock instruction word, checked before patching.
EXPECTED = {
    0x49720: 0x8b060394,  # add  x20, x28, x6         target core's per-cpu block
    0x49724: 0x91400680,  # add  x0, x20, #0x1000     its frame
    0x49728: 0x94008f1d,  # bl   memset               (patched: bl CAVE_ON)
    0x4972c: 0xf94037a0,  # ldr  x0, [x29, #104]      entry point
    0x49730: 0xf9088280,  # str  x0, [x20, #4352]     frame ELR
    0x49788: 0xd2800003,  # mov  x3, #0               (to the monitor: GZ's own context)
    0x47524: 0xf9400c3b,  # ldr  x27, [x1, #24]       CPU_SUSPEND context_id
    0x47570: 0x914006bc,  # add  x28, x21, #0x1000    this core's frame
    0x47584: 0xaa1c03e0,  # mov  x0, x28
    0x47588: 0x94009785,  # bl   memset               (patched: bl CAVE_SUSPEND)
    0x4758c: 0xf90882ba,  # str  x26, [x21, #4352]    frame ELR
    0x47684: 0xf940083b,  # ldr  x27, [x1, #16]       SYSTEM_SUSPEND context_id
    0x1c84: 0xa8c107e0,   # ldp  x0, x1, [sp], #16    guest return: x0 from frame + 0
}


def bl(source, target):
    delta = (target - source) // 4
    assert -(1 << 25) <= delta < (1 << 25)
    return 0x94000000 | (delta & 0x3ffffff)


def routine(at, store):
    return [
        0xa9bf7bfd,          # stp  x29, x30, [sp, #-16]!
        0x910003fd,          # mov  x29, sp
        bl(at + 8, MEMSET),  # bl   memset (x0 = frame, w1 = 0, x2 = 0x34c from the caller)
    ] + store + [
        0xa8c17bfd,          # ldp  x29, x30, [sp], #16
        0xd65f03c0,          # ret
    ]


CODE = {
    CAVE_ON: routine(CAVE_ON, [
        0xf9400ea1,          # ldr  x1, [x21, #24]     caller's x3 = context_id
        0xf9080281,          # str  x1, [x20, #4096]   target frame x0
    ]),
    CAVE_SUSPEND: routine(CAVE_SUSPEND, [
        0xf90802bb,          # str  x27, [x21, #4096]  frame x0 = context_id
    ]),
}
CALLS = {0x49728: CAVE_ON, 0x47588: CAVE_SUSPEND}


def word(data, offset):
    return struct.unpack_from('<I', data, offset)[0]


def check_stock(image):
    if hashlib.sha256(image).hexdigest() != STOCK_SHA256:
        raise SystemExit('not the T70 Pro G3D1 V1.08 gz.img (sha256 differs)')
    magic, size, name = struct.unpack_from('<II32s', image, 0)
    if magic != 0x58881688 or size != PAYLOAD_SIZE or name.split(b'\0')[0] != b'gz':
        raise SystemExit('unexpected MediaTek image header')
    payload = image[HEADER:HEADER + PAYLOAD_SIZE]
    for offset, value in EXPECTED.items():
        if word(payload, offset) != value:
            raise SystemExit(f'payload {offset:#x}: {word(payload, offset):#010x}, expected {value:#010x}')
    if any(payload[CAVE_START:CAVE_END]):
        raise SystemExit('padding at the end of the executable region is not empty')
    return payload


def patch_payload(payload):
    out = bytearray(payload)
    for at, words in CODE.items():
        assert CAVE_START <= at and at + 4 * len(words) <= CAVE_END
        for index, value in enumerate(words):
            struct.pack_into('<I', out, at + 4 * index, value)
    for site, target in CALLS.items():
        struct.pack_into('<I', out, site, bl(site, target))
    return bytes(out)


def patch_image(image):
    payload = check_stock(image)
    return image[:HEADER] + patch_payload(payload) + image[HEADER + PAYLOAD_SIZE:]


def main():
    args = sys.argv[1:]
    if len(args) == 2 and args[0] == '--check':
        check_stock(open(args[1], 'rb').read())
        print('stock gz.img: patch sites and padding as expected')
        return
    if len(args) != 2:
        raise SystemExit(__doc__)
    image = open(args[0], 'rb').read()
    patched = patch_image(image)
    changed = sum(1 for a, b in zip(image, patched) if a != b)
    open(args[1], 'wb').write(patched)
    print(f'{args[1]}: {len(patched)} bytes, {changed} bytes changed, '
          f'sha256 {hashlib.sha256(patched).hexdigest()}')


if __name__ == '__main__':
    main()
