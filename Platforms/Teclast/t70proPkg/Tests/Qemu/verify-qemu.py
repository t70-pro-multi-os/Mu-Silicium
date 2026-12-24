#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Execute the unchanged T70Pro image on QEMU TCG, with explicit board fixtures."""
from pathlib import Path
import argparse,hashlib,json,re,socket,struct,subprocess,time,runpy,tempfile

class Remote:
    def __init__(self,path):
        self.s=socket.socket(socket.AF_UNIX);self.s.connect(str(path));self.s.settimeout(5)
    def receive(self):
        while True:
            c=self.s.recv(1)
            if not c:raise EOFError("QEMU GDB socket closed")
            if c==b"$":break
        data=bytearray()
        while True:
            c=self.s.recv(1)
            if not c:raise EOFError()
            if c==b"#":break
            data+=c
        checksum=self.s.recv(2);assert int(checksum,16)==sum(data)%256
        self.s.sendall(b"+")
        out=bytearray();i=0
        while i<len(data):
            c=data[i];i+=1
            if c==125:c=data[i]^32;i+=1
            elif c==42:
                out+=out[-1:]*(data[i]-29);i+=1;continue
            out.append(c)
        return out.decode()
    def send(self,text,wait=True):
        b=text.encode();self.s.sendall(b"$"+b+b"#"+f"{sum(b)%256:02x}".encode())
        if wait:return self.receive()
    def regs(self):
        b=bytes.fromhex(self.send("g"));return dict(x0=struct.unpack_from("<Q",b,0)[0],sp=struct.unpack_from("<Q",b,31*8)[0],pc=struct.unpack_from("<Q",b,32*8)[0],cpsr=struct.unpack_from("<I",b,33*8)[0])
    def setreg(self,index,value,n=8):
        assert self.send(f"P{index:x}="+value.to_bytes(n,"little").hex())=="OK"
    def memory(self,address,n):
        out=bytearray()
        while n:
            size=min(n,2048);s=self.send(f"m{address:x},{size:x}")
            assert not s.startswith("E"),s
            out+=bytes.fromhex(s);address+=size;n-=size
        return bytes(out)
    def resume_for(self,seconds):
        self.send("c",False);time.sleep(seconds);self.s.sendall(b"\x03")
        return self.receive()
    def breakpoint(self,address,enabled=True):
        assert self.send(f"{'Z' if enabled else 'z'}1,{address:x},4")=="OK"
    def run_to_break(self,timeout=30):
        self.s.settimeout(timeout);self.send("c",False)
        try:return self.receive()
        except TimeoutError:
            self.s.sendall(b"\x03");self.s.settimeout(5);self.receive()
            raise TimeoutError(f"QEMU breakpoint deadline; stopped at {self.regs()}")
        finally:self.s.settimeout(5)

class Monitor:
    def __init__(self,path):
        self.s=socket.socket(socket.AF_UNIX);self.s.connect(str(path));self.s.settimeout(5);self.f=self.s.makefile("rwb")
        self.read();self.command("qmp_capabilities")
    def read(self):
        while True:
            line=self.f.readline()
            if not line:raise EOFError()
            d=json.loads(line)
            if "event" not in d:return d
    def command(self,name,**args):
        self.f.write((json.dumps(dict(execute=name,arguments=args))+"\n").encode());self.f.flush()
        d=self.read();assert "error" not in d,d
        return d.get("return")
    def hmp(self,text):return self.command("human-monitor-command",**{"command-line":text})

def file_sha256(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f,"sha256").hexdigest()

def probe_mode(args):
    if args.ufs:
        return "ufs"
    if args.sd:
        return "sd"
    if args.ufs_no_lu:
        return "ufs-no-lu"
    return args.usb

def seed_virtual_pmic(remote, words):
    """Seed PMIC register words in the stopped QEMU WACS model."""
    command, write_data, status = 0x10026880, 0x10026884, 0x100268A8
    state, = struct.unpack("<I", remote.memory(status, 4))
    assert (state >> 1) & 7 == 0, "QEMU PMIC fixture update needs idle WACS"
    previous = remote.memory(write_data, 4)

    def write(address, value):
        data = struct.pack("<I", value)
        assert remote.send(f"M{address:x},4:{data.hex()}") == "OK"

    for register, value in words:
        write(write_data, value)
        write(command, 0x20000000 | register)
    assert remote.send(f"M{write_data:x},4:{previous.hex()}") == "OK"


def set_virtual_battery(remote, millivolts):
    raw = (millivolts * 32768 + 5399) // 5400
    # Default die trim with a chip sample of 1600 makes the gain correction
    # zero. The synthetic battery sample then follows raw*5400/32768 exactly.
    seed_virtual_pmic(remote, ((0x1090, 0x8000 | 1600), (0x1088, 0x8000 | raw)))
    return raw


