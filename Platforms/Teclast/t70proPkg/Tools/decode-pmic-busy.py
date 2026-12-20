#!/usr/bin/env python3
"""Decode the MtkBatteryPmicBusy registry value (REG_BINARY) of the BAT0 device key.

Usage: decode-pmic-busy.py HEX | FILE | -

FILE or - may hold the bare hex, a reg export, or a whole report written by
Windows/Tools/T70-Collect-WoA-Full-Diagnostics.cmd. In a report every
MtkBatteryPmicBusy line is decoded under the device it belongs to.

MtkBattery 0.1.6.14 writes the 164-byte MTK_PMIC_BUSY_TRACE of its own driver image,
followed by MsSinceBoot and Writes (172 bytes). Every driver image has its own trace,
so this one covers only PMIC calls made by MtkBattery.sys. A zero counter means that
the event was not seen, not that the step succeeded.

The trace records the boundary that answered Busy. Who held the resource is a
separate question: the holder line says unknown unless the boundary lies inside
this driver image.
"""
import string
import struct
import sys

SRC = 'Other LocalClient LocalBattery Prm Wire WireResult Gauge Register'.split()
PH = 'None Lock Query Acquire Operation Ack Release Unlock'.split()
OPS = ('Query BeginRead BeginWrite Step Ack BeginKeySnapshot AcquireKeyLease ReleaseKeyLease '
       'AckKeySnapshot AcquireSdPower ReleaseSdPower AcquireConnRails ReleaseConnRails '
       'BeginConnRead BeginConnWrite AcquireGaugeLease ReleaseGaugeLease BeginGaugeRead '
       'BeginGaugeWrite AcquireAudioLease ReleaseAudioLease BeginAudioRead BeginAudioWrite').split()
STATE = 'Idle Pending Done Fault'.split()
RES = ('Success InProgress Invalid Busy WrongState IoError Timeout StaleGeneration Exhausted '
       'SiblingPending').split()
NT = {0: 'none', 0x80000011: 'STATUS_DEVICE_BUSY', 0xC00000A3: 'STATUS_DEVICE_NOT_READY',
      0xC0EE0202: 'PRM concurrent operation', 0xC0EE0204: 'PRM module already locked',
      0xC0EE020D: 'PRM interface inaccessible'}
MALI = {0: 'Ok', 3: 'Busy', 4: 'Timeout'}
SITE = {1: 'OTP read enable already set', 2: 'OTP busy bit set'}


def site(detail):
    number, value = detail >> 16, detail & 0xFFFF
    if number == 1 and value == 1:
        # RG_OTP_RD_SW handed over as 1 by the boot chain. Only drivers built
        # before the 2026-12-18 RD_SW fix refused it; later ones read and clear it.
        return 'OTP read enable left at 1 by the boot chain; refused only by drivers before the RD_SW fix'
    if number == 1:
        return 'OTP read enable has bits outside RD_SW'
    return SITE.get(number, '?')
FMT = '<IHHI8I8I4BI4BI14I4BI4BI'
HOLDER = {1: 'this driver image (another PMIC call of MtkBattery.sys was in progress)',
          2: 'this driver image (MtkBattery.sys itself: a battery or gauge call in progress, or its own restore pending)'}
UNKNOWN = {0: 'no traced cause',
           3: 'PRM refused the call; its status does not name the other caller',
           4: 'the firmware broker answered Busy; its reply does not name the owner',
           5: 'the firmware broker reported Busy; its reply does not name the owner',
           6: 'the gauge sequence ended Busy; nothing records who left it so',
           7: 'a PMIC register read as busy; nothing records who set it'}
OLD = '<non-scalar omitted>'


def name(table, index):
    return '%s(%d)' % (table[index], index) if index < len(table) else str(index)


def nt(value):
    return ('0x%08X %s' % (value, NT.get(value, ''))).strip()


def event(fields, seen):
    if not seen:
        return 'none'
    source, phase, op, wire, detail = fields
    if source == 0:
        return 'source=Other(0), no traced cause'
    out = 'source=%s phase=%s' % (name(SRC, source), name(PH, phase))
    if op < 255:
        out += ' op=%s' % name(OPS, op)
    if wire < 255:
        out += ' reply=state %s, result %s' % (name(STATE, wire >> 4), name(RES, wire & 15))
    if source == 3:
        out += ' ntstatus=' + nt(detail)
    elif source == 4:
        out += ' echo=' + ('changed' if detail else 'unchanged')
    elif source == 7:
        out += ' site=%d (%s) value=0x%04X' % (detail >> 16, site(detail), detail & 0xFFFF)
    else:
        out += ' detail=0x%X' % detail
    return out


