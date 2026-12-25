# edk2-sunxi

> [English](README.md) | 中文

面向全志（Allwinner / `sunxi`）ARM64 平台的 UEFI / ACPI 固件，基于 [EDK II](https://github.com/tianocore/edk2) 构建。

配套 Windows on ARM64 驱动仓库：**[windows-sunxi](https://github.com/BigfootACA/windows-sunxi)**（按 `AcpiDtDxe` 生成的 IP 块 ACPI `_HID` 与 `_DSD` 属性绑定硬件）。

全志 A733（`sun60iw2`）移植保留厂商的 `BOOT0`、`BL31` 与 `SCP` 启动阶段，将原 U-Boot（BL33）载荷替换为 AArch64 UEFI 固件镜像（`*_EFI.fd`），并通过板级与 SoC 设备树同时驱动 UEFI 阶段外设及运行期 ACPI 表生成器（`AcpiDtDxe`）。

> [!WARNING]
> **正在积极开发中**：本固件仍处于持续开发与适配阶段。刷写前请务必核对开发板型号与内存颗粒版本、备份原有存储数据，并确保具备 USB FEL 救砖环境。

## 下载

每次提交会自动通过 GitHub Actions 构建并发布滚动开发版固件包：

- **最新滚动开发版**：[GitHub Releases (`dev`)](https://github.com/BigfootACA/edk2-sunxi/releases/tag/dev)（`edk2-radxa-cubie-a7z-<YY.MM.DD.NN>.7z`、`edk2-radxa-cm-a7-<YY.MM.DD.NN>.7z`、`edk2-radxa-cubie-a7a-<YY.MM.DD.NN>.7z` 及 `.sha256` 校验文件，每个 `.7z` 均同时包含完整的 `RELEASE/` 与 `DEBUG/` 全部 target，且 `boot_package.fex` 与 `sd.img`/`emmc.img`/`ufs.img`/`spinor.img` 已内嵌 OP-TEE BL32）
- **全部发布版本**：[GitHub Releases](https://github.com/BigfootACA/edk2-sunxi/releases)

完整的 USB FEL 引导、安全槽位刷写与磁盘偏移说明请参阅 **[固件安装指南](docs/zh/install.md)**。

---

## 支持的开发板与 SoC 家族

| 开发板 / 家族 | 构建目标 | 实机验证配置 | 状态 |
|---|---|---|---|
| **Radxa Cubie A7Z**（`sun60iw2`） | `radxa-cubie-a7z` | 全志 A733（2× A76 + 6× A55），4 GiB LPDDR5，UFS，microSD，HDMI，USB-C | ✅ 已启动 Windows 11 ARM64（EL2 / Hyper-V） |
| **Radxa CM-A7**（`sun60iw2`） | `radxa-cm-a7` | 全志 A733，8 GiB CXMT LPDDR5（`dram_para2`），eMMC，CM5 兼容底板 | ✅ 已启动 Windows 11 ARM64 |
| **Radxa Cubie A7A**（`sun60iw2`） | `radxa-cubie-a7a` | 全志 A733，12 GiB LPDDR5，UFS，GMAC 有线网卡，HDMI，USB-C，MIPI CSI | 🚧 已启动 Windows 11 ARM64（适配推进中） |
| **sun55i / sun65i / sun50i** | — | A523/A527/T527、A333/T536、H616/H618 | ⏳ 规划中（通用 `Silicon/Common` 与 `AcpiDtDxe` 框架已就绪） |

> **开发阶段固件提示：** 刷写前请务必核对板型与内存颗粒版本。CM-A7 构建复用 Cubie A7Z 的 `BOOT0`，并按 [configs/radxa-cm-a7.conf](configs/radxa-cm-a7.conf) 注入 `dram_para2` 内存参数；其他内存版本需匹配对应厂商参数段。构建脚本会为配置中的所有介质生成镜像（`sd`/`emmc`/`ufs`/`spinor`），但生成镜像本身不代表每块板子的每种启动介质都已实机验证。

---

## 固件与平台状态矩阵

图例：✅ A733（A7Z / CM-A7）已实机验证 · 🚧 进行中 / 部分验证 · 🟡 仅构建 / 实验性 · ⏳ 规划中

| 子系统 | 核心模块 | 功能范围与进展摘要 | 状态 | 详细矩阵 |
|---|---|---|---|---|
| **核心启动、CPU 与平台基础** | `SunxiPlatformLib`、`SunxiCcuDxe`、`SunxiPinctrlDxe`、`Sun60iCpuPllDxe`、`Sun60iPckDxe`、`SunxiDramParaDxe`、`SunxiWatchdogDxe`、`SunxiCeRngDxe`、`SmbiosDtDxe` | BL31/SCP 交接、EL2 启动（Hyper-V/VBS）、BOOT0 DRAM 参数写回（`14.0 s → 4.3 s`）、PSCI/GIC/Timer、CCU/Pinctrl/PCK/PLL、看门狗、CE 硬件随机数、SMBIOS | ✅ | [状态矩阵](docs/zh/status/core-boot.md) |
| **ACPI 与设备树生成器（`AcpiDtDxe`）** | `AcpiDtDxe`（30+ 生成器模块） | 运行期 DT→ACPI 表生成（`FADT`、`MADT`、`GTDT`、`MCFG`、`SPCR`、`DBG2`、`TPM2`、`CSRT`、`PPTT`、`DSDT`）、`ACPI\RADXA001`–`RADXAA00` IP 块与 `_DSD`、`ACPI000E` RTC、6 温区（含 `_PSV`/`_CRT`） | ✅ | [状态矩阵](docs/zh/status/acpi-dt.md) |
| **存储、PCIe 与 USB** | `Sun60iUfsGlueDxe`、`DwUfsPhyLib`、`SunxiSmhcDxe`、`SunxiPcieDxe`、`DwUsb3Dxe`、`Sun60iComboPhyDxe`、`InventraUsbDxe`、`TcpciDxe`、`FastbootPlatformDxe` | UFS 启动（A7Z）、SD/eMMC 启动（CM-A7/A7Z；1.8 V UHS-I/HS200 调优中）、PCIe ECAM + NVMe、DWC3 USB3、MUSB OTG/Fastboot/UMS、Type-C TCPCI | 🚧 | [状态矩阵](docs/zh/status/storage-usb-pcie.md) |
| **显示、总线、电源与网络** | `Sun60iDisplayDxe`、`DwHdmiLib`、`AxpRegulatorDxe`、`SunxiTwiDxe`、`SunxiPwmDxe`、`SunxiGmacDxe`、`SunxiRtcLib`、`SunxiScpDxe` | DE352 + DW HDMI GOP 帧缓冲交接、AXP8191 PMIC 调压器、TWI/I2C、PWM、RTC（`ACPI000E`）、SCP 邮箱、GMAC 以太网 | ✅ | [状态矩阵](docs/zh/status/display-peripherals.md) |
| **安全、OP-TEE、fTPM 与 Capsule** | `OpteeStmmDxe`、`OpteeRawFsLib`、`Tpm2DeviceLibOpteeCrb`、`SunxiStandaloneMm`、`SunxiBootPackageFmpDeviceLib`、`SecureBootKeys` | OP-TEE BL32（默认内置；StMM 持久 NV 变量 + 微软参考 fTPM 2.0 CRB，A7Z FEL 实测通过）、Secure Boot 默认公钥（不自动登记）、实验性 FMP/ESRT Capsule-on-Disk | 🚧 | [状态矩阵](docs/zh/status/security-optee.md) |
| **打包、刷写与恢复工具链** | `build.sh`、`sunxi_fd_post.py`、`sunxi_package.py`、`sunxi_media.py`、`flash.sh`、`sunxi_capsule.py`、`tools/fel/` | FD 后处理、TOC1 `boot_package.fex` 打包验签（3.5 MiB 窗口）、原始镜像与安全偏移刷写器、USB FEL 引导器、78 项主机单元测试 | ✅ | [状态矩阵](docs/zh/status/tooling-media.md) |

---

## Linux 环境构建

安装 Git、Bash、GNU Make、宿主 C/C++ 工具链、AArch64 GNU 交叉工具链（`aarch64-linux-gnu-gcc` 与 binutils）、Python 3、`patch`、`dtc`、`iasl`、`nasm`、`uuid-dev`、`libssl-dev`、`curl`、`tar`、`xz`，以及 Python 模块 `cryptography`、`pycryptodome`、`pyelftools`（Debian：`python3-cryptography python3-pycryptodome python3-pyelftools`；`libssl-dev` 与这三个模块用于构建 OP-TEE）。在仓库根目录执行：

```sh
git submodule update --init
git -C edk2 submodule update --init
./build.sh -l
./build.sh -d radxa-cubie-a7z -r RELEASE -j "$(nproc)"
./build.sh -d radxa-cm-a7 -r RELEASE -j "$(nproc)"
./build.sh -d radxa-cubie-a7a -r RELEASE -j "$(nproc)"
```

- 默认构建模式为 `DEBUG`（`DEBUG` 与 `RELEASE` 共用 `out/<board>/` 输出目录）。
- `--skip-vendor` 仅编译 UEFI FD、独立 `AcpiDtDxe.efi` 与 `fmp_version`，保留已有介质镜像不动。
- `--clean` 在重编前清空 `Build/<platform>` 与 `out/<board>`。
- `build.sh` 会幂等应用 [patches/](patches/) 中的子模块补丁（已应用的自动跳过），并在打包阶段按 [configs/soc/a733.conf](configs/soc/a733.conf) 固定哈希拉取校验厂商 `BOOT0`/`BL31`/`SCP`/`FES1`。

---

## 输出产物与主机校验

产物统一输出在 `out/<board>/`：

| 文件 / 目录 | 说明 |
|---|---|
| `*_EFI.fd` | AArch64 UEFI 固件镜像（封装进 `boot_package.fex` 的 `u-boot` 项） |
| `AcpiDtDxe.efi` | 独立导出的 DT→ACPI 驱动副本（默认已内嵌于固件卷中） |
| `fmp_version` | 固件数字版本号与构建标识（由 `tools/sunxi_capsule.py version` 生成） |
| `boot_package.fex` | 含厂商 `monitor`（BL31）、`scp` 与新 `*_EFI.fd` 的 TOC1 启动包 |
| `boot0_*.bin` | 各启动介质对应的厂商第一阶段加载器（`sdcard`、`ufs`、`spinor`） |
| `sd.img`、`emmc.img`、`ufs.img`、`spinor.img` | 预拼装的原始启动区镜像 |
| `flash.sh`、`sunxi_media.py`、`sunxi/` | 安全偏移刷写脚本及依赖包（请保持在同一目录使用） |
| `fel/` | [USB FEL 内存引导器、串口与救砖说明](tools/fel/README.md) |

运行 78 项主机单元测试与产物一致性校验：

```sh
python3 -I -m unittest discover -s tools/tests -v
out=out/radxa-cubie-a7z
python3 tools/sunxi_fd_post.py check "$out"/*_EFI.fd
python3 tools/sunxi_package.py verify "$out/boot_package.fex"
python3 tools/sunxi_media.py layout --media sd
```

依赖厂商样本的测试会在完成 A7Z 打包后自动执行（或通过 `SUNXI_VENDOR_DIR` 指定已解压的厂商目录）。

串口使用 UART0（`115200 8N1`）。首次启动或调试推荐优先按 [FEL 指南](tools/fel/README.md) 直接加载到内存启动，无需改写板载闪存。

---

## 刷写启动介质

> **注意：** 从偏移 0 直接写入原始磁盘镜像（`sd.img`/`emmc.img`/`ufs.img`）会**覆盖 GPT/MBR 分区表**。请使用随包提供的 `flash.sh` 仅写入下方预留固件区间，并确认磁盘分区起始位置不早于 **16 MiB**（尤其是启用 A7Z UFS LU0 15.5–16 MiB 的 OP-TEE 存储区时）。

| 启动介质 | BOOT0 偏移 | `boot_package.fex` 偏移 | 启动包窗口上限 |
|---|---:|---:|---|
| SD / eMMC | `128 KiB` | `12 MiB` | `3.5 MiB`（止于 `15.5 MiB`） |
| UFS（LU0） | `1,032 KiB` | `12 MiB` | `3.5 MiB`（止于 `15.5 MiB`） |
| SPI NOR | `0` | `256 KiB` | 按板级 Flash 容量（默认 `16 MiB`） |

刷写未挂载的 SD 卡示例（将 `/dev/sdX` 替换为整块块设备，并在提示时核对设备与写入范围）：

```sh
out=out/radxa-cubie-a7z
"$out/flash.sh" sd /dev/sdX "$out"
```

SPI NOR 刷写需要 MTD 字符设备及 `flash_erase`（按整块擦除从 0 到启动包末尾的全部擦除块）。

**首次启动自动写回 BOOT0 DRAM 参数：** 在 SD、eMMC、UFS 启动路径下，[SunxiDramParaDxe](Silicon/Allwinner/Drivers/SunxiDramParaDxe/SunxiDramParaDxe.c) 可在 `ReadyToBoot` 将训练后的内存参数与校验和写回磁盘上的 `BOOT0` 头（A7Z 上冷启到 ATF 耗时由 ~14.0 s 降至 ~4.3 s）；参数未变化、频率/类型不匹配、已有板级参数表以及 USB FEL 引导时会自动跳过。

---

## 安全启动、Capsule 与 OP-TEE

- **安全启动（Secure Boot）**：固件附带 [公开安全启动证书](Platform/Common/SecureBootKeys/README.md) 作为默认候选，但**不会自动登记**，请在核对证书后手动决定是否启用。
- **OP-TEE（StMM + fTPM）**：常规构建默认编译 OP-TEE BL32（OP-TEE + 微软参考 fTPM 2.0 + EDK II StandaloneMM）至 `out/<board>/optee.bin` 并直接打包进 `boot_package.fex` 与全部介质镜像（如需跳过可传 `--no-optee`）。Cubie A7Z（UFS LU0）与 CM-A7（板载 eMMC `sdc2`）均保留 16 MiB 前最后的 `512 KiB`（`15.5–16 MiB`），分区与升级固件时请务必保留该区间；单独构建说明见 **[docs/zh/optee.md](docs/zh/optee.md)**（[English](docs/en/optee.md)）。
- **固件 Capsule / FMP 更新（实验性）**：当前 `SunxiBootPackageFmpDeviceLib` 针对磁盘 `boot_package.fex`（Capsule-on-Disk），默认采用 EDK II **测试密钥**（可通过 `SUNXI_FMP_CERT` 替换，切勿直接用于生产信任根）。目前仅有单份副本，更新中断电可能需要 FEL 恢复；跨重启的运行期 `UpdateCapsule`（含 Windows Update 推送）尚未实现。

---

## 仓库目录结构

```text
Platform/             板级定义（Radxa Cubie A7Z、CM-A7）、通用启动策略与 StandaloneMM 配置
Silicon/              全志（sun60i/A733）、通用（AcpiDtDxe、OP-TEE、SMBIOS）、DesignWare、MUSB、AXP 驱动与库
configs/              板级与 SoC 构建、启动介质及厂商包配置
devicetree/vendor/    固定版本的上游/厂商设备树源码（见 devicetree/vendor/README.md）
docs/                 技术文档与中英文子系统状态矩阵（en / zh）
patches/              按序应用到上游子模块的补丁（edk2、optee_*）
scripts/              子模块补丁应用脚本
tools/                FD 后处理、TOC1 打包、介质/刷写/Capsule 工具、FEL 引导器与 78 项单测
build.sh              一站式固件编译与多介质打包入口脚本
```

---

## 开源协议

本项目原创代码（`Platform/`、`Silicon/`、`tools/`、`scripts/`、`configs/`、`build.sh`）采用 **[GNU General Public License v2.0 or later（`GPL-2.0-or-later`）](LICENSE)** 协议，以下目录或文件保留其原有协议：

- **EDK II 及上游派生文件**：采用 [BSD-2-Clause-Patent](LICENSE.BSD-2-Clause-Patent)（包含 `PlatformBootManagerLib`、`PlatformRules.fdf.inc`、`SunxiStandaloneMm.{dsc,fdf}`、`SunxiPciSegmentLib`、`OpteeRpmbPkg`、`OpteeRawFs` 及针对 `edk2` 的补丁）。
- **上游子模块与对应补丁**：`edk2`（`BSD-2-Clause-Patent`）、`optee_os` / `optee_client`（`BSD-2-Clause`）、`optee_ftpm`（`MIT`）、`ms-tpm-20-ref`（`BSD-3-Clause`）。
- **厂商与内核设备树（`devicetree/vendor/`）**：保留原始 Linux / 厂商许可证（`GPL-2.0-only`、`GPL-2.0-or-later`、`GPL-2.0+ OR MIT` 等）。
- **厂商闭源启动固件（`BOOT0`、`BL31`、`SCP`、`FES1`）**：不存放在本仓库中，仅在构建打包阶段从 Radxa/全志固定源拉取，请遵守对应分发条款。
