# Aster 固件 5.0.1

本版修复 FAKE POD S31 通过 USB 串口上传大包时偶发的长时间停顿，官方 S31 镜像同时开启 USB 读卡器。**ABI 保持 5.0.0。** 已有 ABI 5 应用和存档可以继续使用。建议配合 [SDK 5.0.3](https://github.com/hello-myj/aster-sdk/releases/tag/sdk-v5.0.3) 以获得完整的续传处理。

## 下载与升级

| 开发板 | 整机镜像 | 空白 SD 卡包 |
| --- | --- | --- |
| FAKE POD NANO PRO S31，460×460 | `aster-firmware-5.0.1-fakepod-s31.bin` | `aster-sd-5.0.1-riscv.zip` |
| 鱼鹰光电 P4C5，P4 v3.x，ST7102，480×480 | `aster-firmware-5.0.1-osptek-p4-st7102.bin` | `aster-sd-5.0.1-riscv.zip` |
| 立创实战派 ESP32-S3，240×320 | `aster-firmware-5.0.1-lckfb-s3.bin` | `aster-sd-5.0.1-xtensa.zip` |

**先保存重要数据，核实板型、芯片修订和实际端口。** 三个 BIN 都是从 `0x0` 写入的整机镜像，会覆盖写入范围内的设置。P4 和 S31 镜像含引导器、分区表和初始 OTA 选择数据。请按 `SHA256SUMS.txt` 核对文件。

已配置好的 ABI 5 设备可继续使用原 SD 卡，请勿覆盖应用目录。新卡可以联网初始化，或按[离线安装指南](https://github.com/hello-myj/aster-firmware/releases/download/firmware-v5.0.1/SD-OFFLINE.md)复制匹配的空卡包。包内提供十份字体和商城 0.3.11。从 4.x 迁移时，应用需按 ABI 5 重新编译或安装。

## 改动与实测

- USB Serial/JTAG 在发送应答前偶尔短暂报告断开，旧控制台会拒绝写入。现在完整应答一次入队，并检查写入长度。如果应答没有入队，设备同步临时文件并报告可续传偏移。保留 512 字节帧、CRC32 校验和 UART 输出路径。
- S31 采用[读卡器配置](https://github.com/hello-myj/aster-firmware/blob/firmware-v5.0.1/boards/fakepod_s31/README.md#usb-读卡器)。设备端 Type-C 插头方向决定连接串口或读卡器。切回串口前请先在电脑安全弹出。
- 同一台 S31 使用修复版上传 5,211,612 和 12,059,408 字节的两个包，分别用时 46.59 和 106.92 秒，均一次完成。故意漏发 56 字节时，设备报告准确偏移，只补发了缺少的部分。详见[实机记录](https://github.com/hello-myj/aster-firmware/blob/firmware-v5.0.1/docs/fakepod-s31-hifi-design.zh-CN.md#usb-串口续传复核)。
- 三个 5.0.1 整机镜像均通过构建、板型和镜像检查，两种离线包均通过主机安装、启动前检查及损坏记录拒绝测试。S31 实机使用同源的 `5.0.0-usb-serial` 构建。正式 S31 应用分区仅版本、时间和校验元数据不同。未将本次三份整机镜像重新烧录到开发板。

[构建源码](https://github.com/hello-myj/aster-firmware/tree/ff5ec0dc49f6b699f0ef883fc8a9270b58bbbbad) · [上一版 5.0.0](https://github.com/hello-myj/aster-firmware/releases/tag/firmware-v5.0.0)
