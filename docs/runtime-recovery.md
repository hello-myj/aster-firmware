# APP 回调期限

## 实例化和事件内存

固件检查导入是否已解析，并拒绝在实例化期间自动执行的构造函数导出。设备上的初始化逻辑应从 `aster_app_init` 进入。SDK 也在生成 AOT 前拒绝 WASM start 节。ESP-IDF 会在实例化前核对 AOT 是否含有启动函数。

一个实例只保留一个事件槽偏移。每次调用应用后，线性内存可能已经移动，宿主下次投递前重新取得地址。最大内存与初始内存相差不超过一页的 SDK 工程使用链接器预留的 `__aster_event_slot`。该导出是只读 i32 全局，指向应用内的一块事件缓冲。其他工程从运行时受管堆分配一次。应用退出时随实例回收，避免异常后再次运行应用的释放函数。

## 鱼鹰 P4C5（ESP-IDF）

[应用工作线程](../systems/espidf/components/aster_apps/apps.c)负责执行和回收实例。独立任务每 20 ms 调用一次[运行时看门狗](../systems/espidf/components/aster_runtime/runtime.c)。每次生命周期或事件回调的默认期限为 2000 ms，可通过 `CONFIG_ASTER_APP_WATCHDOG_MS` 调节。同步宿主调用也计时。受监控的图片解码每次报告进度时可延长期限，同一次回调内的所有解码合计最多延长 10000 ms。

运行时用 64 位单调时钟计时。回调返回时再次检查最终期限，即使轮询任务尚未运行，到达或超过期限也按超时处理。仍在执行的回调由看门狗请求 WAMR 中断。超时和手动停止以先被运行时接受的请求为准，重复请求不会再次中断实例。

- 超时会输出回调名和 `callback timed out`，应用结果为 `ASTER_ETIMEDOUT`（-8），状态为 CRASHED。
- 串口执行 `aster app stop` 请求强制停止，结果为 0，状态为 STOPPED。上述两种停止路径均跳过剩余应用回调。应用自行调用 `aster_app_exit` 时仍走正常生命周期。
- 实例退出后由工作线程统一回收定时器、网络、音频、文件、图形和虚拟机资源。验证恢复时可用 `aster app list` 查看状态，再启动一个正常应用，结合串口的启动原因、异常回溯和应用日志确认设备是否重启。

可中断 AOT 依赖配套编译器插入检查点。阻塞中的宿主函数仍需自行返回或响应取消。看门狗不会在另一线程强制释放执行中的实例。

## ESP32-S3（Zephyr）

以下为 [Zephyr 看门狗](../systems/zephyr/runtime/aster_watchdog.c)的配置和复位行为。

设备上的普通 Xtensa AOT 不能在纯计算循环里被异步打断。回调超过期限时，ESP32-S3 整片复位，记下阶段和应用，回到桌面，不自动重开该应用。

### 默认期限

- init/start：15000 ms（`CONFIG_ASTER_APP_INIT_TIMEOUT_MS`）
- event/pause/resume：5000 ms（`CONFIG_ASTER_APP_EVENT_TIMEOUT_MS`）
- stop/destroy：3000 ms（`CONFIG_ASTER_APP_STOP_TIMEOUT_MS`）

计时包含这次回调里的同步宿主调用。长时间的网络、文件或录音放到后续帧或定时事件里做。`CONFIG_ASTER_APP_WATCHDOG` 默认打开，每 10 ms 检查一次。

回调正常返回或 Trap 时解除计时，并在原来的工作线程里释放文件、精灵、执行环境和字体会话。已经返回但超时的回调按失败处理。

复位会重启其他设备服务。已经正常关闭的存档会保留。

### 诊断

- Trap 文本在清除运行时异常缓冲之前复制。
- init 拒绝、生命周期 Trap 和事件 Trap 记为 CRASHED。
- stop/destroy 不返回时，不从另一条线程拆掉仍在执行的模块，靠复位回到干净状态。

`aster app fault` 只存在于打开了 `CONFIG_ASTER_PKG_FAULT_INJECTION` 的诊断固件，不属于应用 SDK。
