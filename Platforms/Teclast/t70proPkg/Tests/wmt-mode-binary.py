# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the WMT power-on script against the shipped MT6789 ARM64 driver."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

from unicorn import UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_LR, UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_X0,
    UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X8,
)


def stock_sequence(stock, sha, module, isolated_module):
    name = "_wmt_soc_mode_ctrl"
    raw, sections, symbols, ranges, bases, uc, stub, external, address, _ = (
        isolated_module(stock, (name,)))
    assert hashlib.sha256(raw).hexdigest() == sha
    _, _, _, tables, section_data = module(stock)
    text_index, low, high = ranges[0]
    start, end = bases[text_index] + low, bases[text_index] + high
    scripts = {
        address(symbols["wmt_core_init_script"]): "script",
        address(symbols["wmt_core_ctrl"]): "control",
        address(symbols["osal_sleep_ms"]): "sleep",
        address(symbols["osal_warn_print"]): "log",
        address(symbols["osal_err_print"]): "log",
    }
    scripts.update({pointer: key for key, pointer in external.items()})
    stop, stack = stub + 0xf000, 0x40000000
    uc.mem_map(stack, 0x10000)
    tape = []
    # Script descriptors use absolute command and response pointers in .data.
    # Apply only the six relocations required by this selected function.
    data_index = symbols["wmt_ic_ops_soc"][1]
    index, = (i for i, s in enumerate(sections) if s[1] == 4 and s[7] == data_index)
    offsets = {0x15a0, 0x15b0, 0x15d8, 0x15e8, 0x1610, 0x1620}
    for off, info, add in struct.iter_unpack("<QQq", section_data(index)):
        if off in offsets:
            assert (info & 0xffffffff) == 257
            target = address(tables[sections[index][6]][info >> 32]) + add
            uc.mem_write(bases[data_index] + off, struct.pack("<Q", target))
            offsets.remove(off)
    assert not offsets

    def hook(u, pc, _size, _context):
        service = scripts.get(pc)
        if service is None:
            assert start <= pc < end, hex(pc)
            if struct.unpack("<I", u.mem_read(pc, 4))[0] == 0xd5384108:
                u.reg_write(UC_ARM64_REG_X8, stack)
                u.reg_write(UC_ARM64_REG_PC, pc+4)
            return
        a, b, c = (u.reg_read(reg) for reg in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2))
        if service == "script":
            assert b == 1
            command, tx_bytes, response, rx_bytes = struct.unpack("<4Q", u.mem_read(a, 32))
            assert 4 <= tx_bytes <= 10 and 4 <= rx_bytes <= 10
            tape.append(("wmt", u.mem_read(command, tx_bytes).hex(), u.mem_read(response, rx_bytes).hex()))
        elif service == "control":
            assert a == 5
            parameter = struct.unpack("<Q", u.mem_read(b, 8))[0]
            value = struct.unpack("<Q", u.mem_read(c, 8))[0]
            tape.append(("stp", parameter, value))
        elif service == "sleep":
            tape.append(("sleep_ms", a))
        else:
            assert service == "log", service
        u.reg_write(UC_ARM64_REG_X0, 0)
        u.reg_write(UC_ARM64_REG_PC, u.reg_read(UC_ARM64_REG_LR))

    uc.hook_add(UC_HOOK_CODE, hook)
    uc.reg_write(UC_ARM64_REG_SP, stack+0xfff0)
    uc.reg_write(UC_ARM64_REG_LR, stop)
    uc.emu_start(start, stop, count=3000)
    assert uc.reg_read(UC_ARM64_REG_PC) == stop and uc.reg_read(UC_ARM64_REG_X0) == 0
    assert tape == [
        ("wmt", "0104010004", "02040600000411000000"),
        ("wmt", "0104050003db0e6801", "020402000003"),
        ("stp", 2, 4), ("stp", 0, 1), ("sleep_ms", 10),
        ("wmt", "0104010004", "020406000004db0e6801"),
    ], tape
    return {"stock_sha256": sha, "function_offset": low, "sequence": tape}


