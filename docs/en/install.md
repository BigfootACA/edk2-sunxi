# Firmware Installation Guide

> English | [中文](../zh/install.md)

Back to [README](../../README.md).

> [!WARNING]
> **Development Firmware**: Verify your exact board model and DRAM variant before flashing. On `radxa-cm-a7`, the default `BOOT0` uses `dram_para2` (8 GiB CXMT LPDDR5); other DRAM configurations require matching vendor parameters. Keep USB FEL recovery available whenever updating onboard storage.

## Firmware Storage Layout (Reserved Region)

On block media (`sd`, `emmc`, `ufs`), Allwinner's boot ROM and BL31 load firmware from fixed sector offsets at the start of the disk (defined in [tools/sunxi/media.py](../../tools/sunxi/media.py)):

| Medium | `BOOT0` File | `BOOT0` Offset | `boot_package.fex` Offset | Max Package Window |
|---|---|---|---|---|
| `sd` / `emmc` | `boot0_sdcard.bin` | Sector `256` (`128 KiB`) | Sector `24576` (`12 MiB`) | `3.5 MiB` (`12 – 15.5 MiB`) |
| `ufs` | `boot0_ufs.bin` | Sector `2064` (`1032 KiB`, 512 B sectors) | Sector `24576` (`12 MiB`) | `3.5 MiB` (`12 – 15.5 MiB`; OP-TEE rawfs uses `15.5 – 16 MiB`) |
| `spinor` | `boot0_spinor.bin` | `0` | Sector `512` (`256 KiB`) | Up to flash size (`16 MiB`) |

> [!IMPORTANT]
> When partitioning an SD, eMMC, or UFS disk with GPT, start the first partition at **>= 16 MiB** (512-byte sector `32768` or later). This keeps both the GPT header (`0 – 17 KiB`) and all partitions completely outside the firmware slots.

---

## Method 1: Booting via USB FEL & Flashing Onboard Storage

Use USB FEL when bringing up a blank board, recovering from a broken firmware flash, or flashing onboard UFS/eMMC without removing storage.

### 1. Download or Build Firmware

Download and extract the board archive from [edk2-sunxi Releases (`dev`)](https://github.com/BigfootACA/edk2-sunxi/releases/tag/dev) (e.g. `edk2-radxa-cubie-a7z-<YY.MM.DD.NN>.7z` or `edk2-radxa-cm-a7-<YY.MM.DD.NN>.7z`; each archive contains complete `RELEASE/` and `DEBUG/` subdirectories with OP-TEE BL32 embedded in `boot_package.fex` and all `.img` files), or build locally via `./build.sh -d <board> -r RELEASE`.

### 2. Boot `edk2-sunxi` in RAM over USB FEL

1. Connect the board's USB OTG port and serial console to your host and put the board into USB FEL mode.
2. Run the FEL loader from the extracted bundle (or repository root) using `xfel`. Example for 4 GiB Radxa Cubie A7Z:

```sh
out=out/radxa-cubie-a7z   # or extracted RELEASE/ directory
# When using an extracted .7z archive, pass components/<file> for fd and boot0.
python3 "$out/fel/sunxi_fel_boot.py" \
    --fd "$out/RadxaCubieA7Z_EFI.fd" \
    --fes1 "$out/fel/fes1.bin" \
    --boot0 "$out/boot0_sdcard.bin" \
    --monitor "$out/fel/monitor.bin" \
    --scp "$out/fel/scp.bin" \
    --optee "$out/fel/optee.bin" \
    --dram-mb 4096 --bl33-el2 --fes1-dram-para 0x7fb20 \
    --watchdog 16 --console "<uart-host> <uart-port>"
```

- For Radxa CM-A7 (8 GiB), use `RadxaCMA7_EFI.fd`, CM-A7's `boot0_sdcard.bin`, and `--dram-mb 8192`.
- OP-TEE BL32 (StMM + fTPM) is built and bundled by default (`$out/fel/optee.bin` and embedded in `boot_package.fex` / `*.img`; see [docs/en/optee.md](optee.md)). Omit `--optee` only when testing a `--no-optee` build.
- Add `--dry-run` first to verify all paths and commands. See [tools/fel/README.md](../../tools/fel/README.md) for complete FEL options.

### 3. Enter EDK II USB Mass Storage Mode & Write Firmware to Onboard Storage

Once `edk2-sunxi` boots via FEL:

1. Open **USB Storage Device** in UEFI (press hotkey `m` during boot, select **USB Storage Device** in the UEFI Boot Manager, or run `UsbStorageDeviceApp` from the UEFI Shell) and export the target onboard disk (UFS / eMMC / SD) to the host.
2. On the Linux host, write `BOOT0` and `boot_package.fex` safely to the exported block device using `flash.sh` (it writes only the two firmware slots and leaves the partition table and the partitions intact; a disk with a partition or a mounted file system in the way is refused):

```sh
sudo bash "$out/flash.sh" ufs /dev/sdX "$out"   # or: emmc / sd
```

3. You can immediately proceed to partition the disk and install Windows (see the [windows-sunxi Installation Guide](https://github.com/BigfootACA/windows-sunxi/blob/main/docs/en/install.md)) before ejecting and rebooting.

---

## Method 2: Writing `edk2-sunxi` to a Partitioned Disk or Offline Image

When preparing a microSD card, removable drive, or raw `.img` file on a host computer:

1. Create a GPT partition table on the target disk or raw image, starting the first partition at **>= 16 MiB** (sector `32768`).
2. Write only the `BOOT0` and `boot_package.fex` firmware slots with `flash.sh` (works on both block devices and raw `.img` files):

```sh
bash "$out/flash.sh" sd /path/to/disk-or-image.img "$out"
```

Each release archive contains `RELEASE/` and `DEBUG/` directories with directly `dd`-flashable media images (`sd.img`, `emmc.img`, `ufs.img`, `spinor.img`), `flash.sh`, `fel/`, and a `components/` subfolder holding non-`dd` binaries (`*_EFI.fd`, `boot0_*.bin`, `boot_package.fex`, `optee.bin`, `AcpiDtDxe.efi`). `flash.sh` automatically locates files in either the root or `components/`.

```sh
python3 "$out/sunxi_media.py" layout --media sd --boot0 "$out/boot0_sdcard.bin" --package "$out/boot_package.fex"
```

> [!NOTE]
> The prebuilt `<medium>.img` files (`sd.img`, `emmc.img`, `ufs.img`) contain raw firmware slots starting from sector 0 **without** a GPT partition table; writing them with `dd` overwrites sector 0 (any existing partition table). Prefer `flash.sh` whenever preserving a GPT partition table or writing firmware onto a partitioned disk/image.

For SPI NOR (`spinor`), write `spinor.img` or use `flash.sh spinor /dev/mtdN "$out"` on Linux.

## Next Step: Installing Windows on ARM64

After `edk2-sunxi` is installed, follow the **[windows-sunxi Installation Guide](https://github.com/BigfootACA/windows-sunxi/blob/main/docs/en/install.md)** to partition the disk, deploy Windows on ARM64 (e.g. with [Droid-VM/wintool](https://github.com/Droid-VM/wintool)), and inject the `windows-sunxi` drivers.
