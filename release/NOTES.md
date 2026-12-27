# Aster 固件 5.0.0

本版采用 ABI 5.0.0。可用 [SDK 5 系列](https://github.com/hello-myj/aster-sdk/releases) 构建应用。[固件源码](https://github.com/hello-myj/aster-firmware/tree/50f552bbe34237bb7e338268ef829a016fe46a11) · [离线 SD 安装指南](https://github.com/hello-myj/aster-firmware/releases/download/firmware-v5.0.0/SD-OFFLINE.md) · [ABI 5 商城](https://aster-releases.obs.cn-south-1.myhuaweicloud.com/aster-source-v5.json)

## 选择完整镜像

| 开发板 | 固件文件 | 空白 SD 卡包 | 验证范围 |
| --- | --- | --- | --- |
| 鱼鹰光电 P4C5，P4 v3.x，ST7102 480×480 | `aster-firmware-5.0.0-osptek-p4-st7102.bin` | `aster-sd-5.0.0-riscv.zip` | 实机应用分区、已修复的引导器、桌面和联网商城 |
| 立创实战派 ESP32-S3，240×320 | `aster-firmware-5.0.0-lckfb-s3.bin` | `aster-sd-5.0.0-xtensa.zip` | 实机单镜像、Wi-Fi、重启和联网商城 |
| FAKE POD NANO PRO，ESP32-S31，460×460 | `aster-firmware-5.0.0-fakepod-s31.bin` | `aster-sd-5.0.0-riscv.zip` | 默认镜像通过编译、板型、分区与安装检查。实机另用[开启 USB 读卡器的构建](../boards/fakepod_s31/README.md#usb-读卡器) |

**先核对板型和芯片修订，再保存重要数据。** 三个 BIN 均为从 `0x0` 写入的完整镜像。P4、S31 包含启动程序、分区表和初始 OTA 数据，写入会覆盖范围内的原有设置。立创 S3 采用单镜像启动。请对照 `SHA256SUMS.txt` 校验文件，保持供电稳定。相同 CPU 架构的开发板也要选各自的固件。

## 变化和优化

- SDK 的 C 接口按系统、图形、存储、硬件、音视频、网络六个域调用固件。域内通过服务、操作码和句柄扩展，应用按需导入。
- 增加 AOT 回调超时处理、退出清理和重新启动检查。增加低延迟 PCM 流式播放、重采样与混音，具体能力随板型配置而异。
- P4C5 修正部分芯片硬启动时的供电稳定等待，保留看门狗。桌面使用独立画布和完整帧提交，处理显示超时，并复用已校验资源。应用卸载可以保留数据，也可单独清除数据。
- 立创 S3 将联网线程栈从容易碎片化的 libc 堆移至内核堆，修复设置页首次扫描无响应。首次安全连接会异步等待校时，最长 12 秒，仍需通过时间和证书校验。
- 独立的 ABI 5 商城使用 0.3.11。两个离线 SD 包都包含十份字体和对应架构的商城，支持空卡离线准备。OTA 与回滚仅做离线验证，本版未开放设备在线升级。

## 升级和实测

4.x 应用需使用 ABI 5 SDK 重新编译或从新商城安装。旧设备仍使用原商城。已有卡请保留存档，避免直接覆盖应用槽。新卡可使用离线包或按屏幕提示联网初始化。

P4C5 实机保留 26 个应用，六轮桌面基准测得 38.1–38.5 FPS，面板扫描约 60 Hz，未记录显示提交失败或超时。实机只更新应用分区，完整镜像的启动与分区内容另作离线核验。立创 S3 三轮 EN 重启后均自动联网并首次加载商城成功。两套离线 SD 包在主机上验证安装记录与损坏记录拒绝，未覆盖所有实体 SD 卡组合。
