# OSPTEK P4 系统更新与回滚

当前实现已通过离线构建和双槽模拟。普通构建默认关闭系统更新。启用实验配置也必须有独立的受信系统公钥，应用包签名开关不影响这一要求。系统更新没有应用 ABI、后台轮询或任意地址写入入口。

## 现场基线与适用范围

[P4C5 验证记录](p4c5-abi5-verification.zh-CN.md)记载的板型为 `osptek-p4-st7102`，ESP32-P4 v3.2。首批只切换 OTA_0 应用镜像。后续[启动时序对照](p4-boot-analysis.zh-CN.md)另外核对了板上引导器并修复 EN 复位。原 ABI 4.7 与无商店 ABI 5.0 构建共用该时序修复，未启用 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`。只替换应用无法给普通引导器增加回滚能力。离线生成的回滚实验包不能用于这块普通配置的板。

[板级分区表](../boards/osptek_p4/idf/partitions.csv)保持不变。

| 区域 | 起点 | 容量 | 更新行为 |
| --- | --- | --- | --- |
| otadata | `0xf000` | 8 KiB | IDF 管理启动选择和试启动状态 |
| ota_0 | `0x20000` | 6 MiB | 仅当前运行 ota_1 时可写 |
| ota_1 | `0x620000` | 6 MiB | 仅当前运行 ota_0 时可写 |
| local | `0xc20000` | `0x3e0000` 字节 | 保持原样 |

更新对象仅为 P4 系统应用。引导器、分区表、NVS、C5、SD 卡及应用数据均无升级写入路径。首次部署要求现场独立核对板型、连接标识、分区、可靠的初始镜像和已部署的回滚引导器。此文的离线验证流程不执行任何设备操作。

## 离线复现

在固件仓库根目录下使用已安装的 ESP-IDF 6.0、C11 主机编译器、Python `cryptography` 和已缓存的锁定组件。

```sh
source ~/esp/esp-idf/export.sh
python -m unittest discover -s tests -p 'test_ota*.py' -v
python tests/ota_lab.py
```

第一条测试命令编译 [C 接收器](../common/update/update.c)，用短读流和两块模拟 flash 执行成功安装、再次升级、验签失败、错误目标、容量不足、降级、传输中断、回读损坏、启动选择失败、确认失败与回滚用例。第二条命令仅在 `build/p2-ota-lab/` 中生成配置和固件，以内存中的临时密钥给实际编译出的镜像签包，在主机模拟 v1 升级到 v2、确认并拒绝重放。该测试私钥随进程退出而消失，产出的实验固件不可用于部署。

## 发行准备

1. 在独立构建目录使用板级 `sdkconfig.defaults`、适用的修订版配置和 [sdkconfig.ota](../boards/osptek_p4/idf/sdkconfig.ota)。该配置开启 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 和 `CONFIG_ASTER_SYSTEM_OTA`。
2. 由部署方提供 `CONFIG_ASTER_OTA_PUBKEY`，格式为非压缩 P-256 公钥的 130 个小写十六进制字符，以 `04` 开头。签发私钥由部署方保管，禁止写入仓库、构建配置或固件。当前版本要求新旧镜像使用相同的信任锚。
3. 每次发布递增 `CONFIG_ASTER_OTA_VERSION`，范围为 1 至 2147483647。该序号独立于 ABI 和 Git 版本。仅接受大于当前确认镜像的序号，同时拒绝降低 IDF 的 `secure_version`。此限制作用于系统更新入口，不能抵御外部重写 flash。此配置不启用会更新 eFuse 的硬件防回滚。
4. 从已批准的部署档案取出**设备上正在使用的**回滚引导器及同一构建的 `config/sdkconfig.h`。打包工具检查此配置和镜像摘要。不同引导器字节对应不同的签包，即使应用相同也需分别签发。配置文件与引导器的来源对应关系由部署方核实。
5. 可选配置 `CONFIG_ASTER_OTA_URL` 指向固定 HTTPS 包地址。留空时禁止拉取。使用系统证书包及主机名验证，要求可信时钟、HTTP 200 和准确的 Content-Length。拒绝重定向、分块传输和禁用服务端证书验证的配置。网络客户端配置的 I/O 超时为 10 秒。

部署方可在离线签发环境中执行如下命令。参数指向部署方提供的文件，输出路径必须尚不存在。加密 PEM 使用 `--ask-passphrase`，口令只经终端提示输入。

```sh
python tools/ota/package.py \
  --image "$APP_BUILD/aster_osptek_p4_bringup.bin" \
  --bootloader "$APPROVED_BUILD/bootloader/bootloader.bin" \
  --key "$SYSTEM_SIGNING_KEY" --ask-passphrase \
  --out aster-update.aota
