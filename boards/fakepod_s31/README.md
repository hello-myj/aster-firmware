# FAKE POD NANO PRO S31 V1

460×460 CO5300 AMOLED、CST820 单点触摸、ESP32-S31、16 MiB Flash 和 16 MiB PSRAM。设备标识 `fakepod-s31`，应用构建目标 `riscv`。此板使用独立的 ESP-IDF 6.1 环境。资料中的 GPIO 对应 V1 接线。

[固件 5.0.1](../../release/NOTES.md) 提供 `aster-firmware-5.0.1-fakepod-s31.bin`。SDK 5.0.3 可用 `aster firmware download --board fakepod-s31` 获取整机镜像。5.0.1 的整机镜像已开启 USB 读卡器，并包含[串口应答修复](../../docs/fakepod-s31-hifi-design.zh-CN.md#usb-串口续传复核)。源码中的板级选项仍默认关闭，自行编译同款固件时请使用下方的[读卡器配置](#usb-读卡器)。空卡可用 [RISC-V 离线 SD 包](../../docs/offline-sd.zh-CN.md) 初始化，也可按首次开机提示联网。

## 构建

在固件仓库根目录加载 ESP-IDF 6.1 环境后执行。生产工程默认构建 Aster 系统，输出目录与鱼鹰 P4C5 分开。

```sh
idf.py --preview -C boards/fakepod_s31/idf -B "$PWD/build/fakepod-s31/system" -DIDF_TARGET=esp32s31 build
idf.py --preview -C boards/fakepod_s31/idf -B "$PWD/build/fakepod-s31/system" -p PORT flash
```

将 `PORT` 替换为已核对的下载串口。刷写前确认板型、芯片和分区，保存重要数据。整机镜像从 `0x0` 写入，会覆盖写入范围内的设置。单独的应用分区文件不能从 `0x0` 写入。

## USB 读卡器

从固件仓库根目录使用独立的构建目录和配置文件，避免沿用默认构建的缓存。第二份[板级配置](idf/sdkconfig.defaults.usb-storage)开启 `CONFIG_ASTER_FAKEPOD_USB_STORAGE`。

```sh
board="$PWD/boards/fakepod_s31/idf"
out="$PWD/build/fakepod-s31/usb"
idf.py --preview -C "$board" -B "$out" -DIDF_TARGET=esp32s31 \
  -DSDKCONFIG="$out/sdkconfig" -DPROJECT_VER=5.0.1 \
  -DSDKCONFIG_DEFAULTS="$board/sdkconfig.defaults;$board/sdkconfig.defaults.usb-storage" build
grep -E '^CONFIG_(ASTER_FAKEPOD_USB_STORAGE|TINYUSB_MSC_ENABLED)=y$' "$out/sdkconfig"
```

确认最后一条命令输出两项。5.0.0 发行镜像未开启该选项。5.0.1 使用这份附加配置，产品版本升级不改变 ABI 5.0.0。

1. 设备端 Type-C 插头的两个方向分别连接下载串口和原生 USB。先退出应用、停止播放，等安装或文件传输结束，再进入系统的 USB 读卡器模式。
2. 屏幕提示连接电脑时，若电脑只识别到串口，翻转设备端插头重接。电脑接管 SD 卡期间，设备暂停本地访问。
3. 在电脑上安全弹出磁盘，等设备恢复桌面后再访问曲库。需要重新部署应用时，将插头翻回串口方向，重新核对板型和端口。

## 板级功能

- 首次联网准备 SD 字体与商城。本地音乐放在卡根目录的 `music/`，可通过启用了 USB 读卡器的固件写入。设备运行 RISC-V AOT 应用，460×460 播放器通过商城或 SDK 串口安装。
- CS43131 有线通路已用 32、44.1、48、88.2 和 96 kHz 立体声静音样本验证。系统播放器可播放本地 MP3、WAV 和 FLAC，具体位深和采样率取决于解码器与输出。
- 系统蓝牙支持手机向设备播放，以及设备向蓝牙音箱输出 SBC。播放器使用系统选定的输出。QMI8658 可用于摇动切换动态歌词。
- 上方实体键可短按熄屏或唤醒，持续按住约 3 秒关机。关机后用同一按键开机。熄屏期间可继续播放。

接线和适配器选择在 [板级注册](idf/aster_board.cmake)。诊断、已验证组合及仍待测项见 [Hi-Fi 设计与实施记录](../../docs/fakepod-s31-hifi-design.zh-CN.md)。
