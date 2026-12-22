# USB (FEL) boot

`sunxi_fel_boot.py` does BOOT0's job from the host: it initializes DRAM with FES1, puts BL31/SCP/FD into DRAM, patches the heads the way BOOT0 does, and warm-resets CPU0 into AArch64 BL31.

## First run

The example below prepares a 4 GiB Radxa Cubie A7Z. Start in the repository
root after building the board. Use the correct memory size for your board.
The CM-A7 configuration in this tree targets an 8 GiB module and needs its
own BOOT0 and FD.

The USB host needs Bash, `xfel`, `ncat`, `timeout` and access to the serial
console as a TCP stream. Use `--ssh user@host` if that computer is remote.
Replace the example console address with the address reachable from the
USB host. Connect only the intended FEL device.

```sh
out=out/radxa-cubie-a7z
python3 tools/fel/sunxi_fel_boot.py \
    --fd "$out/RadxaCubieA7Z_EFI.fd" \
    --fes1 "$out/fel/fes1.bin" --boot0 "$out/boot0_sdcard.bin" \
    --monitor "$out/fel/monitor.bin" --scp "$out/fel/scp.bin" \
    --dram-mb 4096 --bl33-el2 --fes1-dram-para 0x7fb20 \
    --watchdog 16 --console "uart.example.org 1032" --dry-run
```

A dry run checks the local inputs and prints the planned commands. Remove
`--dry-run` to load the board. For this repository's pinned A733 FES1,
`--fes1-dram-para 0x7fb20` reads the trained 32-word result from SRAM.
The address depends on the FES1 build. The optional `--optee FILE` loads a
wrapped BL32 image. The raw FD alone lacks the runtime hand-off data.

With the watchdog enabled, WDT0 covers FES1 at its 16-second maximum.
After FES1 returns, the loader arms the requested interval and feeds WDT0
during loading. It disarms the watchdog before the jump unless
`--keep-watchdog` was supplied. Reset normally follows the board's boot order.

### Recovery from a running UEFI Shell

`a7z_recover.py` is specific to the 4 GiB A7Z. It sends commands over the
serial console, resets the board into FEL, verifies the expected USB path
and loads a test image. Supply `--console HOST PORT`, `--ssh USER@HOST` and
`--fel-path USB_PATH` explicitly. The optional `--fel-console "HOST PORT"`
overrides the UART address as seen from the USB host. Use
`python3 tools/fel/a7z_recover.py --help` for the full invocation.

## What BOOT0 does that the loader has to copy

| What | Where | Why it matters | Basis |
|---|---|---|---|
| Board private head `0x30..0x2f8` and `0x300..0x340` (dram_para, UART0 PB9/PB10 func2, storage pins, PMIC S_TWI PL0/PL1 func2) copied BOOT0 → FES1 | FES1 head | FES1 ships with EVB UART pins and no TWI pins: `[pmu]: bus read error` → `POWER SETTING ERROR!` | Byte comparison, UART log |
| DRAM size in MiB | monitor head `+0x2c` (replaces the run address) | BL31: `ldr w20,[base,#44]; lsl x20,x20,#20`; a wrong value asserts in `mmap_add_region_check` | Disassembly, UART log |
| 8-byte hardware-check record from BOOT0 head `+0xf0` (`?? 5n 'A' 'W'` + n chip ids XOR 0xe9) | monitor head `+0x24` | BL31 compares it with the SID chip id (0x03006200) and panics with `hardware check error1` | Disassembly, UART log |
| `scp_base` @0x0c, `nboot_base` @0x10, `secureos_base` @0x18 | monitor head | BL31 finds BL33/SCP there; it ignores x0–x3 | spl-pub `boot0_main.c`, disassembly |
| `work_mode` 0x10, `dram_scan_size` | FD (BL33) head `+0xe0`, `+0x4f8` | edk2 reports "boot media USB (FEL)" and sizes DRAM | — |
| CPU0 GIC-600 redistributor back to sleep (`GICR_WAKER` 0x03460014: set ProcessorSleep, wait ChildrenAsleep) | RMR payload | The BROM leaves it awake (reads 0) and a warm reset keeps it; BL31 asserts in `gicv3_rdistif_mark_core_awake` | UART log, `xfel read32` |

## Other confirmed facts

