# Aster 固件 4.7.0

**2026-12-20 离线包更新**　两套 SD 卡 ZIP 已同步线上商城 0.3.6。三个固件镜像与十份系统字体保持不变。已使用固件 4.7.0 的设备可在商城 0.3.4 或 0.3.5 中打开「设置 → 商城更新」，无需重新烧录或覆盖 SD 卡。

本版从 4.5.0 升级，适用于鱼鹰光电 P4C5、立创 ESP32-S3 实战派和 FAKE POD NANO PRO。三款设备共用新的按需内存管理、设备信息页、实机截图和触摸校准。

## 升级后可以做什么

- **按需使用 PSRAM**。移除板型固定的 7.5 或 8 MiB 线性内存上限。使用配套 SDK 构建的新应用可从初始内存开始，运行中按需申请。实际容量取决于应用声明和可分配的连续内存。旧版 AOT 保留兼容路径和原有上限。
- **校准边缘触摸**。在桌面下拉设置，选择「触摸校准」。按提示轻点十字，完成验证后可保存或恢复默认。结果按板型保存在 SD 卡，桌面、系统手势和应用共用。
- **查看设备信息和画面**。设置页可查看内存占用、版本、编译时间和 ABI。连接串口后，用 SDK 的 `aster screenshot screen.png --console PORT` 保存桌面或当前应用画面。系统更新入口仍为预留。
- **桌面和连接更稳定**。改善窄屏轮盘与底栏布局、返回手势和软键盘触控，补齐常用标点并兼容旧字库。修复 Wi-Fi 重连后 DHCP 卡住和 HTTP 默认端口兼容问题。商城 0.3.6 支持检查自身更新，固件拒绝降级。

## 板型差异与下载

| 设备 | 选择的镜像 | 主要变化 |
| --- | --- | --- |
| 鱼鹰光电 P4C5，P4 v3.x，ST7102 480×480 | `aster-firmware-4.7.0-osptek-p4-st7102.bin` | 本地 MP3、WAV、FLAC 播放，原生 USB 读卡器，连续录音，可选双核 RGB565 图形加速 |
| 立创 ESP32-S3 实战派 | `aster-firmware-4.7.0-lckfb-s3.bin` | 原生 USB 读卡器、离线初始化、单线 SDMMC 默认 20 MHz |
| FAKE POD NANO PRO，ESP32-S31 | `aster-firmware-4.7.0-fakepod-s31.bin` | 连续麦克风采集、双服务器授时和 RGB565 缩放优化 |

## 安装与兼容性

三个 BIN 都是从 `0x0` 写入的完整镜像。刷写前核对板型和串口，备份需要保留的 Flash 数据。安装 [SDK 4.7.0](https://github.com/hello-myj/aster-sdk/releases/tag/sdk-v4.7.0) 后运行 `aster firmware list`，再用 `aster firmware flash --board 板号 --port 串口` 烧录。

新卡可使用离线 ZIP。P4C5 和 FAKE POD 选择 `aster-sd-4.7.0-riscv.zip`，立创选择 `aster-sd-4.7.0-xtensa.zip`。将解压出的 `aster` 目录完整复制到 FAT32 空卡根目录。包内已准备十份字体和商城 0.3.6。已在用的 SD 卡无需覆盖。详见 [离线准备说明](https://github.com/hello-myj/aster-firmware/releases/download/firmware-v4.7.0/SD-OFFLINE.md)。

ABI 4.6 新增连续录音，ABI 4.7 新增可选图形加速和受限 APP 命令。使用新版 RV32 AOT 的应用请配套本版固件。已有兼容的 4.x 应用可以继续使用，调用新功能前请检查对应板型能力。

下载后可用 `SHA256SUMS.txt` 核验文件。