def usb_power_hold_stats(remote):
    i2c, writes, nacks, bad = struct.unpack("<4I", remote.memory(0x1101af00, 16))
    assert i2c > 0 and writes == 0 and nacks == 0 and bad == 0, (i2c, writes, nacks, bad)
    return dict(i2c_transactions=i2c, charger_tcpc_writes=writes,
                i2c_nacks=nacks, bad_control_widths=bad)


CHARGE_INPUT_FIXTURE = 0x1101AF94
CHARGE_CONTROL_FIXTURE = 0x1101AF98
EXTERNAL_SINK_FIXTURE = 0x1101AF9C
BDS_PROGRESS_STAGE = 0x43F7F810
WEAK_INPUT_HOLD_SECONDS = 12
# The held production loop reads REG0B every 500 ms. Twenty-one more polls
# prove the guest ran in the hold beyond the 10-second unplug deadline.
WEAK_INPUT_MIN_EXTRA_POLLS = 21


def set_charger_fixture(remote, address, value):
    data = struct.pack("<I", value).hex()
    assert remote.send(f"M{address:x},4:{data}") == "OK"


def weak_input_snapshot(remote):
    status, reads = struct.unpack("<2I", remote.memory(CHARGE_INPUT_FIXTURE, 8))
    tcpc, sc03, present_reads, boost_writes = struct.unpack(
        "<4I", remote.memory(EXTERNAL_SINK_FIXTURE, 16))
    stage, = struct.unpack("<I", remote.memory(BDS_PROGRESS_STAGE, 4))
    return dict(bds_stage=stage, sc8989x_reg0b=status, sc8989x_reg0b_reads=reads,
                sc8989x_reg03=sc03, sc8989x_boost_on_writes=boost_writes,
                tcpc_power=tcpc & 0xff, tcpc_cc=(tcpc >> 8) & 0xff,
                tcpc_role=(tcpc >> 16) & 0xff, tcpc_vendor97=tcpc >> 24,
                tcpc_vbus_present_reads=present_reads)


def verify_external_sink(sample, role, status):
    assert (sample["sc8989x_reg0b"], sample["tcpc_power"], sample["tcpc_cc"],
            sample["tcpc_role"], sample["tcpc_vendor97"]) == (status, 0x0c, 0x11, role, 0), sample
    assert not (sample["sc8989x_reg03"] & 0x20) and not sample["sc8989x_boost_on_writes"], sample