```

工具只接受带 IDF 尾部 SHA-256 的标准镜像。另带 Secure Boot 签名扇区的镜像暂不支持。系统包签名保护经此入口安装的内容，不替代芯片的安全启动或物理防护。

## 系统操作与状态

固件只向可信系统控制台注册 `aster-ota`。所有操作都需要显式调用。

| 命令 | 行为 |
| --- | --- |
| `aster-ota status` | 报告板型、版本序号、运行槽、引导槽、IDF 状态、自检和最近失效槽。启动检查通过且两槽选择一致时显示 `ready=1`，安装仍需通过忙状态和包检查 |
| `aster-ota install` | 只读 SD 卡根目录的 `aster-update.aota`，系统路径为 `/SD/aster-update.aota` |
| `aster-ota fetch` | 仅从编译时配置的 HTTPS URL 获取同一格式的包 |

安装成功后显示 `OTA result=0 restart required`。当前镜像继续运行，下一次系统重启时进入试启动。运行槽与预选槽不同时禁止再次安装。失败代码 1 至 10 依次表示状态、输入、签名、目标、版本、大小、写入、回读摘要、镜像、启动选择异常。代码 11 表示会话超时或因应用、格式化、电源操作而取消。

### 存储互斥和时限

先退出前台应用。格式化已排队或应用工作任务忙时拒绝更新。更新与 SD 格式化共用应用管理器的文件锁，在加锁前后检查忙状态，直到关闭文件或清理 HTTPS 连接才释放锁。

两种来源均从进入安装流程、等待文件锁之前开始计时。阻塞读写返回后、补写镜像头前，以及调用 `esp_ota_set_boot_partition` 前都会复核单调时钟、任务忙状态和电源管理状态。达到 5 分钟、检测到待处理电源请求或活动入口关闭时，停止后续写入和选槽，释放已获得的资源。已进入的 IDF 阻塞调用会执行到返回，因此命令实际耗时可能超过 5 分钟。选槽调用一旦开始，按 IDF 返回结果处理，不额外改写启动记录。

### 验证与写入顺序

1. 校验当前槽与引导选择一致、状态为 VALID、两槽和 otadata 存在，复核当前镜像仍通过 IDF 验证。只读计算在板引导器的 SHA-256。
2. 先验证签名，再检查板型、P4 芯片 ID、芯片修订范围、引导器、版本和目标槽容量。核对镜像内的固定描述块后才能调用 `esp_ota_begin`。
3. 暂存前 512 字节，以 4096 字节为上限将余下内容通过 `esp_ota_write_with_offset` 写入非活动槽。检查精确 EOF，并将暂存头和目标槽回读数据一起计算 SHA-256。只有与签名清单一致才写入镜像头。读取失败或中途断电不会发布新引导选择。
4. `esp_ota_end` 验证 IDF 镜像，复核实际长度，再通过 `esp_ota_set_boot_partition` 设置下一次启动槽。IDF 负责 otadata 冗余及状态转换。应用不会自行改写 otadata。
5. 试启动进入 PENDING_VERIFY 后，从 `app_main` 开始试启动检查时起计算 60 秒时限。检查显示帧缓冲及扫描、触摸接口、音频、应用工作任务、NVS、网络接口和事件注册、Wi-Fi 服务、控制台命令注册与 REPL 启动、系统公钥。无需连上外网。即便停止计时器成功，调用 `esp_ota_mark_app_valid_cancel_rollback` 前也会复核单调时钟。达到 60 秒、自检失败或确认失败时请求回滚。超时、崩溃或断电导致确认前复位时，由已启用回滚的引导器处理。该流程依赖旧槽仍可启动。

### 包布局

清单为 120 字节，采用小端 `<8sIIHHHH32s32s32s`。各字段依次为 `ASTOTA1\0`、应用字节数、发布序号、芯片 ID、最低和最高修订号、保留零、补零板型、已批准引导器的 SHA-256、完整应用的 SHA-256。清单后接 64 字节 ECDSA P-256/SHA-256 签名（大端 `r || s`），然后是原始 IDF 应用镜像。设备通过 PSA Crypto 验签。应用偏移 288 处的 `.rodata_custom_desc` 用 `<8sI32s132s` 保存格式标记、发布序号、板型及系统公钥。

## 验证边界

2026-12-26 在 ESP-IDF 6.0 的 v3 实验配置上完成 13 项主机测试及真实镜像的离线签包、模拟安装、试启动确认和重放拒绝。主机夹具还覆盖 UART 和 USB 控制台启动失败、计时器延迟、格式化排队和 I/O 期间的取消。该构建的应用大小为 2,503,616 字节（`0x2633c0`），单槽约余 60%。引导器为 `0x5c40` 字节，距分区表仅余 `0x3c0` 字节（960 字节）。调整引导器功能或构建配置时须重新核对空间。

离线试验覆盖交叉编译、生成真实签名、同一 C 接收器和模拟槽。目标板 PSA 硬件加速、实际 flash 写入和掉电、引导器真实回滚、外设自检、计时器调度、SD 卡和 HTTPS 服务联调均未实测。上线前须在已授权且确认身份的测试设备上另行验收。

状态与镜像布局依据 Espressif 的 [ESP-IDF 6.0 P4 OTA 文档](https://docs.espressif.com/projects/esp-idf/en/v6.0/esp32p4/api-reference/system/ota.html) 和 [应用镜像格式](https://docs.espressif.com/projects/esp-idf/en/v6.0/esp32p4/api-reference/system/app_image_format.html)。
