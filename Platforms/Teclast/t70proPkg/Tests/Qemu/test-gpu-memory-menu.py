#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise Delete and Volume Up, single-Esc navigation, LTE and SD GPU policy.
Uses the t70-test board and a synthetic card. The keypad starts unconfigured."""
import argparse
import hashlib
import json
import re
import struct
import sys
import tempfile
import time
import uuid
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[5] / 'Windows/Tests/VirtualPc'))
import t70vm

OFFSET = 1 << 20
LOADER = 'EFI/Microsoft/Boot/bootmgfw.efi'
MARKER = b'T70 virtual Windows ESP marker'
CONFIG = 'EFI/T70GPU.CFG'
LIMIT = (0x4D473754, 1, 2048, 0xFFFFF7FF)
EMPTY = (0, 0, 0, 0)


def make_card(path):
    """One 320 MiB FAT32 ESP, on a sparse 1 GiB SD with 512-byte sectors."""
    start, length, last = OFFSET // 512, 320 * 2048, 1024 * 2048 - 1
    t70vm.write_fat32(path, length * 512, 'T70TEST', {LOADER: MARKER}, partition=OFFSET)
    mbr = bytearray(512)
    mbr[446:462] = struct.pack('<B3sB3sII', 0, b'\0\2\0', 0xee, b'\xff' * 3, 1, last)
    mbr[510:] = b'\x55\xaa'
    table = bytearray(128 * 128)
    esp = uuid.UUID('c12a7328-f81f-11d2-ba4b-00a0c93ec93b').bytes_le
    struct.pack_into('<16s16sQQQ72s', table, 0, esp, uuid.UUID(int=2026122601).bytes_le,
                     start, start + length - 1, 0, 'EFI system partition'.encode('utf-16-le'))

    def header(mine, other, base):
        data = bytearray(512)
        struct.pack_into('<8sIIIIQQQQ16sQIII', data, 0, b'EFI PART', 0x10000, 92, 0, 0, mine, other,
                         34, last - 33, uuid.UUID(int=202612265).bytes_le, base, 128, 128, zlib.crc32(table))
        struct.pack_into('<I', data, 16, zlib.crc32(data[:92]))
        return data

    with path.open('r+b') as disk:
        disk.truncate((last + 1) * 512)
        disk.write(mbr + header(1, last, 2) + table)
        disk.seek((last - 32) * 512)
        disk.write(table + header(last, 1, last - 32))


def snapshot(path):
    # The SD model does not account requests in query-blockstats. Compare the
    # entire medium and its modification time around the non-interactive boot.
    digest = hashlib.sha256()
    with path.open('rb') as disk:
        for chunk in iter(lambda: disk.read(1024 * 1024), b''):
            digest.update(chunk)
    return path.stat().st_mtime_ns, digest.digest()


def read_card(path):
    with path.open('rb') as disk:
        fs = t70vm.Fat32(disk, offset=OFFSET)
        return {name.upper(): fs.read(cluster, size) for name, cluster, size in fs.walk()}


def read(vm, address, count=1):
    raw = vm.monitor(f'xp /{count}wx {address:#x}')
    result = tuple(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{8})', raw))
    assert len(result) == count, raw
    return result


def wait_for(vm, address, value, timeout):
    end = time.monotonic() + timeout
    while vm.wait(.12):
        current = read(vm, address, len(value))
        if current == value:
            return
        if time.monotonic() >= end:
            raise RuntimeError(f'{address:#x} expected {value}, got {current}')
    raise RuntimeError('QEMU exited')


def press(vm, key, duration=.2):
    vm.qmp('qom-set', path='/machine', property=key, value=True)
    vm.wait(duration)
    vm.qmp('qom-set', path='/machine', property=key, value=False)
    vm.wait(.65)


def screen(vm):
    # QEMU may still show the last frame when a key has just been dispatched.
    frame = vm.dir / 'setup.ppm'
    vm.qmp('screendump', filename=str(frame))
    return hashlib.sha256(frame.read_bytes()).digest()


def wait_screen(vm, previous, *, same, description):
    deadline = time.monotonic() + 12
    while vm.wait(.2) and time.monotonic() < deadline:
        current = screen(vm)
        if (current == previous) == same:
            return current
    raise RuntimeError(f'Screen did not settle after {description}')


def keyboard(vm, *keys):
    for key in keys:
        vm.keys(key)
        vm.wait(.85)


def check_escape(vm):
    # A single keyboard Esc must restore the highlighted parent entry for
    # each formset, even on a repeat visit. Never send a second Esc to retry.
    for name in ('Device Manager', 'Boot Manager', 'Boot Maintenance Manager'):
        keyboard(vm, 'down')
        vm.wait(.75)
        parent = screen(vm)
        keyboard(vm, 'ret')
        wait_screen(vm, parent, same=False, description='opening ' + name)
        vm.wait(.75)
        keyboard(vm, 'esc')
        wait_screen(vm, parent, same=True, description='one Esc from ' + name)
        print('single Esc returned from', name, flush=True)
    keyboard(vm, 'up', 'up', 'ret')
    vm.wait(1.5)


def run(args, work):
    sd = work / 'sd.img'
    make_card(sd)
    board = json.loads(args.board.read_text())
    assert board[:2] == ['-M', 't70-test'] and '-drive' not in board and '-blockdev' not in board
    assert all('addr=0x100100' not in arg.lower() for arg in board), 'keypad must not be preset'
    board[board.index('-kernel') + 1] = str(args.firmware.resolve())
    board += ['-accel', args.accel, '-nodefaults', '-nic', 'none', '-no-shutdown',
              '-drive', f'if=none,id=sdmedium,format=raw,file={sd}',
              '-device', 'sd-card,id=sd,drive=sdmedium,bus=sd-bus', '-serial', 'file:serial.log']
    for cycle in (1, 2):
        folder = work / str(cycle)
        folder.mkdir()
        if cycle == 2:
            before = snapshot(sd)
        # First boot uses only USB input. Cold reload uses only tablet keys.
        usb = ['-device', 'usb-kbd,id=kbd,bus=usb-bus.0,port=1'] if cycle == 1 else []
        vm = t70vm.Machine(folder, args.qemu.resolve(), board + usb)
        try:
            wait_for(vm, 0x43F7F810, (5,), 75)
            assert read(vm, 0x10010024)[0] & 1
            assert read(vm, 0x10010018)[0] & 0x3FFF == 1024
            assert read(vm, 0x43F7F550, 4) == (EMPTY if cycle == 1 else LIMIT)
            print(f'boot {cycle} keypad ready, GPHD {read(vm, 0x43F7F550, 4)}', flush=True)
            vm.wait(.5)
            if cycle == 1:
                vm.keys('delete')
                wait_for(vm, 0x43F7F810, (6,), 45)
                vm.wait(2)
                check_escape(vm)
                # The first setting is LTE. Cancel a changed choice, confirm
                # it separately and ensure the value survives leaving the form.
                enabled = screen(vm)
                keyboard(vm, 'ret', 'down')
                wait_screen(vm, enabled, same=False, description='LTE choices')
                keyboard(vm, 'esc')
                wait_screen(vm, enabled, same=True, description='cancel LTE')
                keyboard(vm, 'ret', 'down', 'ret')
                vm.wait(1)
                disabled = screen(vm)
                assert disabled != enabled
                keyboard(vm, 'esc')
                wait_screen(vm, disabled, same=False, description='leaving Device Manager')
                keyboard(vm, 'ret')
                wait_screen(vm, disabled, same=True, description='reopening Device Manager')
                keyboard(vm, 'down', 'ret', 'down', 'down', 'down', 'down', 'ret')
                wait_for(vm, 0x43F7F550, LIMIT, 20)
            else:
                press(vm, 'volume-up')
                wait_for(vm, 0x43F7F810, (6,), 45)
                vm.wait(2)
                # UEFI Setup immediately precedes the SD card in the boot menu.
                press(vm, 'volume-up')
                press(vm, 'power-key')
                wait_for(vm, 0x43F7F810, (10,), 20)
                vm.wait(2)
                for key in ('volume-down', 'power-key', 'volume-down'):
                    press(vm, key)
                vm.wait(1)
                saved = screen(vm)
                press(vm, 'power-key')
                press(vm, 'volume-up')
                wait_screen(vm, saved, same=False, description='GPU choices')
                press(vm, 'power-key', duration=1.1)
                wait_screen(vm, saved, same=True, description='cancel GPU choice')
                assert read(vm, 0x43F7F550, 4) == LIMIT
        finally:
            vm.stop()
        if cycle == 2:
            assert snapshot(sd) == before, 'SD modified on cold load'
        files = read_card(sd)
        assert files[LOADER.upper()] == MARKER and files[CONFIG] == struct.pack('<4I', *LIMIT), files.keys()
    print('Delete, Volume Up, Esc, LTE, GPU save and read-only cold reload passed')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('board', 'firmware', 'qemu'):
        parser.add_argument('--' + arg, type=Path, required=True)
    parser.add_argument('--accel', choices=('hvf', 'tcg'), default='hvf')
    with tempfile.TemporaryDirectory(prefix='t70-gpu-menu-') as tmp:
        run(parser.parse_args(), Path(tmp))
