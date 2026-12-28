# 固件安装指南

> [English](../en/install.md) | 中文

返回 [README.zh.md](../../README.zh.md)。

> [!WARNING]
> **开发阶段固件**：刷写前请务必核对开发板型号与内存颗粒版本。`radxa-cm-a7` 默认 `BOOT0` 注入的是 `dram_para2`（CXMT 8 GiB LPDDR5），其他内存配置需匹配对应的厂商参数段。修改板载存储前请确保具备 USB FEL 救砖环境。

## 固件存储布局（预留偏移区）

在块存储介质（`sd`、`emmc`、`ufs`）上，全志 BROM 与 BL31 从磁盘开头的固定扇区加载固件（偏移定义见 [tools/sunxi/media.py](../../tools/sunxi/media.py)）：

| 介质 | `BOOT0` 文件 | `BOOT0` 偏移 | `boot_package.fex` 偏移 | 固件包最大窗口 |
|---|---|---|---|---|
| `sd` / `emmc` | `boot0_sdcard.bin` | 第 `256` 扇区（`128 KiB`） | 第 `24576` 扇区（`12 MiB`） | `3.5 MiB`（`12 – 15.5 MiB`） |
| `ufs` | `boot0_ufs.bin` | 第 `2064` 扇区（`1032 KiB`，按 512 B 扇区） | 第 `24576` 扇区（`12 MiB`） | `3.5 MiB`（`12 – 15.5 MiB`；OP-TEE rawfs 占 `15.5 – 16 MiB`） |
| `spinor` | `boot0_spinor.bin` | `0` | 第 `512` 扇区（`256 KiB`） | 不超过 Flash 容量（`16 MiB`） |

> [!IMPORTANT]
> 在 SD、eMMC 或 UFS 上创建 GPT 时，首个分区应从 **16 MiB** 或更后面开始。512 字节逻辑扇区对应 LBA 32768，4 KiB 逻辑扇区对应 LBA 4096。主分区项数组也必须在 BOOT0 之前结束。例如，512 字节扇区上的 1,024 个 128 字节分区项会与 SD 和 eMMC 的 BOOT0 重叠。

---

## 方式一：通过 USB FEL 引导并刷写板载存储

适用于空白设备首次上电、固件损坏救砖，或直接向板载 UFS / eMMC 刷写固件。

### 1. 下载或构建固件

