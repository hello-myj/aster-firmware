# Aster 5.0.1 空白 SD 卡离线安装指南

在电脑上下载与开发板匹配的 ZIP 和固件。每张卡只用一个 ZIP。复制文件和首次启动可以离线完成。浏览商城、下载应用或更新时需要联网。

| 开发板 | 离线 SD 包 | 配套完整固件 |
| --- | --- | --- |
| 鱼鹰光电 P4C5，P4 v3.x，ST7102，480×480 | `aster-sd-5.0.1-riscv.zip` | `aster-firmware-5.0.1-osptek-p4-st7102.bin` |
| FAKE POD NANO PRO，ESP32-S31，460×460 | `aster-sd-5.0.1-riscv.zip` | `aster-firmware-5.0.1-fakepod-s31.bin` |
| 立创实战派 ESP32-S3，240×320 | `aster-sd-5.0.1-xtensa.zip` | `aster-firmware-5.0.1-lckfb-s3.bin` |

P4C5 和 FAKE POD 可以共用 RISC-V 离线包。S31 的 5.0.1 整机镜像已开启 USB 读卡器。三种整机镜像均从 `0x0` 写入，会覆盖写入范围内的原有设置。烧录前请保存重要数据，并核对板型。可用 Windows PowerShell 的 `Get-FileHash 文件名 -Algorithm SHA256` 或 Linux 的 `sha256sum 文件名` 核对同一发行页的 `SHA256SUMS.txt`。

## 使用空卡

1. 准备一张开发板支持的 FAT32 空卡，至少留出 100 MiB 可用空间。游戏、音乐等内容需要额外空间。
2. 在电脑上完整解压 ZIP。将其中的整个 `aster` 文件夹复制到卡根目录。务必保留以点开头的目录和文件。固件 BIN 通过烧录工具写入开发板，无需复制到卡上。
3. 核对卡根目录下的 `aster/fonts/ui_16.cpfont`、`aster/apps/aster.store/.active0` 和 `aster/apps/aster.store/.v0/app.aot`。若多套了一层解压目录，请调整层级。
4. 安全弹出 SD 卡。开发板关机后插卡，用配套的 5.0.1 固件启动。桌面应出现 Aster 商城 0.3.11。需要下载应用时，在设置中连接 Wi‑Fi，再打开商城。
5. 若仍进入首次设置，请复查架构、FAT32 格式、目录层级和隐藏文件是否完整。曾中断初始化的卡应按设备恢复提示处理。

## 使用已有卡

- 本包用于空卡。原有 ABI 5 设备能够正常进入桌面并打开商城时，可继续使用原卡。请勿直接覆盖已有的 `aster/apps` 或商城目录，以免混用新旧槽记录。
- 从 ABI 4 升级时，先保留原卡或备份重要文件和存档。推荐另用空卡按上面的步骤初始化，之后再复制个人共享文件。旧应用需安装 ABI 5 对应版本，存档能否迁移取决于具体应用。
- 旧版商城与 ABI 5 固件不兼容。仅修改下载源无法升级应用二进制文件。

## 包含内容

- 十份 CPFont 系统字体，字号为 12、14、16、18、20、24、28、32、40、48 px。
- 已安装的 Aster 商城 0.3.11，包括本架构的 AOT 程序、WASM、图标、安装清单和有效槽记录。默认目录为 [ABI 5 独立源](https://aster-releases.obs.cn-south-1.myhuaweicloud.com/aster-source-v5.json)。
- `licenses/` 内含字体、商城和开发库的来源及许可说明。

[固件与离线包](https://github.com/hello-myj/aster-firmware/releases/tag/firmware-v5.0.1) · [商城源码](https://github.com/hello-myj/aster-apps/tree/6fd5d25ed51d399e07d5e062aeffaf616aaad636/AppStore) · [对应的源码归档](https://aster-releases.obs.cn-south-1.myhuaweicloud.com/releases/obs-abi5-20261227-first/aster-apps-abi5-source.zip)