| Item | Basis |
|---|---|
| SRAM_A2 `0x40000–0x73FFF` is contiguous with SHARED_SRAM `0x74000–0xF3FFF`; FES1 at `0x48c00–0x7f700` (BSS to `0x7ff70`) fits; FEL scratchpad `0xee800` | A733 UM p.25; `xfel version` |
| FES1 returns to FEL (`mov pc, lr`) after `init dram ok`; the USB device does not re-enumerate | Hardware |
| CPU0 AArch64 RVBAR `0x08001004/0x08001008`; RMR warm reset from FEL (AArch32) into AArch64 works | A733 UM p.270/277; hardware |
| Touching DRAM before it is initialized hangs the bus, and FEL with it | Hardware |
| WDT0 at 0x02050000: max interval 16 s (DCXO/750). FES1 takes about 14.5 s, leaving little margin | A733 UM p.379–381; hardware |
| With no boot media, any reset (WDT0) lands back in FEL | Hardware |

## Debug options

- `--watchdog SEC`: enable WDT0 during FES1 and use the specified interval after DRAM training.
- `--keep-watchdog`: leave WDT0 running across the jump to BL31. Firmware must service or disable it to prevent reset.
- `--uart-hello`: bring up UART0 (CCU gate, PB9/PB10, 115200) with `write32` and print a line.
- `--probe-dram`: after FES1, write/read one word at each load address.
- `--stop-after hello|fes1|probe|load`: stop after that step.
- `--reset-to-fel`: write the RTC FEL flag (`GP_DATA_REG2` 0x07090108 = `0x5AA5A55A`, the vendor `rtc_set_fel_flag()`) once FES1 is back and again before the jump. Vendor BOOT0 checks and clears it ~100 ms after reset ("eraly jump fel") and enters BROM FEL even when a bootable SD card is inserted, so watchdog resets and Shell `reset` land in FEL. It must not be set before FES1: FES1 shares BOOT0's code, consumes the flag and then never answers FEL. `--watchdog` also covers FES1 (16 s, FES1 takes ~13.5 s); if FES1 hangs the board boots from its boot medium. **Caveat (2026-12-06):** FES1 sometimes retrains DRAM Pstate 0 (1800 MHz) up to three times and then takes ~21 s; the watchdog resets the board mid-FES1, without an SD card it comes straight back in BROM FEL, the script takes that for "FES1 returned" and the DRAM write of the monitor fails with `usb bulk send error`. A watchdog left armed by such a failed run keeps resetting the board every ~17 s (disable it with `xfel write32 0x2050014 0x16aa0000`). If that happens, boot without `--watchdog`.

### Getting back to FEL with a vendor SD image inserted

Every reset boots BOOT0 → vendor u-boot → Linux. From Linux, `sudo reboot efex` makes the kernel set the same RTC flag, and the board comes back in FEL. Vendor u-boot's "usb burn from boot" window (1f3a:efe8, bcdDevice ff.ff, ~0.6 s) does not accept an `xfel` request as its handshake. The RTC flag does not survive a power cycle without an RTC battery.

`--console` is the board UART as a TCP stream (for example a ser2net port), read with `ncat --recv-only`: FES1 printing "init dram ok" there is the signal that it is about to return. With stdin at EOF a plain `ncat` disconnects at once.

## Open issues

1. **PSCI SYSTEM_RESET hangs** in the vendor BL31 until the SCP has been started (edk2 itself resets through the watchdog). BL31 completes SYSTEM_RESET / SYSTEM_OFF by sending the SCP a request and waiting in WFI, and it starts the SCP only on the SiP call ARM_SVC_ARISC_STARTUP (0x8000FF10, x1 = device tree address). Vendor u-boot issues it before the kernel; `SunxiScpDxe` issues it at ExitBootServices (2026-12-07: with BOOT0 from UFS, Windows `.reboot` resets the board). Not verified for FEL boots, where `scp_base` 0x4b000000 is an assumption. PSCI SYSTEM_OFF is untested.
2. **DRAM size**: FES1 prints it on the UART but where it stores it is unknown, so `--dram-mb` is given by hand.
3. FES1 trains DRAM and then never answers FEL again (the device stays enumerated, every transfer times out) whenever RTC `GP_DATA_REG3`/`7` hold the values a Linux reboot leaves (0xa301 / 0x2; FES1 prints them as `rtc[3]`/`rtc[7]`). 27 of 27 runs with them zero returned, 3 of 3 with them set did not. The loader clears both before FES1; what they mean is unknown.