def exercise_weak_input_hold(remote, evidence):
    role = evidence["role_control"]
    for _ in range(20):
        remote.resume_for(1)
        start = weak_input_snapshot(remote)
        assert start["bds_stage"] <= 1, ("BDS admitted boot before qualification", start)
        if start["bds_stage"] == 1 and start["sc8989x_reg0b_reads"]:
            break
    else:
        raise AssertionError(("BDS did not enter the weak-input hold", start))
    verify_external_sink(start, role, 0)
    evidence["hold_start"] = start
    begin = time.monotonic()
    remote.resume_for(WEAK_INPUT_HOLD_SECONDS)
    held = weak_input_snapshot(remote)
    extra_reads = held["sc8989x_reg0b_reads"] - start["sc8989x_reg0b_reads"]
    evidence.update(hold_end=held, hold_elapsed_seconds=round(time.monotonic()-begin, 3),
                    hold_additional_charger_polls=extra_reads)
    assert held["bds_stage"] == 1 and extra_reads >= WEAK_INPUT_MIN_EXTRA_POLLS, (
        "Weak input was not held past the unplug deadline", evidence)
    assert held["tcpc_vbus_present_reads"] > start["tcpc_vbus_present_reads"], held
    verify_external_sink(held, role, 0)
    evidence["weak_input_bus"] = usb_power_hold_stats(remote)

    if "unavailable_adc_sample" in evidence:
        # SC89890H REG0B presents power good and DCP in all three states.
        # With the PMIC ADC unavailable, none should admit boot.
        evidence["adapter_only_hold"] = {}
        for phase, status in (("idle", 0x64), ("trickle", 0x6c), ("fast_vsys_min", 0x75)):
            set_charger_fixture(remote, CHARGE_INPUT_FIXTURE, status)
            remote.resume_for(2)
            sample = weak_input_snapshot(remote)
            verify_external_sink(sample, role, status)
            assert sample["bds_stage"] == 1 and (
                sample["sc8989x_reg0b_reads"] >= held["sc8989x_reg0b_reads"] + 2
            ), (phase, held, sample)
            evidence["adapter_only_hold"][phase] = sample
            held = sample
        # Fast charge with PG and VSYS_STAT clear still cannot admit boot when
        # REG03 sets SYS_MIN below 3.5 V, disables charging, or enables boost.
        set_charger_fixture(remote, CHARGE_INPUT_FIXTURE, 0x74)
        for phase, reg03 in (("low_sys_min", 0x18), ("charge_disabled", 0x0a), ("boost_enabled", 0x3a)):
            set_charger_fixture(remote, CHARGE_CONTROL_FIXTURE, reg03)
            remote.resume_for(2)
            sample = weak_input_snapshot(remote)
            assert (sample["sc8989x_reg0b"], sample["sc8989x_reg03"],
                    sample["tcpc_power"], sample["tcpc_cc"],
                    sample["tcpc_role"], sample["tcpc_vendor97"]) == (
                0x74, reg03, 0x0c, 0x11, role, 0), (phase, sample)
            assert not sample["sc8989x_boost_on_writes"], (phase, sample)
            assert sample["bds_stage"] == 1 and (
                sample["sc8989x_reg0b_reads"] >= held["sc8989x_reg0b_reads"] + 2
            ), (phase, held, sample)
            evidence["adapter_only_hold"][phase] = sample
            held = sample
        set_charger_fixture(remote, CHARGE_CONTROL_FIXTURE, 0x1a)
        evidence["adapter_only_hold_bus"] = usb_power_hold_stats(remote)
        set_charger_fixture(remote, CHARGE_INPUT_FIXTURE, 0)

        # Observe a known-low sample before enabling the fast-charge fixture.
        evidence["held_adc_sample"] = set_virtual_battery(remote, evidence["held_at_mv"])
        remote.resume_for(1)
        low = weak_input_snapshot(remote)
        verify_external_sink(low, role, 0)
        assert low["bds_stage"] == 1 and (
            low["sc8989x_reg0b_reads"] > held["sc8989x_reg0b_reads"]), low
        evidence["unqualified_low_battery"] = low
        held = low

    # Qualifying VBUS alone cannot admit a low battery. Observe a new SC
    # sample while the PMIC still supplies the same low-voltage reading.
    set_charger_fixture(remote, CHARGE_INPUT_FIXTURE, 0x74)
    remote.resume_for(1)
    qualified = weak_input_snapshot(remote)
    evidence["qualified_low_battery"] = qualified
    verify_external_sink(qualified, role, 0x74)
    assert qualified["bds_stage"] == 1 and (
        qualified["sc8989x_reg0b_reads"] > held["sc8989x_reg0b_reads"]), qualified
    evidence["qualified_low_battery_bus"] = usb_power_hold_stats(remote)
    evidence["recovery_adc_sample"] = set_virtual_battery(remote, evidence["recovery_mv"])


