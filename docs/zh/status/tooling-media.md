# 打包、刷写与救砖工具链状态矩阵

> [English](../../en/status/tooling-media.md) | 中文

返回 [README.zh.md](../../../README.zh.md)。

## 工具与测试状态表

| 工具 / 组件 | 源码路径 | 状态 | 验证摘要 |
|---|---|---|---|
| **统一板级构建脚本** | `build.sh`、`configs/*.conf`、`configs/soc/a733.conf` | ✅ 已验证 | 支持构建 `radxa-cubie-a7z`、`radxa-cm-a7` 与 `radxa-cubie-a7a` 的 `DEBUG` / `RELEASE` 固件；幂等应用 `patches/` 并按 SHA-256 校验拉取厂商固件包 |
| **子模块补丁应用脚本** | `scripts/patch.sh`、`patches/` | ✅ 已验证 | 覆盖 4 个带补丁子模块（`edk2`、`optee_os`、`optee_ftpm`、`optee_client`，共 24 个文件）；重复执行幂等无副作用 |
| **FD 后处理与校验工具** | `tools/sunxi_fd_post.py` | ✅ 已验证 | 写入全志 U-Boot 兼容 FD 头部并校验 DTB 与头部完整性（A7Z、CM-A7 与 Cubie A7A 各目标 `check` 全部通过） |
| **TOC1 启动包工具** | `tools/sunxi_package.py`、`tools/sunxi/toc1.py` | ✅ 已验证 | 解包/重打包/校验 `boot_package.fex`，强制检查 `3.5 MiB` 磁盘窗口（`12–15.5 MiB`），拒绝畸形 FD、重复关键项或区段重叠 |
| **多介质镜像构建工具** | `tools/sunxi_media.py`、`tools/sunxi/media.py` | ✅ 已验证 | 生成 `sd.img`、`emmc.img`、`ufs.img` 与 `spinor.img`，严格校验各槽位偏移与不重叠约束 |
| **安全槽位刷写脚本** | `tools/flash.sh` | ✅ 已验证 | 写入前检查包大小。默认还核对 GPT 主表头和分区项 CRC，拒绝覆盖 GPT 元数据或已有分区。 |
| **CM-A7 `BOOT0` DRAM 补丁工具** | `tools/boot0_dram.sh` | ✅ 已验证 | 将 Radxa `sys_config.fex` 中固定的 `dram_para2`（CXMT 8 GiB LPDDR5）参数注入 `BOOT0` |
| **USB FEL 内存引导与恢复工具** | `tools/fel/sunxi_fel_boot.py`、`tools/fel/a7z_recover.py`、`tools/fel/rmr64.S`、[tools/fel/README.md](../../../tools/fel/README.md) | ✅ 已验证 | 通过 USB FEL 直接在内存中引导 `*_EFI.fd`（可选 `--optee out/optee.bin`），日常用于 A7Z 与 CM-A7 调试恢复 |
| **Capsule 生成与校验工具** | `tools/sunxi_capsule.py` | ✅ 主机已测 | 默认用 `fmp_version` 核对包内 FD，再检查签名、板型 GUID、版本、最低支持版本和载荷。 |
| **主机测试** | `tools/tests/`、`AcpiDtDxe/Tests/` | ✅ 已验证 | 运行 `bash tools/ci/run-host-tests.sh`。厂商样本测试使用 A7Z 缓存或 `SUNXI_VENDOR_DIR`。设备树覆盖层测试需要 `dtc`、`fdtoverlay`、`fdtget` 和 libfdt 开发文件。 |
