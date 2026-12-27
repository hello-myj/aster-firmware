# Aster Firmware

当前 ABI 为 5.0.0。系统、存储、硬件、图形、音视频和网络共使用六个 WASM 入口。SDK 保留类型化的 C API。应用按 CPU 架构重编，固件按开发板构建。详见[服务协议、权限和验证方法](docs/service-abi.zh-CN.md)。

**[下载固件 5.0.1](https://github.com/hello-myj/aster-firmware/releases/tag/firmware-v5.0.1)** · [空白 SD 卡离线安装指南](docs/offline-sd.zh-CN.md) · [版本说明](release/NOTES.md) · [SDK 5.0.3](https://github.com/hello-myj/aster-sdk/releases/tag/sdk-v5.0.3)

从 4.x 升级时，请先保留重要数据。原应用需要用 ABI 5 SDK 重编或从新商城安装。系统使用[独立的 ABI 5 商城源](https://aster-releases.obs.cn-south-1.myhuaweicloud.com/aster-source-v5.json)，旧设备可继续使用原来的源。

## 选择开发板

- **立创 ESP32-S3 实战派**。Zephyr，240×320，应用目标 `xtensa`，设备标识 `aster.esp32s3.lckfb`。使用下方默认配置。
- **鱼鹰光电 P4C5**。ESP-IDF 6.0，ST7102 480×480，外接 C5 提供 Wi-Fi。应用目标 `riscv`，设备标识 `osptek-p4-st7102`。[接线、构建与烧录](boards/osptek_p4/README.md)
- **FAKE POD NANO PRO**。ESP32-S31，ESP-IDF 6.1，460×460，应用目标 `riscv`，设备标识 `fakepod-s31`。支持本地播放器和经典蓝牙音频。5.0.1 整机镜像已开启 [USB 读卡器](boards/fakepod_s31/README.md#usb-读卡器)。
- **微雪 ESP32-S3-Touch-LCD-3.5B**。Zephyr 实验性配置，应用目标 `xtensa`。使用 `boards/waveshare_35b/selection.conf` 单独构建。[板级说明](boards/waveshare_35b/README.md)

5.0.1 提供前三款板的整机镜像。P4C5 使用 P4 v3.x 版本，立创 S3 使用独立的 Xtensa 包。P4C5 和 S31 可共用 RISC-V 离线 SD 包，固件镜像按板型选择。S31 的[串口续传修复](docs/fakepod-s31-hifi-design.zh-CN.md#usb-串口续传复核)已在开启读卡器的同源构建上实测。三款正式下载文件的核验范围见[发行说明](release/NOTES.md)。微雪板保留源码配置。

## 开发与验证

- [服务 ABI 5.0 设计](docs/service-abi.zh-CN.md)记录六个入口、服务协商、资源句柄和实时 PCM 的工作方式。
- [平台服务](docs/platform-services.zh-CN.md)说明文件关联、应用消息和可安装输入法的交接过程。另见[相机流](docs/camera-stream.zh-CN.md)、[离线 OTA 验证](docs/system-update.zh-CN.md)和[P4 引导诊断](docs/p4-boot-analysis.zh-CN.md)。
- [回调与异常回收](docs/runtime-recovery.md)区分 P4C5 和 Zephyr 的中断策略。
- [运行期权限](docs/runtime-permissions.zh-CN.md)和[触摸注入](docs/touch-injection.zh-CN.md)提供串口回归入口。触摸注入只在启用调试选项的镜像中开放。

## 触摸校准

从桌面顶部下拉打开设置，选择「触摸校准」。在有 SD 卡的设备上，可保存校准结果或恢复默认。接上串口时，也可从桌面执行 `aster ui touch-calibrate` 打开同一向导。

每个黄色十字轻点两次。取样后用五个独立位置比较当前设置与新设置。向导在新设置命中数至少相同、总偏差没有增加时开放保存。校准参数按板型保存在当前设备的 SD 卡上，开机加载，桌面、系统手势和 APP 共用。校准保留屏幕边界，触控芯片上报相同坐标的位置仍会映射到同一点。

## 使用发行包

解压 [SDK 5.0.3](https://github.com/hello-myj/aster-sdk/releases/tag/sdk-v5.0.3) 并按包内说明配置命令行。Windows 可直接在 SDK 目录用 `.\aster.exe`，Linux 用 `./aster`。以下示例列出可用镜像并只下载 P4C5 版本。

```text
aster --version
aster firmware list
aster firmware download --board osptek-p4 --output images
```

烧录前保存重要数据，核对芯片修订、板型和实际连接的设备。可用 `aster firmware flash --board osptek-p4 --port PORT`，把 `PORT` 换成已确认的端口。立创 S3 和 FAKE POD 分别用 `lckfb-s3`、`fakepod-s31`。三个发行 BIN 均从 `0x0` 写入。P4 与 S31 的完整镜像包含启动程序和分区信息，不能用单独编译出的应用分区文件替代。

## 构建与烧录

Zephyr 使用 Python 3.12、west 和 Zephyr SDK。新工作区先按 `west.yml` 初始化依赖并应用驱动补丁。以下命令在固件仓库根目录运行。[工作区补丁](patches/README.md)

```bash
python tools/firmware.py menuconfig
python tools/firmware.py build
python tools/firmware.py flash
```

Zephyr 正式构建可以用 `python tools/firmware.py build --release-version 5.0.1` 指定设备信息页的版本号。后续常规构建会清除该参数，显示当前标签或开发提交。两块 ESP-IDF 板各自使用对应版本的 IDF 环境和独立构建目录，命令见上方板级说明。

## 首次开机与应用安装

在已发布初始化资源的板上插好 SD 卡，首次开机按屏幕提示用手机连接设备热点，在网页填写 Wi-Fi。设备从默认 OBS 源下载并校验系统字体和本机商城 0.3.11，完成后进入桌面。已有完整资源的卡可离线启动。自建服务或更换证书见 [首次开机](docs/first-boot-setup.md) 和 [下载源配置](docs/distribution-config.md)。

[从工程到设备](docs/quickstart.md)介绍 SDK 5.0.3 和 ABI 5 源码模拟器的用法。开发者可从 SDK 通过串口安装 AOT 包。以下以 RISC-V 为例，立创板使用 `xtensa`。固件在安装时核对架构、ABI 和包完整性，在启动时核对清单中的 `supported_boards` 和 `requires`。

```text
aster deploy dist/riscv/<应用>.ast --target riscv --port <串口> --run
```

## 显示和 Wi-Fi

以下显示切换命令适用于支持运行期切换的 Zephyr 板型。

```text
aster display headless
aster display portrait
aster sys info
```

有 APP 运行时，手动切换显示会返回忙，先停止该 APP。APP 在 `app.toml` 的 `[app]` 下设置 `orientation = "landscape"` 或 `"portrait"`。

下拉快捷设置进入 Wi-Fi 或个人热点。热点地址为 `192.168.4.1/24`，DHCP 从 `192.168.4.10` 起，不提供 NAT。

## 图形加速与应用命令

鱼鹰 P4C5 的 RGB565 光栅后端可并行绘制两个独立条带。APP 查询 `ASTER_FEATURE_GRAPHICS_ACCEL` 和后端限制，按设备能力选择双条带、单条带或软件绘制。应用负责场景更新、投影和裁剪，结果通过 surface 接口显示。[板级适配](docs/platform-adapter-api.md#可选-rgb565-光栅加速) · [3D 基准测试](https://github.com/hello-myj/aster-apps/tree/main/GraphicsBench)

`aster_cli_exec` 提供应用内设备查询和控制。APP 在清单中申请 `cli`，重连 Wi-Fi 还需 `wifi` 权限。固件按命令清单处理请求。[SDK 开发手册](https://github.com/hello-myj/aster-sdk/blob/main/docs/app-development.md#图形加速和-app-cli)

## 网络

网络通信和 Wi-Fi 配置都通过 `env.aster_net_call`，权限分别为 `net` 和 `wifi`。SDK 提供连接、收发、状态、取消和关闭函数。以下 `aster net` 诊断示例对应 Zephyr shell。IDF 板的可用命令以各板说明为准。

- [TCP/UDP](docs/network-transport-cli.zh-CN.md)
- [HTTP/HTTPS](docs/network-http-cli.zh-CN.md)
- [MQTT/MQTTS](docs/network-mqtt-cli.zh-CN.md)
- [WebSocket/WSS](docs/network-websocket-cli.zh-CN.md)

## 目录

```text
config/                   配置
hardware/                 板卡描述
boards/                   设备树和板级配置
contract/include/aster/   公开 ABI
common/                   跨系统的接口、媒体、网络及安装包解析
systems/zephyr/           Zephyr 服务、运行时和共享桌面实现
systems/espidf/           ESP-IDF 服务、运行时与板级组件
```

系统字体：

```bash
python tools/resources.py
```

首次开机引导负责准备 SD 字库。自行重建字体后需重新分发资源；烧录镜像不会改写卡上的字形。字体与光带的像素对齐、资源重建及验证说明见 [桌面显示清晰度](docs/ui-display-clarity.md)。

## 检查

```bash
python tools/font_metrics.py --check
python tools/export_contract.py
python tools/host.py
python -m unittest discover -s tests -v
```

架构见 [docs/architecture.md](docs/architecture.md)。从工程到设备的步骤见 [快速入门](docs/quickstart.md)。许可见 [NOTICE.md](NOTICE.md)。

## 新板适配

同架构、同 AOT 配置的新板可以沿用现有 SDK。固件通过板型 ID 和运行时能力描述设备。ESP-IDF 的音频编解码器、外接 C5 和板上接线由各板注册。实现入口及可选服务见 [平台适配接口](docs/platform-adapter-api.md)。
