#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Decode the MtkAudio render-path record (REG_BINARY MtkRenderDiag).

The driver keeps one versioned record under the speaker device's Device
Parameters key (Windows/MtkAudio/AudioRenderDiag.h has the layout; version 2
adds the FM receive path, version 1 records still decode). Either give the
value's bytes as hex, or read an offline SYSTEM hive:

    decode-audio-diag.py 4d524447...            hex on the command line
    decode-audio-diag.py dump.txt               a file: hex, "reg query"
                                                output, a .reg export
                                                (hex:..), or PowerShell's
                                                decimal byte list
    decode-audio-diag.py --hive SYSTEM          every ControlSet, every
                                                ACPI\\HANA67AD instance
                                                (needs regipy)

--json prints the decoded fields as JSON instead of the report.
"""
import argparse
import json
import re
import struct
import sys

MAGIC = 0x4744524D
SIZES = {1: 0x418, 2: 0x588}
NO_TIME = 0xFFFFFFFF
REASONS = {1: "Start", 2: "Run", 3: "Timer", 4: "Stop", 5: "Close", 6: "NewStream", 7: "Release",
           8: "Fm", 9: "FmTimer"}
FLAGS = ["running", "profile applied", "speaker path on", "platform lost (streams refused)",
         "restore pending", "IRQ faulted", "adapter power registered",
         "amplifier state retained (soft reset changed configuration)",
         "I2S3 path found on at start"]
STAGES = ["Started", "Resources", "Platform", "AmpOpen", "AmpIdentify", "Firmware", "AmpProfile",
          "AfePower", "Speaker", "AmpPower", "Board", "Endpoint", "ResumePlatform",
          "ResumeAfePower", "Interrupted"]
PLATFORM = ["Ready", "Invalid", "ReadFailed", "DomainOff", "DomainControl", "BusProtected",
            "InfraAudioGate", "Infra26mGate", "AudioMux", "IntbusMux", "Apll2Off", "Apll2Rate",
            "Aud2Mux", "Engen2Mux", "Pinmux"]
AW_CODES = ["Done", "Invalid", "BadProfile", "IoFailed", "PllUnlocked", "StatusBad", "ResetFailed"]
KSSTATE = ["STOP", "ACQUIRE", "PAUSE", "RUN"]
STATUS = {0: "SUCCESS", 0x103: "PENDING", 0xC000000D: "INVALID_PARAMETER",
          0xC00000A3: "DEVICE_NOT_READY", 0xC0000184: "INVALID_DEVICE_STATE",
          0xC000009C: "DEVICE_DATA_ERROR", 0xC00000B5: "IO_TIMEOUT", 0xC00000BB: "NOT_SUPPORTED",
          0xC000009A: "INSUFFICIENT_RESOURCES", 0xC000000E: "NO_SUCH_DEVICE"}
AFE = [(0x000, "AUDIO_TOP_CON0"), (0x004, "AUDIO_TOP_CON1"), (0x008, "AUDIO_TOP_CON2"),
       (0x00C, "AUDIO_TOP_CON3"), (0x010, "AFE_DAC_CON0"), (0x020, "AFE_CONN0"),
       (0x024, "AFE_CONN1"), (0x040, "AFE_I2S_CON3"), (0x048, "AFE_CONN_24BIT"),
       (0x04C, "AFE_DL1_CON0"), (0x050, "AFE_DL1_BASE_MSB"), (0x054, "AFE_DL1_BASE"),
       (0x058, "AFE_DL1_CUR_MSB"), (0x05C, "AFE_DL1_CUR"), (0x060, "AFE_DL1_END_MSB"),
       (0x064, "AFE_DL1_END"), (0x27C, "AFE_I2S_MON"), (0x2E4, "AFE_IRQ_MCU_CON1"),
       (0x2EC, "AFE_DAC_MON"), (0x300, "AFE_IRQ_MCU_CNT0"), (0x310, "AFE_IRQ0_MCU_CNT_MON"),
       (0x3A0, "AFE_IRQ_MCU_CON0"), (0x3A4, "AFE_IRQ_MCU_STATUS"), (0x3B4, "AFE_IRQ_MCU_EN"),
       (0x3D0, "AFE_IRQ_MCU_DSP_EN"), (0x3D4, "AFE_IRQ_MCU_SCP_EN"), (0x3F4, "AFE_APLL2_TUNER_CFG"),
       (0x8CC, "AFE_MEMIF_CON0"), (0x900, "AFE_CONN0_1"), (0x904, "AFE_CONN1_1"),
       (0xDD0, "AFE_HD_ENGEN_ENABLE"), (0x1B00, "AFE_AGENT_ON")]
FM_AFE = [(0x000, "AUDIO_TOP_CON0"), (0x004, "AUDIO_TOP_CON1"), (0x010, "AFE_DAC_CON0"),
          (0x20C, "AFE_VUL2_CON0"), (0x210, "AFE_VUL2_BASE_MSB"), (0x214, "AFE_VUL2_BASE"),
          (0x218, "AFE_VUL2_CUR_MSB"), (0x21C, "AFE_VUL2_CUR"), (0x220, "AFE_VUL2_END_MSB"),
          (0x224, "AFE_VUL2_END"), (0x2E8, "AFE_IRQ_MCU_CON2"), (0x3A0, "AFE_IRQ_MCU_CON0"),
          (0x3A4, "AFE_IRQ_MCU_STATUS"), (0x3B4, "AFE_IRQ_MCU_EN"), (0x3D4, "AFE_IRQ_MCU_SCP_EN"),
          (0x60C, "AFE_IRQ_MCU_CNT14"), (0x980, "AFE_CONN32_1"), (0x984, "AFE_CONN33_1"),
          (0xC78, "AFE_CONNSYS_I2S_CON"), (0xC7C, "AFE_CONNSYS_I2S_MON")] + [
          (0xC80 + 4 * i, f"AFE_ASRC_2CH_CON{i}") for i in range(11)] + [(0x1B00, "AFE_AGENT_ON")]
FM_FLAGS = ["opened", "published", "running", "ASRC clock gate cleared by FM (restored at stop)",
            "pinned (VUL2 not proven stopped)", "notification refused (IRQ14 off)", "sealed"]
FM_STAGES = {0x30: "Ready", 0x31: "Ports", 0x32: "Clock", 0x33: "Memif", 0x34: "Connsys", 0x35: "Route",
             0x36: "Irq", 0x37: "Trigger", 0x38: "Stop", 0x39: "Run", 0x3A: "Interrupted"}
FM = ["Flags", "OpenStatus", "MsSinceRun", "Runs", "Stops", "StartFailures", "StopFailures", "Irq14",
      "PositionCalls", "LastPosition", "RingBytes", "PeriodBytes", "ErrorStage", "ErrorStatus",
      "ErrorLocation", "ErrorValue"]
AMP = [(0x00, "ID"), (0x01, "SYSST"), (0x02, "SYSINT"), (0x03, "SYSINTM"), (0x04, "SYSCTRL"),
       (0x05, "SYSCTRL2"), (0x06, "I2SCTRL1"), (0x07, "I2SCTRL2"), (0x08, "I2SCTRL3"),
       (0x13, "I2SCFG1"), (0x14, "DBGCTRL"), (0x20, "DACST"), (0x21, "VBAT"), (0x22, "TEMP"),
       (0x26, "I2SINT"), (0x28, "ANASTA1")]
SYSST_BITS = {0: "PLLS(locked)", 1: "OTHS(over-temp)", 3: "OCDS(over-current)", 4: "CLKS(clock stable)",
              5: "NOCLKS(no clock)", 8: "SWS(switching)", 9: "BSTS(boost done)",
              11: "BSTOCS(boost over-current)", 14: "UVLS"}

COUNTERS = ["StreamCreates", "StreamCreateFailures", "LastCreateStatus", "SetStateStop",
            "SetStateAcquire", "SetStatePause", "SetStateRun", "SetStateFailures", "Runs",
            "IsrCalls", "IsrDl1", "IsrUnclaimed", "NotifySubmitted", "NotifySuppressed",
            "ServiceForwarded", "ServiceSuppressed", "PositionCalls", "PositionFailures",
            "LastPosition", "CopyCalls", "CopyBytes", "SilenceCalls", "SilenceBytes", "IrqLastError"]
STREAM = ["Rate", "Channels", "Bits", "FormatSize", "AllocatedBytes", "RingBytes", "PeriodBytes",
          "PeriodFrames", "DmaBase", "NotificationMs", "State", "LastTransition", "LastTransitionStatus"]
AMP_INFO = ["ChipId", "ResetCode", "ResetValue", "ProfileCode", "ProfileWritten", "ProfileSkipped",
            "PowerCode", "PowerRegister", "PowerValue", "PowerUps"]


def decode(data):
    """Field dictionary of one record (raises ValueError if it is not one)."""
    if len(data) < 32:
        raise ValueError(f"{len(data)} bytes: too short for a record header")
    u32 = lambda o: struct.unpack_from("<I", data, o)[0]
    magic, version, size = u32(0), u32(4), u32(8)
    if magic != MAGIC:
        raise ValueError(f"magic {magic:#010x}, not MRDG")
    if SIZES.get(version) != size or len(data) < size:
        raise ValueError(f"version {version}, size {size:#x}, {len(data)} bytes: unknown layout")
    r = {"Magic": magic, "Version": version, "Size": size}
    for i, k in enumerate(["Sequence", "Reason", "Flags", "MsSinceRun", "MsSinceBoot"]):
        r[k] = u32(0x0C + 4 * i)
    for i, k in enumerate(COUNTERS):
        r[k] = u32(0x20 + 4 * i)
    for i, k in enumerate(STREAM):
        r[k] = u32(0x80 + 4 * i)
    for i, k in enumerate(["ErrorWhere", "ErrorStatus", "ErrorLocation", "ErrorValue",
                           "PlatformStatus", "PlatformCode", "PlatformLocation", "PlatformValue",
                           "AfeResetWrites", "AfeResetStatus", "AmpProfileState"]):
        r[k] = u32(0xB4 + 4 * i)
    r["Amp"] = []
    for c in range(2):
        v = struct.unpack_from("<10HI", data, 0xE0 + 24 * c)
        r["Amp"].append(dict(zip(AMP_INFO + ["PowerStatus"], v)))
    def afe(o):
        h = struct.unpack_from("<6I", data, o)
        return {"Status": h[0], "Ms": h[1], "Valid": h[2], "LaterCur": h[3], "LaterUs": h[4],
                "Value": list(struct.unpack_from("<32I", data, o + 24))}
    def amp(o):
        h = struct.unpack_from("<4I", data, o)
        return {"Status": h[0], "Ms": h[1], "Valid": h[2], "Reset": h[3],
                "Value": list(struct.unpack_from("<16H", data, o + 16))}
    r["AfeFound"], r["AfeRun"], r["AfeLatest"] = afe(0x110), afe(0x1A8), afe(0x240)
    r["AmpFound"] = [amp(0x2D8), amp(0x2D8 + 48)]
    r["AmpRun"] = [amp(0x338), amp(0x338 + 48)]
    r["AmpLatest"] = [amp(0x398), amp(0x398 + 48)]
    b = struct.unpack_from("<4I", data, 0x3F8)
    r["Buffer"] = {"Peak": b[0], "NonZero": b[1], "Bytes": b[2], "Ms": b[3]}
    r["StartMsSinceBoot"], r["StartsSinceLoad"] = u32(0x408), u32(0x40C)
    # Zero (reserved) in records from drivers without stream release.
    r["StreamReleases"], r["ReleaseState"] = u32(0x410), u32(0x414)
    if version >= 2:
        r["Fm"] = {k: u32(0x418 + 4 * i) for i, k in enumerate(FM)}
        r["FmRun"], r["FmLatest"] = afe(0x458), afe(0x4F0)
    return r


def st(v):
    return f"{v:#010x} {STATUS.get(v, '')}".rstrip()


def ms(v):
    return "-" if v == NO_TIME else f"{v} ms"


def where(r):
    w, s, loc, val = r["ErrorWhere"], r["ErrorStatus"], r["ErrorLocation"], r["ErrorValue"]
    if not w:
        return "none"
    if w & 0xF00 == 0x100:
        stage = w & 0xFF
        return (f"stage {stage} {STAGES[stage] if stage < len(STAGES) else '?'}: {st(s)}, "
                f"location {loc:#x}, value {val:#x}")
    if w == 0x200:
        name = lambda x: KSSTATE[x] if x < 4 else str(x)
        return f"SetState {name(loc)}->{name(val)}: {st(s)}"
    if w == 0x300:
        return f"NewStream (format size {loc}): {st(s)}"
    if w == 0x400:
        return f"stream release (pin closed in {KSSTATE[loc] if loc < 4 else loc}): {st(s)}"
    return f"where {w:#x}: {st(s)}, {loc:#x}, {val:#x}"


def afe_notes(v):
    """Plain readings of the documented bits (mt6789-reg.h)."""
    n = []
    top0, top1, dac, con3, agent = v[0], v[1], v[4], v[7], v[31]
    n.append(f"AFE clock {'gated' if top0 & 4 else 'on'}, APLL2 tuner {'gated' if top0 & (1 << 18) else 'on'}, "
             f"24M {'gated' if top0 & (1 << 9) else 'on'}; AFE_ON {dac & 1}; DL1_ON {(agent >> 4) & 1}")
    n.append(f"I2S3 EN {con3 & 1}, HD {(con3 >> 12) & 1}, BCLK SW CG(TOP_CON1 bit6) {(top1 >> 6) & 1}; "
             f"mixer DL1->I2S3 CH1 {(v[5] >> 5) & 1} CH2 {(v[6] >> 6) & 1}")
    base, cur, end = v[11], v[13], v[15]
    inside = base <= cur <= end if base and end else False
    n.append(f"DL1 base {v[10]:x}:{base:08x} cur {v[12]:x}:{cur:08x} end {v[14]:x}:{end:08x}"
             f"{' (cur inside ring)' if inside else ''}")
    n.append(f"IRQ0 on {v[21] & 1}, AP {v[23] & 1}, SCP {v[25] & 1}, DSP {v[24] & 1}, status {v[22]:#x}, "
             f"count {v[19]}, count mon {v[20]}")
    return n


def fm_notes(v):
    """Plain readings of the FM path's documented bits."""
    top1, dac, con0, base, cur, end = v[1], v[2], v[3], v[5], v[7], v[9]
    irq_con2, irq_on, status, ap, scp, count = v[10], v[11], v[12], v[13], v[14], v[15]
    i2s, asrc0, asrc5, agent = v[18], v[20], v[25], v[31]
    inside = base <= cur <= end if base and end else False
    return [f"ASRC clock {'gated' if top1 >> 12 & 1 else 'on'} (TOP_CON1 bit 12); AFE_ON {dac & 1}; "
            f"VUL2_ON {agent >> 19 & 1}; VUL2 mode {con0 >> 24 & 0xF}, mono {con0 >> 8 & 1}, HD {con0 & 3}",
            f"VUL2 base {v[4]:x}:{base:08x} cur {v[6]:x}:{cur:08x} end {v[8]:x}:{end:08x}"
            f"{' (cur inside ring)' if inside else ''}",
            f"IRQ14 on {irq_on >> 14 & 1}, AP {ap >> 14 & 1}, SCP {scp >> 14 & 1}, status {status >> 14 & 1}, "
            f"mode {irq_con2 >> 24 & 0xF}, count {count & 0x3FFFF}",
            f"CONNSYS I2S EN {i2s & 1}, mode {i2s >> 8 & 0xF}, ASRC bypass {i2s >> 6 & 1}; ASRC ASM_ON "
            f"{asrc0 & 1}, CALI_EN {asrc5 & 1}; UL3 <- CONNSYS I2S CH1 {v[16] >> 2 & 1} CH2 {v[17] >> 3 & 1}"]


