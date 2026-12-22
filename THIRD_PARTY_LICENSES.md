# Licenses and Third-Party Notices

This document summarizes the licenses and corresponding source locations for
the components distributed in `edk2-sunxi` firmware archives.

## `edk2-sunxi` Platform, Silicon, and Tools

- **License**: GNU General Public License v2.0 or later (`GPL-2.0-or-later`),
  see `LICENSE` in the root of this archive / repository.
  Files derived from upstream EDK II retain the `BSD-2-Clause-Patent` license,
  see `LICENSE.BSD-2-Clause-Patent`.
- **Source**: <https://github.com/BigfootACA/edk2-sunxi>

## Upstream Open-Source Components

- **TianoCore EDK II (`edk2`)**: `BSD-2-Clause-Patent` (see `licenses/LICENSE.edk2`).
  Source: <https://github.com/tianocore/edk2> (patches in `patches/edk2/`)
- **OP-TEE OS (`optee_os`)**: `BSD-2-Clause` (see `licenses/LICENSE.optee_os`).
  Source: <https://github.com/OP-TEE/optee_os> (patches in `patches/optee_os/`)
- **OP-TEE fTPM TA (`optee_ftpm`)**: MIT / BSD (see `licenses/LICENSE.optee_ftpm`).
  Source: <https://github.com/OP-TEE/optee_ftpm> (patches in `patches/optee_ftpm/`)
- **Microsoft Reference TPM 2.0 (`ms-tpm-20-ref`)**: BSD-3-Clause (see `licenses/LICENSE.ms-tpm-20-ref`).
  Source: <https://github.com/microsoft/ms-tpm-20-ref>
- **OP-TEE Client (`optee_client`, optional host/Linux rawfs supplicant)**: `BSD-2-Clause`.
  Source: <https://github.com/OP-TEE/optee_client> (patches in `patches/optee_client/`)

## Vendor Boot Binaries (Allwinner / Radxa BSP)

The firmware images and `fel/` loader bundle include Allwinner SoC early boot
binaries (`boot0_*.bin`, `monitor.bin` / BL31, `scp.bin`, and `fes1.bin`)
fetched from Radxa's public A733 BSP packages and embedded into
`boot_package.fex` and `<medium>.img` so the resulting images are directly
bootable. Exact upstream package URLs and SHA-256 checksums are recorded in
`configs/soc/a733.conf` and `configs/<board>.conf` in the `edk2-sunxi`
repository.