def symbol_reader(module, stock):
    _, _, symbols, _, section_data = module(stock)

    def read(name):
        _, section, offset, size = symbols[name]
        return bytearray(section_data(section)[offset:offset + size])
    return read


def stock_script(read, config):
    """The script tables of the shipped wmt_drv.ko, filled as its code does."""
    chip = read("WMT_SET_CHIP_ID_CMD")
    chip[5:7] = (0x6789).to_bytes(2, "little")  # PLATFORM_SOC_CHIP
    tssi = read("WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD")
    tssi[4:8] = bytes((0x10, int(config["bt_tssi_from_wifi"]),
                       *int(config["bt_tssi_target"]).to_bytes(2, "little")))
    antenna = read("WMT_WIFI_ANT_SWAP_CMD")
    assert config["wifi_ant_swap_mode"] == "1"
    antenna[6:8] = bytes((int(config["wifi_main_ant_polarity"]),
                          int(config["wifi_ant_swap_ant_sel_gpio"])))
    coex = []
    for name, opcode in (("BT_CTRL", 0x1e), ("ADDJUST_OPP_TIME_RATIO", 0x1f),
                         ("ADDJUST_BLE_SCAN_TIME_RATIO", 0x20)):
        command = read(f"WMT_COEX_CONFIG_{name}_CMD")
        command[4] = opcode  # OPT_COEX_CONFIG_ADJUST_NEW_FLAG
        coex.append((command, read("WMT_COEX_SPLIT_MODE_EVT")))
    utc = read("WMT_UTC_SYNC_CMD")
    utc[5:] = struct.pack("<II", 155772009, 234567)  # the fixture's clock
    blank = read("WMT_BLANK_STATUS_CMD")
    blank[5] = 1
    # Its event is only logged, so the module has no WMT_BLANK_STATUS_EVT.
    # CFG_WMT_FILTER_MODE_SETTING is off, so it has no LTE coex command.
    for absent in ("WMT_BLANK_STATUS_EVT", "WMT_COEX_IS_LTE_PROJ_CMD"):
        try:
            read(absent)
        except KeyError:
            continue
        raise AssertionError(absent)
    script = [
        (read("WMT_QUERY_STP_CMD"), read("WMT_QUERY_STP_EVT_DEFAULT")),
        (read("WMT_SET_STP_CMD"), read("WMT_SET_STP_EVT")),
        (read("WMT_QUERY_STP_CMD"), read("WMT_QUERY_STP_EVT")),
        (chip, read("WMT_SET_CHIP_ID_EVT")),
        (read("WMT_QUERY_A_DIE_CMD"), read("WMT_QUERY_A_DIE_EVT")),
        (tssi, read("WMT_BT_TSSI_FROM_WIFI_EVENT")),
        (antenna, read("WMT_WIFI_ANT_SWAP_EVT")),
        (read("WMT_CORE_START_RF_CALIBRATION_CMD"), read("WMT_CORE_START_RF_CALIBRATION_EVT")),
        *coex,
        (read("WMT_STRAP_CONF_CMD_FM_COMM"), read("WMT_STRAP_CONF_EVT")),
        (utc, read("WMT_UTC_SYNC_EVT")),
        (blank, bytes.fromhex("02f002000300")),
    ]
    return [(command.hex(), event.hex()) for command, event in script]