def fm_where(f):
    stage, s = f["ErrorStage"], f["ErrorStatus"]
    if not stage:
        return "none"
    return (f"stage {stage:#x} {FM_STAGES.get(stage, '?')}: {st(s)}, "
            f"location {f['ErrorLocation']:#x}, value {f['ErrorValue']:#x}")


def snapshot(p, label, s, names, notes, cur):
    if not s["Status"] and not s["Valid"]:
        p(f"{label}: not taken")
        return
    p(f"{label}: {st(s['Status'])} at {ms(s['Ms'])}, valid {s['Valid']:#010x}"
      + (f", {cur} {s['LaterCur']:#010x} {s['LaterUs']} us later" if s["LaterUs"] else ""))
    if s["Valid"] == 0xFFFFFFFF:
        for line in notes(s["Value"]):
            p("   ", line)
    if s["Valid"]:
        p("   ", " ".join(f"{n}={s['Value'][i]:#x}" for i, (_, n) in enumerate(names) if s["Valid"] >> i & 1))


def amp_notes(v):
    sysst, ctl, ctl2 = v[1], v[4], v[5]
    bits = [name for bit, name in SYSST_BITS.items() if sysst >> bit & 1]
    att = ((ctl2 & 0x3FF) >> 6) * 48 + (ctl2 & 0x3F)
    return [f"SYSST {sysst:#06x} [{', '.join(bits) or 'none'}]; SYSINT {v[2]:#06x} (cleared by this read)",
            f"PWDN {ctl & 1}, AMPPD {(ctl >> 1) & 1}, HMUTE {(ctl >> 8) & 1}, ULS_HMUTE {(ctl >> 14) & 1}; "
            f"volume attenuation {att / 8:g} dB{' (mute)' if att >= 720 else ''}"]


