# Building the OP-TEE payload by hand

> English | [中文](../zh/optee.md)

Back to [README](../../README.md).

The standard [firmware build](../../README.md) builds this BL32 payload and
puts it into the boot package (`./build.sh --no-optee` leaves it out). The
steps below build it alone. It combines OP-TEE, the Microsoft reference fTPM
trusted application and an EDK II StandaloneMM (StMM) image for UEFI
variables.

The [A7Z device tree](../../Platform/Radxa/CubieA7Z/DeviceTree/radxa-cubie-a7z-uefi.dts)
and [Cubie A7A device tree](../../Platform/Radxa/CubieA7A/DeviceTree/radxa-cubie-a7a-uefi.dts)
use a 512 KiB raw area on UFS LU0 (and [CM-A7](../../Platform/Radxa/CMA7/DeviceTree/radxa-cm-a7-uefi.dts)
on eMMC `sdc2`), from 15.5 MiB inclusive to 16 MiB
exclusive. Verify the layout before running this configuration. The
storage uses the OP-TEE REE file system without RPMB rollback protection.
Changing or clearing it can affect TPM identity and stored variables.

## Build

Run the A7Z firmware build first. This builds BaseTools and applies the
project patches. The following commands use Bash on a Linux x86-64 host,
the AArch64 GNU cross toolchain, OpenSSL and the OP-TEE build dependencies
including Python's `pyelftools`, `cryptography` and `pycryptodomex`.
Use the same shell for all steps, starting at the repository root.

Build the EDK II management image in a subshell.

```bash
(
    export WORKSPACE="$PWD" PACKAGES_PATH="$PWD:$PWD/edk2"
    export EDK_TOOLS_PATH="$PWD/edk2/BaseTools" GCC_AARCH64_PREFIX=aarch64-linux-gnu-
    source edk2/edksetup.sh
    build -a AARCH64 -t GCC -b RELEASE -n 8 -p Platform/Common/StandaloneMm/SunxiStandaloneMm.dsc
)
```

Build the OP-TEE core once to generate the Arm64 TA development kit,
then build the fTPM against that kit. Keep the same output directory
and configuration when rebuilding the core.

```bash
O="$PWD/out/optee-build"
mkdir -p "$O"
core=(-C optee_os -j8 O="$O/optee" PLATFORM=sunxi PLATFORM_FLAVOR=sun60i_a733
      CFG_ARM64_core=y CROSS_COMPILE64=aarch64-linux-gnu-
      CROSS_COMPILE_core=aarch64-linux-gnu- ta-targets=ta_arm64
      CFG_FTPM_CRB=y CFG_FTPM_CRB_NV_DEFERRED=y CFG_REE_FS=y CFG_RPMB_FS=n)
make "${core[@]}"
make -C optee_ftpm -j8 CROSS_COMPILE=aarch64-linux-gnu- \
    TA_DEV_KIT_DIR="$O/optee/export-ta_arm64" CFG_MS_TPM_20_REF="$PWD/ms-tpm-20-ref" \
    CFG_FTPM_TA_TEE_STORAGE_ID=TEE_STORAGE_PRIVATE_REE CFG_FTPM_NV_DEFER_CRB=y O="$O/ftpm"
```

Embed the fTPM as an early TA and the StMM image as a secure partition.
Wrap the resulting core with the 4 KiB Allwinner header expected by BL31.

```bash
make "${core[@]}" CFG_EARLY_TA=y \
    EARLY_TA_PATHS="$O/ftpm/bc50d971-d4c9-42c4-82cb-343fb7f37896.stripped.elf" \
    CFG_STMM_PATH="$PWD/Build/SunxiStandaloneMm/RELEASE_GCC/FV/BL32_AP_MM.fd"
tools/mk_optee_item.sh "$O/optee/core/tee-raw.bin" out/optee.bin
```

The result is `out/optee.bin`. The wrapper leaves existing boot packages
and disk images unchanged. To check the payload with the [FEL loader](../../tools/fel/README.md),
add `--optee out/optee.bin` to its dry run. The wrapper's default load
address is 0x48200000 and the core starts at 0x48201000.
