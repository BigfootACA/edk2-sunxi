# 安全启动、OP-TEE、fTPM 与 Capsule 升级状态矩阵

> [English](../../en/status/security-optee.md) | 中文

返回 [README.zh.md](../../../README.zh.md)。

## 功能与组件状态表

| 功能 | 源码路径 / 产物 | 状态 | 说明与已验证边界 |
|---|---|---|---|
| **OP-TEE BL32 核心（`out/<board>/optee.bin`）** | `optee_os/`、`patches/optee_os/`、`tools/mk_optee_item.sh`、[docs/zh/optee.md](../optee.md) | ✅ 构建与 A7Z FEL 验证 | `build.sh` 默认编译（`732,672 B`，含 4 KiB 全志头部；加载地址 `0x48200000`，入口 `0x48201000`）并自动打入 A7Z、CM-A7 与 Cubie A7A 的 `boot_package.fex` 及各介质 `.img` 镜像 |
| **StandaloneMM 持久化 UEFI NV 变量** | `Platform/Common/StandaloneMm/SunxiStandaloneMm.{dsc,fdf}`、`OpteeStmmDxe/`、`OpteeRawFs/` | ✅ A7Z FEL 验证 | 通过 OP-TEE REE FS 落盘至 `15.5–16 MiB`（512 KiB，A7Z / A7A 位于 UFS LU0、CM-A7 位于板载 eMMC `sdc2`）实现跨重启持久化；不提供 RPMB 防回滚保护 |
| **Microsoft 参考 fTPM 2.0（CRB）** | `optee_ftpm/`、`ms-tpm-20-ref/`、`Tpm2DeviceLibOpteeCrb/` | ✅ A7Z FEL 验证 | 以 OP-TEE Early TA 形式内嵌；通过 `TPM2` ACPI 表与 `sunxi_optee`（`RADXA040`）暴露给 Windows |
| **UEFI Secure Boot 安全启动** | `Platform/Common/SecureBootKeys/`、`SecureBootClearApp/` | 🚧 部分验证 | 内置 9 份可解析 DER 默认证书但不自动注册；已接通 StMM 鉴权变量校验与 DXE 签名检查；生产环境 PK/KEK/db 录入策略交由用户决定 |
| **Capsule-on-Disk 与 FMP / ESRT 升级** | `Silicon/Allwinner/Library/SunxiBootPackageFmpDeviceLib/`、`tools/sunxi_capsule.py` | 🟡 实验性（主机验证） | 支持使用 EDK II **测试密钥**（可通过 `SUNXI_FMP_CERT` 替换）生成并校验面向磁盘 `boot_package.fex`（`12–15.5 MiB` 窗口内）的签名升级包；仅单槽更新，跨复位运行时 `UpdateCapsule`（Windows Update 通道）尚未实现 |
| **SI Policy 签名助手** | `tools/sign_sipolicy.py` | ✅ 主机已测 | 面向 Windows 代码完整性（Code Integrity / SiPolicy）流程的辅助工具 |