def report(r, out):
    p = lambda *a: print(*a, file=out)
    reason = REASONS.get(r["Reason"], "?")
    p(f"MtkRenderDiag v{r['Version']}: record {r['Sequence']} ({reason}), "
      f"{ms(r['MsSinceRun'])} since RUN, {r['MsSinceBoot']} ms since boot")
    p("flags:", ", ".join(n for i, n in enumerate(FLAGS) if r["Flags"] >> i & 1) or "none")
    p(f"start: {r['StartMsSinceBoot']} ms after boot, start #{r['StartsSinceLoad']} of this driver image; "
      f"profile {'applied' if r['AmpProfileState'] == 0 else 'absent'}; I2S3 path reset wrote "
      f"{r['AfeResetWrites']} register(s), {st(r['AfeResetStatus'])}")
    code = r["PlatformCode"]
    p(f"platform: {st(r['PlatformStatus'])}, {PLATFORM[code] if code < len(PLATFORM) else code}"
      f" at region {r['PlatformLocation'] >> 16} +{r['PlatformLocation'] & 0xFFFF:#x} = {r['PlatformValue']:#x}")
    p(f"last error: {where(r)}")
    p(f"NewStream {r['StreamCreates']} (failed {r['StreamCreateFailures']}, last {st(r['LastCreateStatus'])}); "
      f"SetState STOP {r['SetStateStop']} ACQUIRE {r['SetStateAcquire']} PAUSE {r['SetStatePause']} "
      f"RUN {r['SetStateRun']} (failed {r['SetStateFailures']}); RUN reached {r['Runs']}")
    t = r["LastTransition"]
    name = lambda x: KSSTATE[x] if x < 4 else str(x)
    rs = r["ReleaseState"]
    p(f"streams released after their pin closed: {r['StreamReleases']}"
      + (f" (last left in {name(rs & 0xFF)}, {rs >> 8} failed attempt(s))" if r["StreamReleases"] or rs else ""))
    p(f"last transition {name(t & 0xFF)}->{name(t >> 8 & 0xFF)}: {st(r['LastTransitionStatus'])}; "
      f"state {name(r['State'])}")
    p(f"stream: {r['Rate']} Hz, {r['Channels']} ch, {r['Bits']} bit (format size {r['FormatSize']}); "
      f"ring {r['RingBytes']} of {r['AllocatedBytes']} B at {r['DmaBase']:#x}, period {r['PeriodBytes']} B "
      f"({r['PeriodFrames']} frames), notification {r['NotificationMs']} ms")
    p(f"ISR {r['IsrCalls']} (DL1 {r['IsrDl1']}, unclaimed {r['IsrUnclaimed']}, last error {st(r['IrqLastError'])}); "
      f"Notify {r['NotifySubmitted']} (paused {r['NotifySuppressed']}); service to PortCls "
      f"{r['ServiceForwarded']} (dropped {r['ServiceSuppressed']})")
    p(f"GetPosition {r['PositionCalls']} (failed {r['PositionFailures']}, last {r['LastPosition']}); "
      f"CopyTo {r['CopyCalls']} calls / {r['CopyBytes']} B; Silence {r['SilenceCalls']} calls / {r['SilenceBytes']} B")
    b = r["Buffer"]
    if b["Bytes"]:
        p(f"ring contents at {ms(b['Ms'])}: peak {b['Peak']}, {b['NonZero']} nonzero of {b['Bytes'] // 2} samples")
    code = lambda v: AW_CODES[v] if v < len(AW_CODES) else str(v)
    for c, a in enumerate(r["Amp"]):
        profile = ("not loaded (no aw882xx_acf.bin)" if r["AmpProfileState"] == 1 else
                   f"{code(a['ProfileCode'])} {a['ProfileWritten']} written {a['ProfileSkipped']} skipped")
        p(f"amp {c} (0x{0x34 + c:02x}): ID {a['ChipId']:#06x}; reset {code(a['ResetCode'])}"
          f" ({a['ResetValue']:#06x}); profile {profile}; power-up "
          f"{code(a['PowerCode'])} x{a['PowerUps']}"
          f" (reg {a['PowerRegister']:#04x} = {a['PowerValue']:#06x}, {st(a['PowerStatus'])})")
    for label in ("AfeFound", "AfeRun", "AfeLatest"):
        snapshot(p, label, r[label], AFE, afe_notes, "DL1_CUR")
    for label in ("AmpFound", "AmpRun", "AmpLatest"):
        for c, s in enumerate(r[label]):
            if not s["Status"] and not s["Valid"]:
                p(f"{label}[{c}]: not taken")
                continue
            extra = f", reset changed {s['Reset']:#06x}" if label == "AmpFound" else ""
            p(f"{label}[{c}]: {st(s['Status'])} at {ms(s['Ms'])}, valid {s['Valid']:#06x}{extra}")
            if (s["Valid"] & 0x36) == 0x36:  # SYSST, SYSINT, SYSCTRL, SYSCTRL2
                for line in amp_notes(s["Value"]):
                    p("   ", line)
            if s["Valid"]:
                p("   ", " ".join(f"{n}={s['Value'][i]:#06x}" for i, (_, n) in enumerate(AMP) if s["Valid"] >> i & 1))
    f = r.get("Fm")
    if f is None:
        return
    p("FM:", ", ".join(n for i, n in enumerate(FM_FLAGS) if f["Flags"] >> i & 1) or "not opened")
    p(f"FM open {st(f['OpenStatus'])}; RUN reached {f['Runs']}, stopped {f['Stops']}, start failures "
      f"{f['StartFailures']}, stop failures {f['StopFailures']}; {ms(f['MsSinceRun'])} since its RUN")
    p(f"FM IRQ14 {f['Irq14']}; GetPosition {f['PositionCalls']} (last {f['LastPosition']}); "
      f"ring {f['RingBytes']} B, period {f['PeriodBytes']} B")
    p(f"FM last error: {fm_where(f)}")
    for label in ("FmRun", "FmLatest"):
        snapshot(p, label, r[label], FM_AFE, fm_notes, "VUL2_CUR")


