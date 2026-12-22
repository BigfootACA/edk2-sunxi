#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Bring a Cubie A7Z back under control over its serial console and FEL.

Steps (each waits for its own evidence and stops on the first failure):
  1. wait for the firmware countdown ("Press ESCAPE") and stop in the UEFI
     Shell by sending the Shell hot key;
  2. set the RTC FEL flag and reset, so BOOT0 drops into FEL;
  3. require exactly one FEL device, at --fel-path, then clear the flag;
  4. load the test firmware with sunxi_fel_boot.py (--keep-watchdog);
  5. stop in the test firmware's Shell the same way and type --cmd lines.

The console is the serial multiplexer on the bench host (one TCP port per
board). Shell input drops characters when typed fast, so every command is
typed one character at a time.

Example for a 4 GiB A7Z, run from the repository root:
  python3 tools/fel/a7z_recover.py --console uart.example.org 1032 \\
      --ssh user@fel.example.org --fel-path 1-2.3 --fel-console "uart.example.org 1032" \\
      --fd out/radxa-cubie-a7z/RadxaCubieA7Z_EFI.fd --optee out/optee.bin
"""

import argparse
from pathlib import Path
import re
import socket
import subprocess
import sys
import time

FEL_FLAG_REG = 0x07090108
FEL_FLAG = 0x5AA5A55A
ANSI = re.compile(rb"\x1b\[[0-9;]*[A-Za-z]")


class Console:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=5)
        self.sock.settimeout(0.3)
        self.buf = b""

    def pump(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            try:
                data = self.sock.recv(4096)
            except socket.timeout:
                continue
            if not data:
                raise RuntimeError("console closed")
            self.buf = (self.buf + ANSI.sub(b"", data))[-65536:]

    def drain(self):
        self.pump(0.5)
        self.buf = b""

    def catch_shell(self, timeout, key=b"s"):
        """Wait for the countdown, press the Shell hot key until Shell>."""
        self.buf = b""
        end = time.time() + timeout
        armed = False
        while time.time() < end:
            self.pump(0.5)
            if not armed and b"Press ESCAPE" in self.buf:
                armed = True
            if armed:
                if b"Shell>" in self.buf:
                    return True
                self.sock.sendall(key)
        return False

    def type(self, line, wait=4.0):
        """Type one Shell command slowly and return what came back."""
        self.drain()
        for ch in (" " + line).encode():
            self.sock.sendall(bytes([ch]))
            time.sleep(0.03)
        self.sock.sendall(b"\r")
        self.pump(wait)
        return self.buf.decode("latin-1").replace("\r", "")


def fel_devices(ssh):
    script = ('for d in /sys/bus/usb/devices/*; do '
              '[ "$(cat $d/idVendor 2>/dev/null):$(cat $d/idProduct 2>/dev/null)" '
              '= "1f3a:efe8" ] && echo ${d##*/}; done')
    out = subprocess.run(["ssh", "-o", "BatchMode=yes", ssh, script],
                         capture_output=True, text=True, timeout=15).stdout
    return out.split()


def log(msg):
    print(time.strftime("%H:%M:%S"), msg, flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--console", nargs=2, required=True,
                    metavar=("HOST", "PORT"))
    ap.add_argument("--ssh", required=True, help="FEL host")
    ap.add_argument("--fel-console",
                    help="same console as seen from the FEL host (default: --console)")
    ap.add_argument("--fel-path", required=True, help="A7Z USB path on the FEL host")
    ap.add_argument("--fd", required=True)
    ap.add_argument("--optee", required=True)
    ap.add_argument("--board-dir", default="out/radxa-cubie-a7z")
    ap.add_argument("--wait-boot", type=int, default=1800,
                    help="seconds to wait for the first countdown (e.g. a power-on)")
    ap.add_argument("--in-shell", action="store_true",
                    help="the board already sits at a Shell prompt; skip step 1")
    ap.add_argument("--cmd", action="append", default=[],
                    help="Shell command to type in the test firmware (repeatable)")
    args = ap.parse_args()

    # Check the local payloads before asking a running board to reset.
    loader = Path(__file__).with_name("sunxi_fel_boot.py")
    d = args.board_dir
    for file in (loader, args.fd, args.optee, f"{d}/boot0_sdcard.bin",
                 f"{d}/fel/fes1.bin", f"{d}/fel/monitor.bin", f"{d}/fel/scp.bin"):
        if not Path(file).is_file():
            ap.error(f"missing file: {file}")
    con = Console(args.console[0], int(args.console[1]))

    if not args.in_shell:
        log(f"waiting up to {args.wait_boot}s for the firmware countdown")
        if not con.catch_shell(args.wait_boot):
            log("no Shell: countdown not seen")
            return 1
    log("in the Shell; setting the FEL flag")
    con.type("ver", 3)
    con.type(f"mm 0x{FEL_FLAG_REG:08X} {FEL_FLAG:08X} -w 4 -MMIO -n", 3)
    back = con.type(f"mm 0x{FEL_FLAG_REG:08X} -w 4 -MMIO -n", 3)
    if f"{FEL_FLAG:08X}" not in back.upper():
        log("FEL flag did not read back")
        return 1
    con.type("reset", 2)

    devs = []
    for _ in range(15):
        devs = fel_devices(args.ssh)
        if devs:
            break
        time.sleep(2)
    if devs != [args.fel_path]:
        log(f"FEL devices {devs}: need exactly [{args.fel_path}], stopping")
        return 1
    subprocess.run(["ssh", "-o", "BatchMode=yes", args.ssh,
                    f"xfel write32 0x{FEL_FLAG_REG:08x} 0"], check=True, timeout=20)
    log("single FEL device, flag cleared; loading the test firmware")

    fel = subprocess.run(
        [sys.executable, str(loader), "--fd", args.fd,
         "--fes1", f"{d}/fel/fes1.bin", "--boot0", f"{d}/boot0_sdcard.bin",
         "--monitor", f"{d}/fel/monitor.bin", "--scp", f"{d}/fel/scp.bin",
         "--optee", args.optee, "--bl33-el2", "--dram-mb", "4096",
         "--watchdog", "16", "--keep-watchdog",
         "--console", args.fel_console or " ".join(args.console),
         "--ssh", args.ssh, "--fes1-dram-para", "0x7fb20"],
        timeout=600)
    if fel.returncode != 0:
        log(f"sunxi_fel_boot.py failed: rc={fel.returncode}")
        return 1

    if not con.catch_shell(300):
        log("test firmware: no Shell")
        return 1
    log("in the test firmware Shell")
    con.type("ver", 3)
    for line in args.cmd:
        out = con.type(line, 8)
        log(f"> {line}\n{out.strip()[-600:]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
