#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot edk2-sunxi over USB (FEL) by doing BOOT0's job from the host.

The sequence follows the vendor BOOT0 hand-off contract
(spl-pub nboot/main/boot0_main.c). Use --dry-run to inspect the steps.

  1. FES1 (vendor DRAM-init stub) with the board's dram_para copied from
     boot0_sdcard.bin, executed from SRAM; it returns to FEL.
  2. monitor (BL31) -> 0x48000000, head patched like BOOT0 does:
     nboot_base = FD base, scp_base = where scp was loaded, secureos_base =
     the optional OP-TEE item's load address or 0.
     (BL31 ignores x0-x3: it zeroes them before bl31_setup.)
  3. scp -> --scp-base; edk2 FD -> 0x4a000000 with boot_data patched:
     work_mode = 0x10 (USB), dram_scan_size = --dram-mb (0 = use the DT).
  4. RMR64 payload: CPU0 RVBAR = BL31, warm reset into AArch64.

Uses xfel (https://github.com/xboot/xfel) locally or on --ssh HOST.
"""

import argparse
import os
import shlex
import struct
import subprocess
import sys
import tempfile



EGON_MAGIC = b"eGON.BT0"
EGON_STAMP = 0x5F0A6C39
# Board part of the private head shared by BOOT0/FES1 (same brandy commit):
# 0x38 dram_para[32], 0xb8 uart_port, 0xbc uart_ctrl[2], 0xcc jtag,
# 0xf8.. storage gpio/data, 0x308 PMIC TWI pins. FES1 ships with EVB UART
# pins (PB8/PB9 func4) and no TWI pins ("[pmu]: bus read error" ->
# "POWER SETTING ERROR!"); the board's values are in BOOT0
# (Cubie A7Z: UART0 PB9/PB10 func2, S_TWI PL0/PL1 func2).
# 0x2f8 is the commit id string; 0x340..0xb00 is the optional "dram1.0/DRAM.ext"
# multi-DRAM table used by boards such as Radxa Cubie A7A (select_mode != 0).
PRIVATE_HEAD = slice(0x30, 0x2F8)
PRIVATE_HEAD_EXT = slice(0x300, 0x340)
DRAM_EXT_MAGIC = b"dram1.0\x00DRAM.ext"
DRAM_EXT = slice(0x340, 0xB00)

MONITOR_BASE = 0x48000000
FD_BASE = 0x4A000000
# The vendor BL31 ignores scp_base for the SCP image: its ARISC_STARTUP path
# (SunxiScpDxe SMC 0x8000FF10 at ExitBootServices; code at 0x4800af64 in this
# monitor.bin) copies 0x28000 bytes from the fixed DRAM address 0x48100000 to
# the SCP SRAM at 0x00044000, then 0x8000 bytes from 0x4812C000 back to
# 0x48100000, and releases the RISC-V reset. BOOT0 (SD/UFS) loads scp there and
# leaves scp_base 0 (read on the A7Z: monitor head +0x0C == 0). 0x48100000 is
# inside the 0x48000000-0x48FFFFFF window edk2 reserves for bl31, so it survives
# the OS loader. (0x4B000000 / 0x48800000 left BL31 at "wait arisc ready".)
DEFAULT_SCP_BASE = 0x48100000
RMR64_PAYLOAD_ADDR = 0x00060000    # SRAM A2, away from FES1
WORK_MODE_USB = 0x10
BOOT_DATA_WORK_MODE = 0xE0         # spare_boot_head_t boot_data.work_mode
BOOT_DATA_DRAM_SCAN_SIZE = 0x4F8   # boot_data.dram_scan_size (MiB)

# tools/fel/rmr64.S; the last word is the AArch64 entry point.
RMR64_PAYLOAD = bytes.fromhex(
    "48009fe5" "001090e5" "021081e3" "001080e5" "001090e5" "040011e3"
    "fcffff0a" "30009fe5" "30109fe5" "001080e5" "0010a0e3" "041080e5"
    "4ff07ff5" "6ff07ff5" "500f1cee" "030080e3" "500f0cee" "6ff07ff5"
    "03f020e3" "fdffffea" "14004603" "04100008")

# A733 UM: WDT0 p.379-381, CCU UART0_BGR p.158, GPIO PB_CFG1 p.1622.
WDT0_BASE = 0x02050000
WDT_KEY = 0x16AA0000
UART0_BGR = 0x02002E00
PB_CFG1 = 0x02000104
UART0_BASE = 0x02500000            # DW 8250, reg-shift 2, 24 MHz

# RTC GP_DATA_REG2 (UM 9.1.7.14, survives resets): vendor BOOT0 jumps to FEL
# ("eraly jump fel") when it holds EFEX_FLAG (u-boot arch/arm/mach-sunxi/rtc.c).
RTC_GP_DATA = 0x07090100
RTC_FEL_FLAG_REG = RTC_GP_DATA + 4 * 2
RTC_FEL_FLAG = 0x5AA5A55A


def watchdog_cmds(x: str, seconds: int) -> list[str]:
    """Arm WDT0 (DCXO/750) to reset the whole system after ~seconds."""
    table = [(1, 1), (2, 2), (3, 3), (4, 4), (5, 5), (6, 6), (8, 7),
             (10, 8), (12, 9), (14, 10), (16, 11)]
    code = next((c for t, c in table if t >= seconds), 11)
    w = lambda a, v: f"{x} write32 {a:#x} {v:#x}"  # noqa: E731
    return [w(WDT0_BASE + 0x14, WDT_KEY),                 # disable while configuring
            w(WDT0_BASE + 0x10, WDT_KEY | 0x100 | 1),     # DCXO/750, whole system
            w(WDT0_BASE + 0x14, WDT_KEY | code << 4 | 1),
            w(WDT0_BASE + 0x0C, 0xA57 << 1 | 1)]          # restart the counter


def uart_hello_cmds(x: str, text: bytes = b"edk2-sunxi FEL\r\n") -> list[str]:
    """Bring up UART0 on PB9/PB10 (function 2) at 115200 8N1 and print text."""
    w = lambda a, v: f"{x} write32 {a:#x} {v:#x}"  # noqa: E731
    cmds = [w(UART0_BGR, 0x10001),
            # PB9 is bits 7:4, PB10 bits 11:8: read-modify-write in the shell
            f"v=$({x} read32 {PB_CFG1:#x} | tr -dc 0-9a-fx); "
            f"{x} write32 {PB_CFG1:#x} $(printf 0x%x $(( (v & ~0xff0) | 0x220 )))",
            w(UART0_BASE + 0x0C, 0x83), w(UART0_BASE + 0x00, 13),
            w(UART0_BASE + 0x04, 0), w(UART0_BASE + 0x0C, 0x03),
            w(UART0_BASE + 0x08, 0x07)]
    return cmds + [w(UART0_BASE, c) for c in text]


def egon_checksum(blob: bytearray) -> None:
    struct.pack_into("<I", blob, 0x0C, EGON_STAMP)
    length = struct.unpack_from("<I", blob, 0x10)[0]
    total = sum(struct.unpack_from("<%dI" % (length // 4), blob, 0)) & 0xFFFFFFFF
    struct.pack_into("<I", blob, 0x0C, total)


def prepare_fes1(fes1: bytes, boot0: bytes) -> tuple[bytes, int]:
    if fes1[4:12] != EGON_MAGIC or boot0[4:12] != EGON_MAGIC:
        raise SystemExit("fes1/boot0: not an eGON.BT0 image")
    out = bytearray(fes1)
    if fes1[0x2F8:0x300] != boot0[0x2F8:0x300]:
        print("warning: fes1/boot0 built from different commits "
              f"({fes1[0x2F8:0x302]!r} vs {boot0[0x2F8:0x302]!r})", file=sys.stderr)
    out[PRIVATE_HEAD] = boot0[PRIVATE_HEAD]
    out[PRIVATE_HEAD_EXT] = boot0[PRIVATE_HEAD_EXT]
    fes1_entry = ((struct.unpack_from("<I", fes1, 0)[0] & 0xFFFFFF) + 2) * 4
    boot0_entry = ((struct.unpack_from("<I", boot0, 0)[0] & 0xFFFFFF) + 2) * 4
    if (fes1_entry >= DRAM_EXT.stop and boot0_entry >= DRAM_EXT.stop
            and fes1[0x340:0x350] == DRAM_EXT_MAGIC
            and boot0[0x340:0x350] == DRAM_EXT_MAGIC):
        out[DRAM_EXT] = boot0[DRAM_EXT]
    length = struct.unpack_from("<I", out, 0x10)[0]
    if length > len(out):
        out += bytes(length - len(out))
    egon_checksum(out)
    run_addr = struct.unpack_from("<I", out, 0x20)[0]
    return bytes(out), run_addr


MONITOR_DRAM_SIZE = 0x2C   # BL31: ldr w20, [base, #44]; lsl x20, x20, #20
# 8-byte "hardware check" record BOOT0 copies from its head (+0xf0) to the
# monitor head (+0x24): [1] = 0x50 | n, [2:4] = "AW", [4:4+n] = allowed chip
# ids XOR 0xe9 (fold of a 16-byte key in BL31). BL31 compares them with the
# SID chip id (0x03006200) in bl31_platform_setup and panics with
# "hardware check error1" if the record is missing.
BOOT0_HW_CHECK = slice(0xF0, 0xF8)
MONITOR_HW_CHECK = slice(0x24, 0x2C)


def optee_run_addr(optee: bytes) -> int:
    """Run address of an "optee" item (tools/mk_optee_item.sh): BOOT0 loads the
    item there and passes it to BL31 as secureos_base."""
    if optee[4:9] != b"optee":
        raise SystemExit("optee: bad head magic (wrap tee-raw.bin with tools/mk_optee_item.sh)")
    return struct.unpack_from("<I", optee, 0x2C)[0]


# The A733 vendor BL31 (v2.5 48e54578a) hard-codes the BL33 SPSR as EL1h
# (0x3c5). With EL2h (0x3c9) its stock TF-A context code sets SCR_EL3.HCE and
# enters BL33 at EL2; PSCI CPU_ON then starts secondaries at EL2 as well.
# (monitor.bin offset, vendor word, EL2h word)
BL33_SPSR_PATCHES = (
    (0x417C, 0x528078A0, 0x52807920),  # mov w0, #0x3c5 -> #0x3c9 (64-bit BL33)
    (0x4140, 0x528078A2, 0x52807922),  # mov w2, #0x3c5 -> #0x3c9 (BL33 from nos_base)
)


def patch_bl33_el2(out: bytearray) -> None:
    for off, vendor, el2 in BL33_SPSR_PATCHES:
        word = struct.unpack_from("<I", out, off)[0]
        if word != vendor:
            raise SystemExit(f"monitor: unexpected word {word:#010x} at {off:#x} "
                             f"(want {vendor:#010x}); not the known vendor BL31")
        struct.pack_into("<I", out, off, el2)


def prepare_monitor(monitor: bytes, scp_base: int, dram_mb: int,
                    boot0: bytes, secureos_base: int = 0,
                    bl33_el2: bool = False) -> bytes:
    out = bytearray(monitor)
    if out[4:11] != b"monitor":
        raise SystemExit("monitor: bad head magic")
    if bl33_el2:
        patch_bl33_el2(out)
    if not dram_mb:
        raise SystemExit("--dram-mb is required: BL31 sizes its DRAM map from it "
                         "(FES1 prints 'DRAM SIZE =... MBytes' on the UART)")
    # spare_monitor_head: scp_base, nboot_base, nos_base, secureos_base
    struct.pack_into("<IIII", out, 0x0C, scp_base, FD_BASE, 0, secureos_base)
    # BOOT0 replaces the run address stored here with the DRAM size in MiB.
    struct.pack_into("<I", out, MONITOR_DRAM_SIZE, dram_mb)
    hw = boot0[BOOT0_HW_CHECK]
    if hw[2:4] != b"AW" or hw[1] & 0xF0 != 0x50:
        raise SystemExit(f"boot0: no hardware-check record at 0xf0 ({hw.hex()})")
    out[MONITOR_HW_CHECK] = hw
    return bytes(out)


def with_trained_dram(fd: bytes, fes1: bytes, trained: bytes, dram_mb: int) -> bytes:
    """Copy FES1's completed dram_para to BL33, matching BOOT0's handoff."""
    if len(trained) != 128 or trained[:8] != fes1[0x38:0x40]:
        raise SystemExit("FES1 result does not match the selected DRAM configuration")
    params = struct.unpack("<32I", trained)
    if not dram_mb or (params[7] >> 16) != dram_mb or not params[0]:
        raise SystemExit("missing or incorrect FES1 DRAM scan size")
    result = bytearray(fd)
    result[0x30:0xb0] = trained
    return bytes(result)


def prepare_fd(fd: bytes, dram_mb: int) -> bytes:
    out = bytearray(fd)
    if out[4:9] != b"uboot":
        raise SystemExit("FD: bad BL33 head magic")
    struct.pack_into("<i", out, BOOT_DATA_WORK_MODE, WORK_MODE_USB)
    struct.pack_into("<I", out, BOOT_DATA_DRAM_SCAN_SIZE, dram_mb)
    return bytes(out)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fd", required=True, help="edk2 FD (out/<board>/*_EFI.fd)")
    ap.add_argument("--fes1", required=True)
    ap.add_argument("--boot0", required=True, help="boot0_sdcard.bin (DRAM parameters)")
    ap.add_argument("--monitor", required=True, help="monitor item (BL31)")
    ap.add_argument("--scp", required=True, help="scp item")
    ap.add_argument("--scp-base", type=lambda v: int(v, 0), default=DEFAULT_SCP_BASE)
    ap.add_argument("--optee", help="optee item (BL32, from tools/mk_optee_item.sh); "
                    "loaded at its head's run_addr and passed to BL31 as secureos_base")
    ap.add_argument("--bl33-el2", action="store_true",
                    help="patch the vendor BL31 to enter the FD (and PSCI secondaries) at EL2")
    ap.add_argument("--dram-mb", type=int, default=0,
                    help="DRAM size to report (0: firmware uses the DT /memory)")
    ap.add_argument("--xfel", default="xfel")
    ap.add_argument("--ssh", help="run xfel on this host (files are copied over)")
    ap.add_argument("--watchdog", type=int, default=0, metavar="SEC",
                    help="arm WDT0 during FES1 and use SEC after training "
                         "(whole-system reset, max 16 s)")
    ap.add_argument("--uart-hello", action="store_true",
                    help="print a line on UART0 with plain register writes first "
                         "(checks the serial path)")
    ap.add_argument("--keep-watchdog", action="store_true",
                    help="leave WDT0 running across the jump to BL31")
    ap.add_argument("--reset-to-fel", action="store_true",
                    help="set the RTC FEL flag before the jump: the next reset of "
                         "any kind goes back to FEL (vendor BOOT0 checks it early, "
                         "even with a bootable SD card inserted)")
    ap.add_argument("--console", required=True, metavar="HOST PORT",
                    help="ncat address of the board's UART on the xfel host; FES1's "
                         "\"init dram ok\" there is the signal that it is about to return")
    ap.add_argument("--fes1-timeout", type=int, default=60, metavar="SEC",
                    help="safety cap on the wait for FES1's DRAM init")
    ap.add_argument("--fes1-dram-para", type=lambda value: int(value, 0),
                    help="SRAM address of the trained 32-word FES1 result for this FES1 build")
    ap.add_argument("--probe-dram", action="store_true",
                    help="after FES1, write/read one word at each load address")
    ap.add_argument("--stop-after", choices=["hello", "fes1", "probe", "load"],
                    help="stop after this step")
    ap.add_argument("--dry-run", action="store_true", help="only print the commands")
    args = ap.parse_args()

    read = lambda p: open(p, "rb").read()  # noqa: E731
    fes1, fes1_addr = prepare_fes1(read(args.fes1), read(args.boot0))
    optee = read(args.optee) if args.optee else None
    optee_base = optee_run_addr(optee) if optee else 0
    images = {
        "fes1.bin": fes1,
        "monitor.bin": prepare_monitor(read(args.monitor), args.scp_base, args.dram_mb,
                                       read(args.boot0), optee_base, args.bl33_el2),
        "scp.bin": read(args.scp),
        "fd.bin": prepare_fd(read(args.fd), args.dram_mb),
        "rmr64.bin": RMR64_PAYLOAD + struct.pack("<I", MONITOR_BASE),
    }
    if optee:
        images["optee.bin"] = optee

    with tempfile.TemporaryDirectory(prefix="sunxi-fel-") as tmp:
        for name, data in images.items():
            with open(os.path.join(tmp, name), "wb") as f:
                f.write(data)
        remote = tmp
        if args.ssh and not args.dry_run:
            remote = subprocess.check_output(
                ["ssh", args.ssh, "mktemp", "-d"], text=True).strip()
            subprocess.check_call(["scp", "-q"] + [os.path.join(tmp, n) for n in images]
                                  + ["%s:%s/" % (args.ssh, remote)])
        x = shlex.quote(args.xfel)
        steps = [("version", f"{x} version")]
        if args.uart_hello:
            steps.append(("hello", "; ".join(uart_hello_cmds(x))))
        # The watchdog also covers FES1, which sometimes never returns: FES1
        # takes ~13.5 s, WDT0 is set to its 16 s maximum and restarted as soon
        # as FEL answers again. If it fires, BOOT0 runs from the boot medium.
        # The RTC FEL flag must not be set yet: FES1 shares BOOT0's code,
        # consumes the flag ("eraly jump fel") and then does not return.
        fes1_wd = bool(args.watchdog)
        flag = f"{x} write32 {RTC_FEL_FLAG_REG:#x} {RTC_FEL_FLAG:#x}"
        # A Linux reboot leaves rtc[3] = 0xa301 and rtc[7] = 0x2 behind; with
        # them set FES1 trains DRAM and then never answers FEL again.
        steps.append(("fes1", "; ".join(f"{x} write32 {RTC_GP_DATA + 4 * n:#x} 0" for n in (3, 7))))
        steps.append(("fes1", f"{x} write {fes1_addr:#x} {remote}/fes1.bin"))
        # `xfel exec` returns at once; FEL answers again only when FES1 returns
        # (DRAM training takes ~14 s on Cubie A7Z). Wait for FES1's own
        # "init dram ok" on the console, then ask FEL once: a FEL request sent
        # while FES1 runs is left half done, and BROM's USB never answers again.
        restart = f"{x} write32 {WDT0_BASE + 0x0C:#x} {0xA57 << 1 | 1:#x}; "
        # Armed in the same command that starts FES1: with a step of its own, a slow
        # ssh in between used up the time and the reset came in the DRAM training.
        arm = "; ".join(watchdog_cmds(x, 16)) + "; " if fes1_wd else ""
        wait = (f"exec 3< <(timeout {args.fes1_timeout} ncat --recv-only {args.console} </dev/null 2>/dev/null); "
                f"{arm}{x} exec {fes1_addr:#x}; "
                "grep -a -m1 -q 'init dram ok' <&3; ok=$?; kill $! 2>/dev/null; exec 3<&-; "
                "[ $ok -eq 0 ] || { echo 'FES1 did not finish DRAM init' >&2; exit 1; }; "
                f"{x} version >/dev/null || {{ echo 'FES1 did not return' >&2; exit 1; }}; "
                + (restart if fes1_wd else "") + "echo \"FES1 returned to FEL\"")
        steps.append(("fes1", "bash -c " + shlex.quote(wait)))
        if args.reset_to_fel:
            steps.append(("fes1", flag))
        if args.watchdog:
            steps.append(("fes1", "; ".join(watchdog_cmds(x, args.watchdog))))
        # The watchdog stays armed (fed before every step) until the final
        # jump, so a hang anywhere lands back in FEL.
        feed = (f"{x} write32 {WDT0_BASE + 0x0C:#x} {0xA57 << 1 | 1:#x}; "
                if args.watchdog else "")
        if args.fes1_dram_para is not None:
            addr = args.fes1_dram_para
            if addr & 3 or not 0x40000 <= addr <= 0x80000 - 128:
                raise SystemExit("FES1 result must be aligned and in A733 SRAM")
            steps.append(("probe", feed + f"{x} read {addr:#x} 128 {remote}/trained.bin"))
        if args.probe_dram:
            steps += [("probe", feed + f"{x} write32 {a:#x} 0x5a5aa5a5; {x} read32 {a:#x}")
                      for a in (0x40000000, MONITOR_BASE, args.scp_base, FD_BASE)]
        steps += [
            ("load", feed + f"{x} write {MONITOR_BASE:#x} {remote}/monitor.bin"),
            ("load", feed + f"{x} write {args.scp_base:#x} {remote}/scp.bin"),
            ("load", feed + f"{x} write {FD_BASE:#x} {remote}/fd.bin"),
        ]
        if optee:
            steps.append(("load", feed + f"{x} write {optee_base:#x} {remote}/optee.bin"))
        steps += [
            ("boot", feed + f"{x} write {RMR64_PAYLOAD_ADDR:#x} {remote}/rmr64.bin"),
        ]
        if args.reset_to_fel:
            steps.append(("boot", flag))
        if args.watchdog and not args.keep_watchdog:
            steps.append(("boot", f"{x} write32 {WDT0_BASE + 0x14:#x} {WDT_KEY:#x}"))
        steps.append(("boot", f"{x} exec {RMR64_PAYLOAD_ADDR:#x}"))
        order = ["version", "hello", "fes1", "probe", "load", "boot"]
        for name, line in steps:
            if args.stop_after and order.index(name) > order.index(args.stop_after):
                break
            print("+", line)
            if args.dry_run:
                continue
            if args.ssh:
                subprocess.check_call(["ssh", args.ssh, line])
            else:
                subprocess.check_call(line, shell=True)
            if name == "probe" and line.endswith("/trained.bin"):
                path = os.path.join(tmp, "trained.bin")
                if args.ssh:
                    subprocess.check_call(["scp", "-q", args.ssh + ":" + remote + "/trained.bin", path])
                fd = with_trained_dram(images["fd.bin"], fes1, read(path), args.dram_mb)
                with open(os.path.join(tmp, "fd.bin"), "wb") as out:
                    out.write(fd)
                if args.ssh:
                    subprocess.check_call(["scp", "-q", out.name, args.ssh + ":" + remote + "/fd.bin"])
        if args.ssh and not args.dry_run:
            subprocess.call(["ssh", args.ssh, "rm", "-rf", remote])
    return 0


if __name__ == "__main__":
    sys.exit(main())
