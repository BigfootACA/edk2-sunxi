# Packaging, Flashing & Recovery Tooling Status Matrix

> English | [中文](../../zh/status/tooling-media.md)

Back to [README](../../../README.md).

## Tooling & Test Matrix

| Tool / Component | Source Path | Status | Verification Summary |
|---|---|---|---|
| **Unified Board Builder** | `build.sh`, `configs/*.conf`, `configs/soc/a733.conf` | ✅ Verified | Builds `DEBUG` & `RELEASE` for `radxa-cubie-a7z` and `radxa-cm-a7`; applies `patches/` idempotently and fetches SHA-256-verified vendor packages |
| **Submodule Patch Runner** | `scripts/patch.sh`, `patches/` | ✅ Verified | Covers 4 patched submodules (`edk2`, `optee_os`, `optee_ftpm`, `optee_client`; 24 files); repeated runs are idempotent no-ops |
| **FD Post-Processor & Checker** | `tools/sunxi_fd_post.py` | ✅ Verified | Stamps Allwinner U-Boot-compatible FD header and validates DTB/header integrity (`check` passes on all 4 board/target builds) |
| **TOC1 Boot Package Tool** | `tools/sunxi_package.py`, `tools/sunxi/toc1.py` | ✅ Verified | Unpacks/repacks/verifies `boot_package.fex`, enforces `3.5 MiB` disk window (`12–15.5 MiB`), rejects malformed FDs/duplicate critical items/overlaps |
| **Multi-Medium Image Builder** | `tools/sunxi_media.py`, `tools/sunxi/media.py` | ✅ Verified | Generates `sd.img`, `emmc.img`, `ufs.img`, and `spinor.img` with strict offset & overlap validation |
| **Safe Offset Flasher** | `tools/flash.sh` | ✅ Verified | Writes only `BOOT0` and `boot_package.fex` slots with interactive confirmation; refuses oversized packages before writing any byte |
| **CM-A7 `BOOT0` DRAM Patcher** | `tools/boot0_dram.sh` | ✅ Verified | Injects pinned `dram_para2` CXMT 8 GiB LPDDR5 parameters from Radxa `sys_config.fex` into `BOOT0` |
| **USB FEL Loader & Recovery** | `tools/fel/sunxi_fel_boot.py`, `tools/fel/a7z_recover.py`, `tools/fel/rmr64.S`, [tools/fel/README.md](../../../tools/fel/README.md) | ✅ Verified | Boots `*_EFI.fd` (and optional `--optee out/optee.bin`) directly in RAM over USB FEL; used daily on A7Z & CM-A7 |
| **Capsule Generator & Verifier** | `tools/sunxi_capsule.py` | ✅ Host-tested | Computes monotonic `fmp_version`, generates and host-verifies FMP capsules for both boards |
| **Host Unit Test Suite** | `tools/tests/` (`test_{capsule,fd_post,media,packaging,toc1}.py`) | ✅ 78/78 PASS | Runs via `python3 -I -m unittest discover -s tools/tests -v` (~5.5 s, including vendor sample verification when `SUNXI_VENDOR_DIR` is present) |
