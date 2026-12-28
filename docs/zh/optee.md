# 单独构建 OP-TEE 载荷（BL32）

> [English](../en/optee.md) | 中文

常规 [固件构建](../../README.zh.md) 默认会构建该 `BL32` 载荷并放入 `boot_package.fex`（用 `./build.sh --no-optee` 可去掉）。本文档说明如何单独构建它（`out/optee.bin`）：集成 OP-TEE 核心、微软参考 fTPM 2.0 可信应用（Early TA）以及用于持久化 UEFI 变量的 EDK II StandaloneMM（StMM）。

[A7Z 设备树](../../Platform/Radxa/CubieA7Z/DeviceTree/radxa-cubie-a7z-uefi.dts) 与 [Cubie A7A 设备树](../../Platform/Radxa/CubieA7A/DeviceTree/radxa-cubie-a7a-uefi.dts) 在 UFS LU0 上预留了 `15.5 MiB`（含）至 `16 MiB`（不含）的 `512 KiB` 原始存储区（[CM-A7 设备树](../../Platform/Radxa/CMA7/DeviceTree/radxa-cm-a7-uefi.dts) 则位于板载 eMMC `sdc2`）。启用前请确认磁盘分区未与该区间重叠（建议首个分区从 `16 MiB` 起）。该存储基于 OP-TEE REE FS，不含 RPMB 防回滚保护；清空或覆盖该区域将影响 fTPM 身份与已保存的 UEFI 变量。

## 构建步骤

请先完成一次 A7Z 常规固件构建（以编译 `BaseTools` 并应用项目补丁）。以下命令在 Linux x86-64 主机的同一个 Bash 会话中、从仓库根目录执行，依赖 AArch64 GNU 交叉工具链、OpenSSL 及 Python 包 `pyelftools`、`cryptography`、`pycryptodomex`。

### 1. 构建 EDK II StandaloneMM（StMM）镜像

```bash
(
    export WORKSPACE="$PWD" PACKAGES_PATH="$PWD:$PWD/edk2"
    export EDK_TOOLS_PATH="$PWD/edk2/BaseTools" GCC_AARCH64_PREFIX=aarch64-linux-gnu-
    source edk2/edksetup.sh
    build -a AARCH64 -t GCC -b RELEASE -n "$(nproc)" -p Platform/Common/StandaloneMm/SunxiStandaloneMm.dsc
)
```

### 2. 构建 OP-TEE 核心（生成 TA SDK）与 fTPM 2.0 TA

```bash
O="$PWD/out/optee-build"
mkdir -p "$O"
core=(-C optee_os -j"$(nproc)" O="$O/optee" PLATFORM=sunxi PLATFORM_FLAVOR=sun60i_a733
      CFG_ARM64_core=y CROSS_COMPILE64=aarch64-linux-gnu-
      CROSS_COMPILE_core=aarch64-linux-gnu- ta-targets=ta_arm64
      CFG_FTPM_CRB=y CFG_FTPM_CRB_NV_DEFERRED=y CFG_REE_FS=y CFG_RPMB_FS=n)
make "${core[@]}"
make -C optee_ftpm -j"$(nproc)" CROSS_COMPILE=aarch64-linux-gnu- \
    TA_DEV_KIT_DIR="$O/optee/export-ta_arm64" CFG_MS_TPM_20_REF="$PWD/ms-tpm-20-ref" \
    CFG_FTPM_TA_TEE_STORAGE_ID=TEE_STORAGE_PRIVATE_REE CFG_FTPM_NV_DEFER_CRB=y O="$O/ftpm"
```

### 3. 嵌入 Early TA 与 StMM 并封装 4 KiB 全志头

```bash
make "${core[@]}" CFG_EARLY_TA=y \
    EARLY_TA_PATHS="$O/ftpm/bc50d971-d4c9-42c4-82cb-343fb7f37896.stripped.elf" \
    CFG_STMM_PATH="$PWD/Build/SunxiStandaloneMm/RELEASE_GCC/FV/BL32_AP_MM.fd"
tools/mk_optee_item.sh "$O/optee/core/tee-raw.bin" out/optee.bin
```

输出文件为 `out/optee.bin`（不改动已有 `boot_package.fex` 或磁盘镜像）。可通过 [FEL 引导器](../../tools/fel/README.md) 传入 `--optee out/optee.bin` 进行 dry-run 校验或内存加载。默认加载地址为 `0x48200000`，OP-TEE 核心入口位于 `0x48201000`。