def main():
    ap=argparse.ArgumentParser();ap.add_argument("--output",type=Path,required=True);ap.add_argument("--seconds",type=int,default=12);ap.add_argument("--el",type=int,choices=[1,2],default=2)
    ap.add_argument("--production",action="store_true",help="test the installed BootShim, not the RAM-trial menu")
    ap.add_argument("--build-dir",type=Path,help="firmware build directory containing T70Pro-UEFI-Trial.Image")
    ap.add_argument("--qemu",type=Path,help="use a separately built T70 test-board binary")
    ap.add_argument("--stock-dtb",type=Path,help="stock effective DTB used by the board fixtures")
    ap.add_argument("--usb",choices=["none","keyboard","storage","hub"],default="none")
    ap.add_argument("--usb-power-path",choices=["typec-source","id-low-hub","typec-only","board-retained-source"],default="board-retained-source",help="default: actual readiness producer over retained-register fixtures; other paths explicitly inject readiness")
    ap.add_argument("--usb-board-active",action="store_true",help="negative case: hold USB interrupt enables set across takeover attempts and require host rejection")
    ap.add_argument("--usb-board-cold-attach",action="store_true",help="explicit HUSB311/SC8989x cold-attach register fixture; guest must clear the TCPC event and establish source power")
    ap.add_argument("--usb-exit",choices=["ready","id-changed"],
                    help="exit Boot Services after USB boot and verify the OS handoff record")
    ap.add_argument("--sd",action="store_true")
    ap.add_argument("--sd-write-test", action="store_true",
                    help="exercise the T70_WINDOWS_SD firmware on a disposable SD/SDHC image")
    ap.add_argument("--conn-board",action="store_true",help="expose the opt-in physical-address CONN/BTIF control fixture; does not emulate RF")
    ap.add_argument("--lk-boot-mode",type=int,choices=[0,2,8,9],help="add LK\'s /chosen atag,boot. Modes 8 and 9 hold BDS in power-off charging")
    ap.add_argument("--charging-input-fixture",action="store_true",
                    help="simulate an attached adapter with SC8989x power-good and fast-charge status")
    ap.add_argument("--weak-charging-input", nargs="?", const="fixed", choices=["fixed", "drp"],
                    help="test low-battery boot with unqualified SC8989x and live Type-C sink VBUS; "
                         "then qualify the charger and recover the battery")
    ap.add_argument("--initial-adc-unavailable", action="store_true",
                    help="keep the ADC unavailable throughout the weak-input hold before supplying the low voltage")
    ap.add_argument("--rtc-calendar",action="store_true",
                    help="exercise the RTC PRM, UEFI clock and wake alarm after USB ExitBootServices")
    ap.add_argument("--battery-trip",action="store_true",
                    help="exercise the CAR comparator with a QEMU board that models the BAT1 registers")
    ap.add_argument("--low-battery-recovery",action="store_true",
                    help="normal or recovery boot with a synthetic 3350 mV PMIC sample, followed by recovery to 3650 mV")
    ap.add_argument("--ufs",action="store_true",help="execute the production LU2 path against QEMU UFS; inherited-power fixture")
    ap.add_argument("--ufs-boot-lus",action="store_true",help="add two synthetic read-only 4 MiB boot LUs at 0/1 alongside the main LU2")
    ap.add_argument("--ufs-no-lu",action="store_true",help="expose an empty UFS host and verify it publishes no disk")
    ap.add_argument("--sdhc",action="store_true",help="use a sparse 4 GiB SDHC card with a last-sector fixture")
    ap.add_argument("--devinfo-fixture",choices=["absent","valid","malformed"],default="absent",
                    help="test DevinfoAcpiDxe with a synthetic LK property or no property")
    args=ap.parse_args()
    if args.production and (args.usb != "none" or args.ufs or args.ufs_no_lu or args.rtc_calendar):
        ap.error("production verification currently supports the no-media and SD routes")
    weak_input = args.weak_charging_input is not None
    if args.initial_adc_unavailable and not weak_input:
        ap.error("--initial-adc-unavailable requires --weak-charging-input")
    if weak_input and (args.lk_boot_mode not in (0, 2) or args.usb != "none" or
                       args.usb_board_active or args.usb_board_cold_attach or
                       args.usb_power_path != "board-retained-source" or
                       args.charging_input_fixture or args.low_battery_recovery):
        ap.error("--weak-charging-input requires LK mode 0 or 2 and uses its own USB board fixture")
    board_usb=weak_input or (args.usb!="none" and args.usb_power_path=="board-retained-source")
    cold_board=weak_input or args.usb_board_cold_attach
    if args.low_battery_recovery:
        assert args.lk_boot_mode in (0, 2) and board_usb and not args.usb_board_active, (
            "low battery recovery requires LK normal or recovery boot and the production USB board fixture")
    if args.usb_board_active:
        assert board_usb
    if args.usb_board_cold_attach:
        assert board_usb and not args.usb_board_active, "cold attach requires the production USB board path without active-controller rejection"
    if args.charging_input_fixture:
        assert args.usb_board_cold_attach and args.lk_boot_mode in (8, 9), (
            "charging input requires the cold board fixture and LK charging mode 8 or 9")
    if args.usb_exit:
        assert args.usb == "hub" and board_usb and not args.usb_board_active
    if args.rtc_calendar:
        assert args.usb_exit == "ready", "the RTC calendar probe uses the ready USB ExitBootServices path"
    if args.battery_trip:
        assert args.rtc_calendar, "the battery trip probe uses the RTC PRM parameter buffer after ExitBootServices"
    if args.usb_exit == "id-changed":
        assert not args.usb_board_cold_attach, "the ID change test starts on the retained low-ID route"
    args.sd=args.sd or args.sdhc
    if args.sd_write_test and not args.sd:
        ap.error("--sd-write-test requires the virtual --sd or --sdhc card")
    assert not args.ufs_boot_lus or args.ufs, "Synthetic boot LUs require the populated --ufs main LU2"
    assert not (args.ufs and args.ufs_no_lu), "Choose either a populated UFS LU or an unbound UFS host"
    ufs_host = args.ufs or args.ufs_no_lu
    assert sum((args.sd,args.ufs,args.usb in ("storage","hub")))<=1,"Use one populated storage medium in a run"
    k=Path(__file__).resolve().parents[2];m=k.parents[2];p=m.parent
    stock_dtb=(args.stock_dtb or p/"analysis/stock-fdt/effective.dtb").resolve()
    b=args.build_dir.resolve() if args.build_dir else m/"Build/t70proPkg/RELEASE_CLANGPDB"
    out=args.output
    if (out/"execution.json").exists():raise SystemExit("Use a new output directory; prior evidence is immutable.")
    out.mkdir(parents=True,exist_ok=True)
    qemu=args.qemu.resolve() if args.qemu else p/"tools/t70-qemu/build/qemu-system-aarch64"
    image=b/("T70Pro-UEFI.Image" if args.production else "T70Pro-UEFI-Trial.Image")
    v=runpy.run_path(str(k/"verify-boot.py"))
    tree=v["runtime_fdt_fixture"](simple=True,console=True,ccci_base=0x4f000100)
    if ufs_host:
        from ufs_fixture import runtime_tree
        tree,ufs_fixture=runtime_tree(tree,k,p,stock_dtb=stock_dtb)
    if board_usb:
        from usb_board_fixture import runtime_tree
        tree, usb_board_fixture = runtime_tree(tree,k,p,cold_attach=cold_board,
                                              stock_dtb=stock_dtb)
    # Reserve probe scratch as normal mapped RAM, not allocatable DXE heap.
    hdr=list(struct.unpack(">10I",tree[:40]));at=hdr[2]
    tree=tree[:at-16]+struct.pack(">QQ",0x40100000,0x100000)+tree[at-16:]
    hdr[1]+=16;hdr[2]+=16;hdr[3]+=16
    tree=struct.pack(">10I",*hdr)+tree[40:]
    dtb=out/"explicit-runtime-fixture.dtb";dtb.write_bytes(tree)
    if args.rtc_calendar:
        from rtc_fixture import add_rtc_nodes
        add_rtc_nodes(dtb, stock_dtb)
    if args.devinfo_fixture != "absent":
        from firmware_probe import synthetic_devinfo
        tag=synthetic_devinfo(args.devinfo_fixture == "malformed")
        subprocess.run(["fdtput","-t","bx",str(dtb),"/chosen","atag,devinfo",*[f"{x:02x}" for x in tag]],check=True)
    if args.lk_boot_mode is not None:
        # Stock G100 LK: { size 16, tag 0x41000802, mode, 2 }, little-endian words.
        tag=struct.pack("<4I",16,0x41000802,args.lk_boot_mode,2)
        subprocess.run(["fdtput","-t","bx",str(dtb),"/chosen","atag,boot",*[f"{x:02x}" for x in tag]],check=True)
    tags=out/"lk-ccci-tags.bin"
    tags.write_bytes(v["runtime_ccci_tags"](0x4e000000,0x100000))
    sec={n:int(a,16) for a,n in re.findall(r"^([0-9a-fA-F]{8,16})\s+00000000\s+0\s+(\S+)\s*$",(b/"AARCH64/SiliciumPkg/Sec/Sec/DEBUG/Sec.dll.map").read_text(),re.M)}
    socket_dir=tempfile.TemporaryDirectory(prefix="run-",dir=p/"tools/t70-qemu")
    gdb=Path(socket_dir.name)/"gdb.sock";qmp=Path(socket_dir.name)/"qmp.sock"
    machine="t70-test"
    if args.sd:
        # The UHS card model samples VMC at CMD11. Connect the PMIC model
        # so the card sees the same 1.8 V switch and power cycles as MSDC1.
        options = subprocess.check_output([qemu, "-machine", "t70-test,help"], text=True)
        if "platform-board" in options:
            machine += ",platform-board=on"
        elif args.sd_write_test:
            ap.error("prepare-qemu.py must build the SD and PMIC models for --sd-write-test")
    if args.conn_board:machine+=",conn-board=on"
    if ufs_host:machine+=",ufs=on"
    if board_usb:machine+=",usb-board=on,usb-board-active="+("on" if args.usb_board_active else "off")
    if cold_board:machine+=",usb-board-cold-attach=on"
    cmd=[str(qemu),"-M",machine,"-accel","tcg,thread=single","-cpu","cortex-a76","-m","256M","-display","none","-nodefaults","-S","-gdb",f"unix:{gdb},server=on,wait=off","-qmp",f"unix:{qmp},server=on,wait=off","-device",f"loader,file={image},addr=0x40000000,force-raw=on,cpu-num=0","-device",f"loader,file={dtb},addr=0x47c80000,force-raw=on"]
    cmd+=["-device",f"loader,file={tags},addr=0x4f000100,force-raw=on"]
    if args.usb=="keyboard":cmd+=["-device","usb-kbd,id=kbd,bus=usb-bus.0,port=1"]
    if args.usb in ("storage","hub"):
        from media_fixture import make_media
        media=out/"test-usb-fat.img";media_metadata=make_media(b/"AARCH64/Shell.efi",media)
        cmd+=["-blockdev",json.dumps({"driver":"file","node-name":"stick-file","filename":str(media),"read-only":True}),
              "-blockdev",json.dumps({"driver":"raw","node-name":"stick","file":"stick-file","read-only":True}),
              "-trace",f"enable=usb_msd*,file={out}/usb-storage.trace"]
        if args.usb=="hub":
            cmd+=["-device","usb-hub,id=hub,bus=usb-bus.0,port=1","-device","usb-kbd,id=kbd,bus=usb-bus.0,port=1.2"]
        else:
            cmd+=["-device","usb-storage,id=storage,drive=stick,bus=usb-bus.0,port=1"]
    if args.ufs:
        from ufs_fixture import make_media
        media=out/"test-ufs-lu2.img";media_metadata=make_media(b/"AARCH64/Shell.efi",media)
        cmd += ["-blockdev",json.dumps({"driver":"file","node-name":"ufs-file","filename":str(media),"read-only":True}),
                "-blockdev",json.dumps({"driver":"raw","node-name":"ufsmedium","file":"ufs-file","read-only":True}),
                "-device","ufs-lu,id=ufslu2,drive=ufsmedium,bus=ufs0,lun=2",
                "-trace",f"enable=ufs*,file={out}/ufs.trace"]
        if args.ufs_boot_lus:
            # Zero-filled test data only; these are not captured boot partitions.
            for lun in (0, 1):
                boot_media=out/f"synthetic-ufs-lu{lun}.img"
                with boot_media.open("xb") as stream:stream.write(bytes(4*1024*1024))
                file_node=f"ufs-boot-file{lun}";raw_node=f"ufs-boot{lun}"
                cmd += ["-blockdev",json.dumps({"driver":"file","node-name":file_node,"filename":str(boot_media),"read-only":True}),
                        "-blockdev",json.dumps({"driver":"raw","node-name":raw_node,"file":file_node,"read-only":True}),
                        "-device",f"ufs-lu,id=ufslu{lun},drive={raw_node},bus=ufs0,lun={lun}"]
    if args.sd:
        from media_fixture import make_media
        media=out/"test-sd-fat.img";media_metadata=make_media(b/"AARCH64/Shell.efi",media)
        if args.sdhc:
            capacity=4*1024**3;tail=bytes(range(256))*2
            with media.open("r+b") as f:
                f.truncate(capacity);f.seek(capacity-512);f.write(tail)
            media_metadata.update(bytes=capacity,sha256=file_sha256(media),card_type="SDHC",last_sector_hex=tail.hex())
        else:media_metadata["card_type"]="SDSC"
        media_metadata.update(qemu_readonly=False,firmware_readonly_policy=not args.sd_write_test)
        cmd+=["-blockdev",json.dumps({"driver":"file","node-name":"sd-file","filename":str(media)}),
              "-blockdev",json.dumps({"driver":"raw","node-name":"sdmedium","file":"sd-file"}),
              "-device","sd-card,id=sd,drive=sdmedium,bus=sd-bus",
              "-trace",f"enable=sdcard_normal_command,file={out}/sd-command.trace"]
    report=dict(status="running",engine="QEMU TCG full-system",cpu="cortex-a76",el=args.el,command=cmd,artifact=dict(path=str(image),sha256=hashlib.sha256(image.read_bytes()).hexdigest()),boundaries=["CPU, privileged instructions, MMU, GICv3 and timers are QEMU implementations","PWRAP/MMIO responses and runtime DTB are synthetic fixtures","No physical tablet, Android, modem or user storage accessed"],milestones=[],snapshots=[])
    report["devinfo_fixture"]=args.devinfo_fixture
    report["probe_mode"]=probe_mode(args)
    report["production_bootshim"]=args.production
    report["usb_mode"]=args.usb
    report["validation_scope"]="firmware execution against explicit virtual hardware fixtures"
    report["boundaries"].append("QEMU PSCI handles SMCs. Platform-specific secure RNG calls are unsupported.")
    report["physical_hardware_validated"]=False
    if args.ufs_boot_lus:report["ufs_boot_lus"]=dict(logical_units=[0,1],bytes_each=4*1024*1024,synthetic_zero_filled=True,readonly=True)
    report["physical_upload_eligible"]=False
    report["usb_ready_protocol_injected"]=args.usb!="none" and not board_usb
    report["usb_power_path_fixture"] = ("board-external-sink" if weak_input else
                                        "board-cold-attach" if cold_board else args.usb_power_path)
    report["usb_expect_active_rejection"]=args.usb_board_active
    report["usb_board_cold_attach"]=cold_board
    if args.usb_exit:report["usb_exit"]=args.usb_exit
    if board_usb:report["usb_board_fixture"]=usb_board_fixture
    report["qemu_binary"]=dict(path=str(qemu),sha256=hashlib.sha256(qemu.read_bytes()).hexdigest())
    report["harness_sha256"]={f.name:hashlib.sha256(f.read_bytes()).hexdigest() for f in Path(__file__).parent.iterdir() if f.is_file() and f.suffix in (".py",".c",".inc",".patch",".json")}
    report["support_source_sha256"]={str(f.relative_to(m)):file_sha256(f) for f in (k/"verify-boot.py",k/"Linux/platform-modules.py")}
    if args.usb in ("storage","hub") or args.sd or args.ufs:report["media_fixture"]=media_metadata
    if ufs_host:
        report["ufs_board_fixture"]=ufs_fixture
        report["ufs_board_fixture"]["unit_enable_fixture"]={"0":1,"1":1,"2":2} if args.ufs else {}
        report["ufs_no_lu"]=args.ufs_no_lu
        report["ufs_board_fixture"]["hpb_acceleration_emulated"]=False
    log=(out/"qemu.log").open("w")
    proc=subprocess.Popen(cmd,stdout=log,stderr=subprocess.STDOUT)
    try:
        for _ in range(200):
            if proc.poll() is not None:raise RuntimeError((out/"qemu.log").read_text())
            if gdb.exists() and qmp.exists():break
            time.sleep(.05)
        remote=Remote(gdb);monitor=Monitor(qmp)
        remote.send("qSupported");remote.setreg(0,0x47c80000);remote.setreg(33,0x3c0|(args.el<<2)|1,4)
        report["initial_registers"]=remote.regs()
        if args.rtc_calendar:
            from rtc_fixture import INITIAL, initial_words
            seed_virtual_pmic(remote, initial_words())
            report["rtc_calendar_fixture"] = {"initial_utc": INITIAL, "battery_trip": args.battery_trip}
        if args.charging_input_fixture:
            # SC8989x REG0B: dedicated adapter, fast charge, power good.
            charge_status = 0x74
            set_charger_fixture(remote, CHARGE_INPUT_FIXTURE, charge_status)
            assert struct.unpack("<2I", remote.memory(CHARGE_INPUT_FIXTURE, 8)) == (charge_status, 0)
            battery_mv = 3350 if args.lk_boot_mode == 9 else 3650
            report["charging_input_fixture"] = dict(sc8989x_reg0b=charge_status,
                battery_mv=battery_mv, adc_sample=set_virtual_battery(remote,battery_mv))
        if weak_input:
            role = 0x4a if args.weak_charging_input == "drp" else 0x0a
            set_charger_fixture(remote, EXTERNAL_SINK_FIXTURE, role)
            seed = weak_input_snapshot(remote)
            verify_external_sink(seed, role, 0)
            assert seed["sc8989x_reg0b_reads"] == 0
            evidence = dict(lk_boot_mode=args.lk_boot_mode, role_control=role,
                            initial=seed, held_at_mv=3350, recovery_mv=3650)
            if args.initial_adc_unavailable:
                evidence["unavailable_adc_sample"] = set_virtual_battery(remote, 0)
            else:
                evidence["held_adc_sample"] = set_virtual_battery(remote, evidence["held_at_mv"])
            report["weak_charging_input"] = evidence
        if args.low_battery_recovery:
            report["battery_boot_fixture"]=dict(lk_boot_mode=args.lk_boot_mode,held_at_mv=3350,
                held_raw=set_virtual_battery(remote,3350),recovery_mv=3650)
        for name in ("SecEntry","PlatformInitialize","DecompressFirstFv","LoadDxeCoreFromFv"):
            address=0x44000000+sec[name];remote.breakpoint(address)
            response=remote.run_to_break();state=remote.regs()
            assert state["pc"]==address,(name,response,state)
            report["milestones"].append(dict(name=name,pc=address,registers=state))
            remote.breakpoint(address,False)
            print(json.dumps(report["milestones"][-1]),flush=True)
        if weak_input:
            exercise_weak_input_hold(remote, report["weak_charging_input"])
        if args.low_battery_recovery:
            remote.resume_for(6)
            before = remote.memory(0x43f7f000,0x850)
            stage, = struct.unpack_from("<I",before,0x810)
            assert stage == 1, ("BDS left the low-battery wait",stage)
            report["battery_boot_fixture"].update(bds_hold_stage=stage,
                usb_hold=usb_power_hold_stats(remote))
            report["battery_boot_fixture"]["recovery_raw"]=set_virtual_battery(remote,3650)
        step=1 if args.lk_boot_mode in (8, 9) else 3
        for index in range(args.seconds//step):
            remote.resume_for(step)
            report["snapshots"].append(remote.regs())
            if args.lk_boot_mode in (8, 9):
                # Keep every charger frame: the screen goes dark after three cycles.
                frame=out/f"charger-{index:02d}.raw"
                monitor.hmp(f'pmemsave 0x49000000 0xc08000 "{frame}"')
                report["snapshots"][-1]["framebuffer_nonzero"]=sum(c!=0 for c in frame.read_bytes())
            print(json.dumps(dict(snapshot=report["snapshots"][-1])),flush=True)
        if args.lk_boot_mode in (8, 9):
            # Charger mode never leaves BeforeConsole: the BDS record stays at
            # stage 1 and the battery is on the framebuffer.
            monitor.hmp(f'pmemsave 0x49000000 0xc08000 "{out}/framebuffer.raw"')
            fb=(out/"framebuffer.raw").read_bytes()
            record=remote.memory(0x43f7f000,0x850)
            report["handoff_record"]=record.hex()
            stage=struct.unpack_from("<I",record,0x810)[0]
            report["charger_mode"]=dict(bds_stage=stage,framebuffer_nonzero=sum(c!=0 for c in fb),
                                        framebuffer_sha256=hashlib.sha256(fb).hexdigest())
            report["cpu_state"]=monitor.hmp("info registers")
            assert stage==1,("BDS left charger mode",stage)
            if board_usb:
                report["charger_mode"]["usb_hold"]=usb_power_hold_stats(remote)
            if args.charging_input_fixture:
                status, reads = struct.unpack("<2I", remote.memory(CHARGE_INPUT_FIXTURE, 8))
                assert status == charge_status and reads > 0, (status, reads)
                report["charging_input_fixture"]["sc8989x_reg0b_reads"] = reads
            report["status"]="passed"
            (out/"probe.json").write_text(json.dumps(report,indent=2)+"\n")
            return
        if weak_input:
            recovered = weak_input_snapshot(remote)
            report["weak_charging_input"]["battery_recovery"] = recovered
            assert recovered["bds_stage"] >= 3, ("BDS did not recover from weak input", recovered)
            assert not (recovered["sc8989x_reg03"] & 0x20) and (
                recovered["sc8989x_boost_on_writes"] == 0), recovered
        from firmware_probe import exercise
        exercise(remote,monitor,b,out,report["probe_mode"],report)
        report["cpu_state"]=monitor.hmp("info registers")
        monitor.hmp(f'pmemsave 0x49000000 0xc08000 "{out}/framebuffer.raw"')
        fb=(out/"framebuffer.raw").read_bytes()
        report["framebuffer"]=dict(bytes=len(fb),sha256=hashlib.sha256(fb).hexdigest(),nonzero_bytes=sum(c!=0 for c in fb))
        record = remote.memory(0x43f7f000,0x850)
        report["handoff_record"]=record.hex()
        if args.low_battery_recovery:
            stage, = struct.unpack_from("<I",record,0x810)
            assert stage >= 3, ("BDS did not recover from low-battery wait",stage)
            report["battery_boot_fixture"]["bds_recovery_stage"]=stage
        monitor.hmp(f'pmemsave 0x44400000 0xbc00000 "{out}/dxe-memory.raw"')
        assert report["idle_framebuffer"]["unchanged"],"idle framebuffer changed"
        if args.production:
            assert "Shell" in report["loaded_modules"] and report["framebuffer"]["nonzero_bytes"], "Production EFI shell did not render"
            if args.sd:
                assert report["external_EFI_boot"]["milestones"][-1]["name"]=="Shell.DoShellPrompt", "SD EFI application did not reach its prompt"
        else:
            assert "UiApp" in report["loaded_modules"],"Trial UI application did not load"
        sctlr=report["system_registers"].get(f"SCTLR_EL{args.el}", "0")
        assert int(sctlr,16)&0x1005==0x1005,("MMU/cache disabled",sctlr)
        assert len(report["timer_interrupts"]["hits"])==3
        if args.usb in ("storage","hub") or args.sd:
            media_after=file_sha256(media)
            assert media_after==report["media_fixture"]["sha256"],"virtual disk differs after the boot checks"
            report["media_fixture"]["after_sha256"]=media_after
        if args.ufs:
            from ufs_fixture import media_digest
            assert media_digest(media)==report["media_fixture"]["sampled_content_sha256"],"virtual UFS changed"
            report["media_fixture"]["after_sampled_content_sha256"]=media_digest(media)
        report["status"]="passed"
        (out/"probe.json").write_text(json.dumps(report,indent=2)+"\n")
    except BaseException as e:
        report["status"]="failed";report["error"]=str(e)
        if "monitor" in locals():
            try:
                report["failure_cpu_state"]=monitor.hmp("info registers")
                monitor.hmp(f'pmemsave 0x49000000 0xc08000 "{out}/failure-framebuffer.raw"')
            except Exception as capture_error:report["failure_capture_error"]=str(capture_error)
        raise
    finally:
        (out/"execution.json").write_text(json.dumps(report,indent=2)+"\n")
        proc.terminate()
        try:proc.wait(timeout=3)
        except subprocess.TimeoutExpired:proc.kill();proc.wait()
        log.close();socket_dir.cleanup()
    print(json.dumps({k:report[k] for k in ("status","framebuffer")}),flush=True)

if __name__=="__main__":main()