从 [edk2-sunxi Releases (`dev`)](https://github.com/BigfootACA/edk2-sunxi/releases/tag/dev) 下载并解压对应开发板的固件包（`edk2-radxa-cubie-a7z-<YY.MM.DD.NN>.7z`、`edk2-radxa-cm-a7-<YY.MM.DD.NN>.7z` 或 `edk2-radxa-cubie-a7a-<YY.MM.DD.NN>.7z`；每个压缩包均包含完整的 `RELEASE/` 与 `DEBUG/` 子目录，且 `boot_package.fex` 与各 `.img` 镜像已内嵌 OP-TEE BL32），或在本地执行 `./build.sh -d <board> -r RELEASE` 构建。

### 2. 通过 USB FEL 将 `edk2-sunxi` 加载到内存启动

1. 将开发板的 USB OTG 口与串口连接到主机，并使设备进入 USB FEL 模式。
2. 在解压目录（或仓库根目录）中使用 `xfel` 引导 `edk2-sunxi`。以下以 4 GiB Radxa Cubie A7Z 为例：

```sh
out=out/radxa-cubie-a7z   # 或解压后的 RELEASE/ 目录
components=$out
if [ -d "$out/components" ]; then components=$out/components; fi
python3 "$out/fel/sunxi_fel_boot.py" \
    --fd "$components/RadxaCubieA7Z_EFI.fd" \
    --fes1 "$out/fel/fes1.bin" \
    --boot0 "$components/boot0_sdcard.bin" \
    --monitor "$out/fel/monitor.bin" \
    --scp "$out/fel/scp.bin" \
    --optee "$out/fel/optee.bin" \
    --dram-mb 4096 --bl33-el2 --fes1-dram-para 0x7fb20 \
    --watchdog 16 --console "<串口主机> <端口>"
```

- Radxa CM-A7（8 GiB）请改用 `RadxaCMA7_EFI.fd`、CM-A7 的 `boot0_sdcard.bin` 以及 `--dram-mb 8192`。
- Radxa Cubie A7A（如 12 GiB）请改用 `RadxaCubieA7A_EFI.fd`、A7A 的 `boot0_sdcard.bin` 以及与板载内存匹配的 `--dram-mb 12288`。
- OP-TEE BL32（StMM + fTPM）默认已构建并随包内嵌（位于 `$out/fel/optee.bin` 且已打入 `boot_package.fex` 与各 `.img` 镜像，详见 [docs/zh/optee.md](optee.md)）；仅测试 `--no-optee` 构建时才需省略 `--optee`。
- 建议先追加 `--dry-run` 检查输入与命令；完整 FEL 参数说明见 [tools/fel/README.md](../../tools/fel/README.md)。

### 3. 进入 EDK II USB Mass Storage 模式并写入板载固件

通过 FEL 成功启动 `edk2-sunxi` 后：

1. 在 UEFI 中进入 **USB Storage Device** 模式（开机按热键 `m`、在 UEFI 启动菜单中选择 **USB Storage Device**，或在 UEFI Shell 运行 `UsbStorageDeviceApp`），将板载 UFS / eMMC / SD 映射为主机上的 USB 块设备。
2. 在 Linux 主机上用 `flash.sh` 写入 `BOOT0` 与 `boot_package.fex`。默认检查 GPT 主表头和分区项数组的 CRC，若写入区域覆盖分区或 GPT 元数据，脚本会在写入前退出。

```sh
sudo bash "$out/flash.sh" ufs /dev/sdX "$out"   # 或替换为 emmc / sd
```

3. 写入完成后，可直接保持在 Mass Storage 模式下继续分区并部署 Windows 与驱动（详见 [windows-sunxi 安装指南](https://github.com/BigfootACA/windows-sunxi/blob/main/docs/zh/install.md)），完成后安全弹出并重启。

---

## 方式二：向已分区磁盘或离线镜像写入 `edk2-sunxi`

适用于制作 microSD 启动卡、可移动存储或离线 `.img` 磁盘镜像：

1. 在目标磁盘或镜像上创建 GPT，首个分区从 16 MiB 或更后面开始。
2. 在 Linux 主机上用 `flash.sh` 写入 `BOOT0` 与 `boot_package.fex`。默认检查 GPT 主表头和分区项数组的 CRC，若写入区域覆盖分区或 GPT 元数据，脚本会在写入前退出。

```sh
bash "$out/flash.sh" sd /path/to/disk-or-image.img "$out"
```

发布压缩包的 `RELEASE/` 与 `DEBUG/` 顶层仅保留可直接 `dd` 刷写的镜像（`sd.img`、`emmc.img`、`ufs.img`、`spinor.img`）、`flash.sh` 与 `fel/`，其余底层组件（`*_EFI.fd`、`boot0_*.bin`、`boot_package.fex`、`optee.bin`、`AcpiDtDxe.efi`）归档在 `components/` 子目录中；`flash.sh` 会自动兼容两处路径。

也可通过以下命令打印对应介质的精确 `dd` 写入命令：

```sh
components=$out
if [ -d "$out/components" ]; then components=$out/components; fi
python3 "$components/sunxi_media.py" layout --media sd --boot0 "$components/boot0_sdcard.bin" --package "$components/boot_package.fex"
```

> [!NOTE]
> 构建产出的 `sd.img`、`emmc.img`、`ufs.img` 是从第 0 扇区开始的原始裸槽位镜像，**不包含** GPT 分区表；直接 `dd` 整盘覆盖会抹除第 0 扇区。向已分区的磁盘或离线系统镜像写入固件时，请优先使用 `flash.sh`。

对于 SPI NOR（`spinor`），可直接刷写 `spinor.img`，或在 Linux 下运行 `flash.sh spinor /dev/mtdN "$out"`。

## 下一步：安装 Windows on ARM64 与驱动

完成 `edk2-sunxi` 刷写后，请继续阅读 **[windows-sunxi 安装指南](https://github.com/BigfootACA/windows-sunxi/blob/main/docs/zh/install.md)** 完成分区、使用 [Droid-VM/wintool](https://github.com/Droid-VM/wintool) 部署 Windows on ARM64 及注入驱动。
