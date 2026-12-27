#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Exercise GPIO0, GpioClx, LID0 and Windows lid notifications on a throwaway SD."""
import argparse
import hashlib
import json
import re
import runpy
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
VIRTUAL = HERE.parents[4] / 'Windows/Tests/VirtualPc'
sys.path.insert(0, str(VIRTUAL))
import t70vm

RUN = runpy.run_path(str(VIRTUAL / 'run-t70.py'))
LEVELS = '10101'  # initial open, two full close and reopen cycles


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def bit(vm, address, index=0):
    raw = vm.monitor(f'xp /1wx {address:#x}')
    match = re.search(r':\s*0x([0-9a-fA-F]+)', raw)
    require(match, f'Cannot read {address:#x}')
    return (int(match[1], 16) >> index) & 1


def expect_gpio(vm, opened):
    # GpioClx re-arms a level trigger for the opposite level on each edge.
    actual = [bit(vm, 0x11EA0140, 25), bit(vm, 0x10005200), bit(vm, 0x1000B080),
              bit(vm, 0x1000B140), bit(vm, 0x1000B300), bit(vm, 0x1000B400)]
    expected = [1, 1 - opened, 0, 1, opened, 1]
    require(actual == expected, f'SMT DIN MASK SENS POL DOMAIN: got {actual}, expected {expected}')


def run(args, work):
    require(args.card.is_file() and args.firmware.is_file(), 'Use regular image files')
    with args.card.open('rb') as source:
        require(source.read(4) == b'QFI\xfb', 'Expected an installed qcow2 Windows SD')
    require(hashlib.sha256(args.firmware.read_bytes()).hexdigest() == args.sha256.lower(),
            'Firmware digest mismatch')
    board = json.loads(args.board.read_text())
    require(len(board) % 2 == 0 and board[:2] == ['-M', 't70-test'] and board.count('-kernel') == 1,
            'Expected a T70 board description')
    for key, value in zip(board[::2], board[1::2]):
        require(key in ('-M', '-smp', '-m', '-kernel', '-dtb') or
                (key == '-device' and value.startswith('loader,')), 'Use a disk-free LK handoff')
    board[board.index('-kernel') + 1] = str(args.firmware.resolve())
    desc = work / 'board.json'
    desc.write_text(json.dumps(board))
    disk = work / 'card.qcow2'
    t70vm.overlay(args.card, disk)
    card = t70vm.Card(disk, work)
    plan = (b'run powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass '
            b'-File %T70%\\lid.ps1\r\nshutdown\r\n')
    card.write({'t70/plan.txt': plan, 't70/lid.ps1': RUN['crlf'](HERE / 'test-windows-lid.ps1'),
                **{'t70/' + f: RUN['crlf'](VIRTUAL / 'guest' / f) for f in ('run.cmd', 'steps.ps1')}})
    args.board_arg = []
    vm = RUN['board'](args, work, disk, desc)
    deadline = time.monotonic() + args.timeout
    sent = 0
    off = False
    kernel = None
    last_read = 0
    try:
        while vm.wait(3):
            now = time.monotonic()
            require(now < deadline, f'Timeout after {sent} edges')
            for _, event, data in vm.events:
                require(event not in ('RESET', 'SUSPEND', 'WATCHDOG'), f'Unexpected {event}')
                if event == 'SHUTDOWN' and data.get('guest'):
                    off = True
            vm.events.clear()
            if off:
                break
            if kernel is None and RUN['clock'](vm):
                kernel = now
                print('Windows kernel running', flush=True)
            # Card.read pauses the guest briefly. Avoid early boot and I/O.
            if (kernel is None or now - kernel < 180 or sent == len(LEVELS) - 1 or
                    (not sent and now - last_read < 9)):
                continue
            last_read = now
            card.read(work, vm, only={'lid.txt'})
            path = work / 'lid.txt'
            if not path.is_file():
                continue
            seen = path.read_text('ascii').strip()
            require(LEVELS[:sent+1].startswith(seen), f'Unsolicited lid transition: {seen}')
            if len(seen) != sent + 1:
                continue
            expect_gpio(vm, int(seen[-1]))
            closed = int(seen[-1])
            vm.qmp('qom-set', path='/machine', property='lid-closed', value=closed)
            require(bit(vm, 0x10005200) == closed, 'GPIO0 did not follow the magnet')
            sent += 1
            print('Windows', seen, '->', 'close' if closed else 'open', flush=True)
    finally:
        vm.stop()
    card.read(work, only={'lid.txt', 'agent.log', 'run-1.txt'})
    report = work / 'lid.txt'
    log = work / 'agent.log'
    errors = work / 'run-1.txt'
    require(off and sent == len(LEVELS) - 1 and report.is_file() and report.read_text().strip() == LEVELS
            and log.is_file() and 'returned 0' in log.read_text(errors='replace'),
            'Incomplete Windows lid test. ' + (errors.read_text(errors='replace')[-500:] if errors.exists()
                                               else 'Check the guest agent and its battery setting.'))
    print('PASS Windows GUID_LIDSWITCH_STATE_CHANGE', LEVELS)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('board', 'firmware', 'card', 'qemu'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--sha256', required=True)
    parser.add_argument('--accel', choices=('hvf', 'tcg'), default='hvf')
    parser.add_argument('--timeout', type=int, default=1500)
    args = parser.parse_args()
    args.qemu = args.qemu.resolve()
    with tempfile.TemporaryDirectory(prefix='t70-lid-') as directory:
        run(args, Path(directory))