def verify(root, out, stock, sha, module, isolate, arm64_test):
    assert not out.exists(), "Use a new output directory"
    silicon = root / "Silicon/MediaTek/MediaTekPkg"
    include = silicon / "Include"
    sources = [silicon / "Library/MtkStpCoreLib" / (name+".c")
               for name in ("MtkStpCore", "MtkStpFull", "MtkWmtMode")]
    fixture = Path(__file__).with_name("MtkWmtModeTest.c")
    inputs = [*sources, fixture, Path(__file__), Path(__file__).with_name("verify-stp-binary.py")]
    inputs += [include / "Library" / (source.stem+".h") for source in sources]

    def hashes():
        return {str(path.relative_to(root)): hashlib.sha256(path.read_bytes()).hexdigest() for path in inputs}

    before = hashes()
    evidence = stock_sequence(stock, sha, module, isolate)
    # The shipped consys_get_options body selects the branches of
    # mtk_wcn_soc_sw_init, and the shipped WMT_SOC.cfg fills their commands.
    _, _, _, ranges, bases, uc, stub, _, _, _ = isolate(stock, ("consys_get_options",))
    section, low, high = ranges[0]
    start, end = bases[section] + low, bases[section] + high
    stop, stack = stub + 0xf000, 0x40000000
    uc.mem_map(stack, 0x10000)
    uc.reg_write(UC_ARM64_REG_SP, stack + 0xfff0)
    uc.reg_write(UC_ARM64_REG_LR, stop)
    uc.emu_start(start, stop, count=100)
    assert uc.reg_read(UC_ARM64_REG_PC) == stop
    options = uc.reg_read(UC_ARM64_REG_X0)
    # OPT_ bits of mtk_wcn_consys_hw.h: QUERY_ADIE, WIFI_LTE_COEX,
    # BT_TSSI_FROM_WIFI_CONFIG_NEW_OPID, COEX_CONFIG_ADJUST and its NEW_FLAG,
    # WIFI_LTE_COEX_TABLE_3, NORMAL_PATCH_DWN_3, PATCH_CHECKSUM,
    # DISABLE_ROM_PATCH_DWN and no other step.
    assert options == sum(1 << bit for bit in (3, 5, 7, 10, 11, 19, 24, 25, 26)), hex(options)
    evidence["platform_options"] = {"value": hex(options), "function_bytes": end - start}
    config = dict(line.split("=", 1) for line in
                  (stock.parents[1] / "vendor_a_firmware/WMT_SOC.cfg").read_text().split()
                  if "=" in line)
    assert not [key for key in config if key.startswith(("coex_config_", "coex_wmt_filter"))]
    evidence["script"] = stock_script(symbol_reader(module, stock), config)
    script = re.findall(r'^  \{MtkWmtMode\w+, "([0-9a-f]+)", "([0-9a-f]+)",', fixture.read_text(), re.M)
    assert script == evidence["script"], (script, evidence["script"])
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-I", include]
    with tempfile.TemporaryDirectory(prefix="t70-wmt-mode-") as directory:
        stage = Path(directory)
        native, image = stage / "native", stage / "WmtModeTest.exe"
        subprocess.run([os.environ.get("CC", "cc"), *flags, "-O1", "-g",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-DSTP_TEST_NATIVE", *sources, fixture, "-o", native], check=True)
        subprocess.run([native], check=True)
        objects = []
        for source in [*sources, fixture]:
            obj = stage / (source.stem+".obj")
            subprocess.run(["clang", *flags, "--target=arm64-pc-windows-msvc", "-O2",
                            "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                            "-fstack-usage", "-c", source, "-o", obj], check=True)
            objects.append(obj)
        for entry in (stage/"MtkWmtMode.su").read_text().splitlines():
            _, stack, storage = entry.rsplit("\t", 2)
            assert storage == "static" and int(stack) <= 256, entry
        subprocess.run(["lld-link", "/nologo", "/machine:arm64", "/entry:TestMain",
                        "/subsystem:native", "/nodefaultlib", "/noimplib",
                        "/export:T70WmtModeAssertions,DATA", f"/out:{image}", *objects], check=True)
        arm = arm64_test(image, "T70WmtModeAssertions", 7000)
        assert hashes() == before
        out.mkdir(parents=True, exist_ok=False)
        shutil.copyfile(image, out/image.name)
        (out/"verification.json").write_text(json.dumps(
            {"original": evidence, "arm64": arm, "inputs": before,
             "pe_sha256": hashlib.sha256(image.read_bytes()).hexdigest()}, indent=2)+"\n")
        print(f"WMT power-on matched the ARM64 stock scripts and passed {arm['assertions']} ARM64 checks: {out}")
