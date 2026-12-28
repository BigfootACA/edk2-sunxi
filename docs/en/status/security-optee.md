# Security, OP-TEE, fTPM & Capsule Update Status Matrix

> English | [中文](../../zh/status/security-optee.md)

Back to [README](../../../README.md).

## Feature & Component Matrix

| Feature | Source Path / Artifacts | Status | Notes & Verified Boundaries |
|---|---|---|---|
| **OP-TEE BL32 Core (`out/<board>/optee.bin`)** | `optee_os/`, `patches/optee_os/`, `tools/mk_optee_item.sh`, [docs/en/optee.md](../optee.md) | ✅ Build & A7Z FEL verified | Built by default in `build.sh` (`732,672 B` wrapped with 4 KiB Allwinner header; load `0x48200000`, entry `0x48201000`) and embedded into `boot_package.fex` & all media `.img` files for A7Z, CM-A7, and Cubie A7A |
| **StandaloneMM Persistent UEFI NV Variables** | `Platform/Common/StandaloneMm/SunxiStandaloneMm.{dsc,fdf}`, `OpteeStmmDxe/`, `OpteeRawFs/` | ✅ A7Z FEL verified | Persists UEFI variables across Windows reboots via OP-TEE REE FS (`15.5–16 MiB`, 512 KiB on A7Z/A7A UFS LU0 and CM-A7 eMMC `sdc2`); no RPMB rollback protection |
| **Microsoft Reference fTPM 2.0 (CRB)** | `optee_ftpm/`, `ms-tpm-20-ref/`, `Tpm2DeviceLibOpteeCrb/` | ✅ A7Z FEL verified | Embedded as OP-TEE Early TA; exposed to Windows via `TPM2` ACPI table + `sunxi_optee` (`RADXA040`) |
| **UEFI Secure Boot** | `Platform/Common/SecureBootKeys/`, `SecureBootClearApp/` | 🚧 Partially verified | Ships 9 parseable DER default certificates without automatic enrollment; StMM authenticated variable verification + DXE signature check wired; production PK/KEK/db enrollment policy left to user |
| **Capsule-on-Disk & FMP / ESRT Update** | `Silicon/Allwinner/Library/SunxiBootPackageFmpDeviceLib/`, `tools/sunxi_capsule.py` | 🟡 Experimental (host-verified) | Generates & verifies signed test capsules targeting on-disk `boot_package.fex` (within 12–15.5 MiB window) using EDK II **test keys** (`SUNXI_FMP_CERT` overrides). Single-slot only; runtime `UpdateCapsule` across reset (Windows Update) is not yet implemented |
| **SI Policy Signing Helper** | `tools/sign_sipolicy.py` | ✅ Host-tested | Helper for Windows Code Integrity / SiPolicy workflows |
