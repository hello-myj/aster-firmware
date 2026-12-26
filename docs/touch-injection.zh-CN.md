# P4C5 前台应用触摸回归

在鱼鹰光电 P4C5 的独立 ESP-IDF 测试配置中打开 `CONFIG_ASTER_TOUCH_INJECTION=y`。此选项默认关闭，发布镜像请保持关闭。启用后，能访问调试串口的人可以操作正在运行的应用，请用测试数据。应用的 `aster_cli_exec` 无权调用这些命令。

## 跑一轮双指操作

用 `aster app run <应用 ID>` 启动待测应用。发送 `aster app touch state`，等到 `ready=1`，确认屏幕尺寸和槽位数。在 480×480 的 P4C5 上，下面的命令先将两个手指按下，再移动第二指，最后依次抬起。

```text
aster app touch down 0 100 200
aster app touch down 1 300 200
aster app touch move 1 330 210
aster app touch state
aster app touch up 0
aster app touch state
aster app touch up 1
aster app touch state
```

每条动作命令返回 `APP command result=0` 表示已入队。脚本应在每个检查点轮询 `state`，设置超时，等到 `pending=0` 后再核对结果。新启动的应用没有其他注入时，三个检查点的 `active` 依次为 `0x3`、`0x2`、`0x0`，`delivered` 依次为 3、4、5。第一个检查点在 1:1 画布上的预期输出如下。

```text
TOUCH ready=1 width=480 height=480 slots=5 active=0x3 pending=0 delivered=3 slot=1 action=2 x=330 y=210
```

`active` 的第 N 位对应注入槽位 N。`delivered` 统计应用事件循环取出的注入事件，包含取消时补发的抬起。`slot action x y` 记录最近一次事件，按下、移动和抬起分别为 1、2、3。输入使用面板像素，原点在左上角，坐标须小于 `width` 和 `height`。事件和 `aster_input_touch` 返回应用坐标。启用 `SCALE_FIT` 时按画布缩放并将黑边触点夹到画布边缘。应用是否完成绘制还需根据其输出或截图确认。

## 点按、滑动和取消

下列命令可分别试用。要观察完整手势，请等 `pending=0` 后再发送下一条。

```text
aster app touch tap 240 240
aster app touch tap 240 240 800
aster app touch swipe 240 479 240 150 300
aster app touch cancel
```

- `tap X Y [MS]` 默认按住 60 毫秒。`swipe X0 Y0 X1 Y1 MS` 做直线插值。两者都使用槽位 0，时长范围 1 到 5000 毫秒，从按下事件分发时开始计时。应用帧率会影响实际进度。
- `cancel` 可单独发送。自动化脚本可在退出时调用，丢弃未执行动作，为已按下的手指补发抬起。手动按下后，队列空且 15 秒没有新动作也会自动抬起。暂停、恢复、退出应用会清空注入状态与计数。
- 队列最多容纳 32 个事件。一次点按占 2 个，滑动占 3 到 32 个。空间不足或手动触点尚未安排抬起时提交整段手势会返回 `-5`。参数越界返回 `-1`，重复按下、移动未按下的手指或当前不能注入返回 `-12`，没有可用触摸设备返回 `-16`。
- 注入只进入前台应用，边缘滑动不会触发系统面板或退出确认。桌面、暂停期间和系统面板遮挡时不能开始注入。真实触摸会打断注入并照常进入系统手势处理。此方法无法验证 I²C、触控芯片和屏幕校准，仍需用真手指验收。

## 主机测试

在固件仓库根目录使用带 GCC 的 Linux 环境运行以下命令。测试在临时目录编译实际输入服务和事件分发循环，模拟计时、物理触点和来宾内存。

```sh
python3 -B -m unittest discover -s tests -p 'test_touch_inject.py' -v
```