def parse_text(text):
    """Bytes from hex (plain, reg query, .reg hex:) or a decimal byte list."""
    tokens = text.split()
    if tokens and all(t.isdigit() and int(t) < 256 for t in tokens) and len(tokens) >= 32:
        return bytes(int(t) for t in tokens)
    # Only the value itself: "reg query" puts it on the REG_BINARY line, a
    # .reg export after "hex:" with backslash line continuations.
    if "REG_BINARY" in text:
        text = text.split("REG_BINARY", 1)[1].split("\n", 1)[0]
    elif "hex:" in text:
        text = re.sub(r"\\\r?\n", "", text.split("hex:", 1)[1]).split("\n", 1)[0]
    digits = re.sub(r"[^0-9A-Fa-f]", "", text.replace("0x", ""))
    if len(digits) % 2:
        raise ValueError("odd number of hex digits")
    return bytes.fromhex(digits)


def from_hive(path):
    """(label, bytes, other values) for each MtkRenderDiag in an offline SYSTEM hive."""
    try:
        from regipy.registry import RegistryHive
    except ImportError:
        sys.exit("--hive needs regipy (pip install regipy)")
    hive = RegistryHive(path)
    found = []
    for cs in hive.root.iter_subkeys():
        if not cs.name.lower().startswith("controlset"):
            continue
        # Report each ID separately when comparing pre-upgrade traces.
        for hid in ("HANA67AD", "HANA6793"):
            base = f"\\{cs.name}\\Enum\\ACPI\\{hid}"
            try:
                device = hive.get_key(base)
            except Exception:
                continue
            for instance in device.iter_subkeys():
                try:
                    key = hive.get_key(f"{base}\\{instance.name}\\Device Parameters")
                except Exception:
                    continue
                values = {v.name: v.value for v in key.iter_values(trim_values=False)}
                raw = values.pop("MtkRenderDiag", None)
                if raw is None:
                    found.append((f"{base}\\{instance.name}", None, values))
                    continue
                if isinstance(raw, str):
                    raw = bytes.fromhex(raw)
                elif isinstance(raw, list):
                    raw = bytes(raw)
                found.append((f"{base}\\{instance.name}", bytes(raw), values))
    return found


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", nargs="?", help="hex string, or a file holding it ('-' for stdin)")
    ap.add_argument("--hive", help="offline SYSTEM hive")
    ap.add_argument("--json", action="store_true", help="print decoded fields as JSON")
    a = ap.parse_args(argv)
    if bool(a.input) == bool(a.hive):
        ap.error("give either a hex input or --hive")
    if a.hive:
        records = from_hive(a.hive)
        if not records:
            sys.exit("no AFE Device Parameters key in this hive")
    else:
        if a.input == "-":
            text = sys.stdin.read()
        elif re.fullmatch(r"[0-9A-Fa-f\s]+", a.input) and len(a.input) >= 64:
            text = a.input
        else:
            with open(a.input, "rb") as f:
                raw = f.read()
            # regedit exports and PowerShell redirection write UTF-16.
            utf16 = raw[:2] in (b"\xff\xfe", b"\xfe\xff")
            text = raw.decode("utf-16" if utf16 else "utf-8", errors="replace")
        records = [("input", parse_text(text), {})]
    decoded = []
    for label, data, others in records:
        entry = {"key": label, "other_values": {k: v for k, v in others.items() if isinstance(v, int)}}
        if data is None:
            entry["error"] = "no MtkRenderDiag value"
        else:
            try:
                entry["record"] = decode(data)
            except ValueError as e:
                entry["error"] = str(e)
        decoded.append(entry)
    if a.json:
        json.dump(decoded if a.hive else decoded[0].get("record", decoded[0]), sys.stdout, indent=1)
        print()
        return 0 if all("record" in e for e in decoded) else 1
    for e in decoded:
        if a.hive:
            print(f"== {e['key']}")
            for k, v in sorted(e["other_values"].items()):
                print(f"   {k} = {v:#x}")
        if "record" in e:
            report(e["record"], sys.stdout)
        else:
            print("  ", e["error"])
    return 0 if all("record" in e for e in decoded) else 1


if __name__ == "__main__":
    sys.exit(main())
