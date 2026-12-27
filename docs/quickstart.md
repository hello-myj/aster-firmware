# 从工程到设备

当前 ABI 为 5.0.0。[固件 5.0.0](https://github.com/hello-myj/aster-firmware/releases/tag/firmware-v5.0.0) 可运行 [SDK 5.0.2](https://github.com/hello-myj/aster-sdk/releases/tag/sdk-v5.0.2) 或同系列早期 SDK 编译的 ABI 5 包。迁移 4.x 应用时须从源码重编，详见[服务协议](service-abi.zh-CN.md)。

立创 ESP32-S3 实战派与微雪 S3 使用 `xtensa`；鱼鹰光电 P4C5 和 FAKE POD NANO PRO 使用 `riscv`。下例为立创板构建一个 AOT 包，同时用其中的 WASM 在主机做首帧检查。跨架构部署时应为目标架构重新构建。

准备 Python 3.12、SDK 附带的工具链和 Node.js 22 或更高版本。将 SDK 与 [ABI 5 模拟器源码](https://github.com/hello-myj/aster-sim/tree/fd04d322ab03a30a9b6b9460622ce92d115fd5c6) 分别放在当前目录的 `aster-sdk` 和 `aster-sim` 下，在模拟器仓库先执行 `npm ci`。已发布的模拟器 1.2.0 只支持旧版 ABI。以下示例在两个目录的共同父目录执行。

```bash
python aster-sdk/tools/aster.py init my-game --template swipe-game --id test.quickstart --target xtensa
python aster-sdk/tools/aster.py build my-game --aot
python aster-sdk/tools/aster.py verify my-game/dist/xtensa/test.quickstart.ast --target xtensa
node aster-sim/src/cli.js my-game/dist/xtensa/test.quickstart.ast --profile lckfb-s3 --headless --frames 5 --screenshot quickstart.png
```

改完 `my-game/src/main.c` 后重新 build 和 verify。模拟器执行包里的 WASM，忽略 Xtensa AOT。

如需启动桌面，请按[桌面说明](https://github.com/hello-myj/aster-sim/blob/main/desktop/README.md)构建原生核心，并将 `ASTER_SIM_ROOT` 设为模拟器仓库根目录。用 SDK 5.0.2 的 `aster sim --profile lckfb-s3 --app my-game` 启动。

设备刷入对应开发板的固件后，插入 SD 卡完成[首次开机](first-boot-setup.md)。在 SDK 中通过串口安装刚才验证的包。

```bash
python aster-sdk/tools/aster.py deploy my-game/dist/xtensa/test.quickstart.ast --target xtensa --port PORT --run
```

Windows 便携 SDK 用 `aster.exe` 替代 `python aster-sdk/tools/aster.py`，把 `PORT` 换成已核对板型和连接标识的串口。微雪当前配置不提供加速度计和陀螺仪。

<!-- quickstart-check:start -->
```json
[
  ["{python}", "{sdk}/tools/aster.py", "init", "{project}", "--template", "swipe-game", "--id", "test.quickstart", "--target", "xtensa"],
  ["{python}", "{sdk}/tools/aster.py", "build", "{project}", "--aot"],
  ["{python}", "{sdk}/tools/aster.py", "verify", "{project}/dist/xtensa/test.quickstart.ast", "--target", "xtensa"],
  ["{node}", "{sim}/src/cli.js", "{project}/dist/xtensa/test.quickstart.ast", "--profile", "lckfb-s3", "--headless", "--frames", "5", "--screenshot", "{output}/quickstart.png"]
]
```
<!-- quickstart-check:end -->