def holder(fields, seen):
    if not seen:
        return 'none'
    if fields[0] in HOLDER:
        return HOLDER[fields[0]]
    return 'unknown (%s)' % UNKNOWN.get(fields[0], 'source not known to this decoder')


def show(label, fields, seen):
    print('  %s boundary: %s' % (label, event(fields, seen)))
    print('  %s holder:   %s' % (label, holder(fields, seen)))


def read(arg):
    if arg == '-':
        return sys.stdin.read()
    try:
        raw = open(arg, 'rb').read()
    except OSError:
        return arg
    if raw[:2] in (b'\xff\xfe', b'\xfe\xff'):
        return raw.decode('utf-16')
    return raw.decode('utf-8-sig', 'replace')


def parse(text):
    if 'hex:' in text:
        text = text.split('hex:', 1)[1]
    drop = string.whitespace + ',:-' + chr(92)
    return bytes.fromhex(''.join(c for c in text.replace('0x', '') if c not in drop))


def decode(data):
    if len(data) not in (164, 172):
        raise ValueError('expected 164 or 172 bytes, got %d' % len(data))
    f = struct.unpack(FMT, data[:164])
    magic, version, size, total = f[:4]
    if not (magic == 0x59534250 and version == 1 and size == 164):
        raise ValueError('not a version 1 trace: magic 0x%08X version %d size %d' % (magic, version, size))
    counts = lambda names, values: ', '.join('%s=%d' % (names[i], n) for i, n in enumerate(values) if n) or 'none'
    (lock_ok, lock_no, lock_st, unlock_ok, unlock_no, unlock_st, not_run, not_run_st,
     client, kept, calls, busy, unattributed, last_result) = f[30:44]
    if len(data) == 172:
        print('written %d ms after boot, write number %d' % struct.unpack('<II', data[164:]))
    print('busy events seen by this driver image: %d' % total)
    print('  by source: ' + counts(SRC, f[4:12]))
    print('  by phase:  ' + counts(PH, f[12:20]))
    show('first', f[20:25], total)
    show('last ', f[25:30], total)
    print('module lock: ok=%d refused=%d (one per failed acquisition, after its pauses) last status=%s'
          % (lock_ok, lock_no, nt(lock_st)))
    print('module unlock: ok=%d refused=%d last status=%s' % (unlock_ok, unlock_no, nt(unlock_st)))
    print('PRM calls not run for a reason other than Busy: %d last status=%s' % (not_run, nt(not_run_st)))
    print('client state=%d, lock kept=%d' % (client, kept))
    print('battery snapshots: calls=%d busy=%d busy without a traced cause=%d last result=%s'
          % (calls, busy, unattributed, MALI.get(last_result, str(last_result))))
    show('first busy', f[44:49], busy)
    show('last busy ', f[49:54], busy)


def report(text):
    """Decode every MtkBatteryPmicBusy line of a collector report."""
    found = failed = 0
    where = '?'
    for line in text.replace(chr(13), '').split(chr(10)):
        if line[:1] not in ('', ' ', chr(9)):
            where = line.strip()
            continue
        key, colon, value = line.strip().partition(':')
        if not (key == 'MtkBatteryPmicBusy' and colon):
            continue
        found += 1
        print('%s: MtkBatteryPmicBusy' % where)
        try:
            if value.strip() == OLD:
                raise ValueError('not captured, this collector dropped the REG_BINARY value')
            decode(parse(value))
        except ValueError as error:
            failed += 1
            print('  %s' % error)
            print('  boundary: unknown')
            print('  holder:   unknown')
    if not found:
        print('no MtkBatteryPmicBusy line in this report: boundary unknown, holder unknown')
    return 0 if found and not failed else 1


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    text = read(sys.argv[1])
    lines = [line.strip() for line in text.split(chr(10))]
    if any(line.startswith('MtkBatteryPmicBusy:') or 'full device diagnostic' in line for line in lines):
        raise SystemExit(report(text))
    try:
        decode(parse(text))
    except ValueError as error:
        raise SystemExit(str(error))


if __name__ == '__main__':
    main()
