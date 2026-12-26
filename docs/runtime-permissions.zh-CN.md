# P4C5 当前应用的运行时权限

在可信的物理串口上执行以下命令。先用 `aster app list` 确认运行或暂停中的应用 ID，再查询该应用。下面以已声明 `fs` 和 `pcm` 的 `demo.sound` 为例。

```text
aster app permissions demo.sound
PERMISSIONS app=demo.sound declared=0x81 effective=0x81 pending=0x00
aster app revoke demo.sound pcm
PERMISSIONS app=demo.sound declared=0x81 effective=0x01 pending=0x80
aster app permissions demo.sound
PERMISSIONS app=demo.sound declared=0x81 effective=0x01 pending=0x00
aster app grant demo.sound pcm
PERMISSIONS app=demo.sound declared=0x81 effective=0x81 pending=0x00
```

每次修改一个权限。命令结果由串口另行打印为 `APP command result=...`。成功返回 `0`。应用内的 `aster_cli_exec` 没有这些管理命令，即使应用拥有 `cli` 权限也无法使用它们。

| 字段 | 读法 |
| --- | --- |
| `declared` | 启动本次实例时的清单权限上限 |
| `effective` | 此刻允许使用的权限 |
| `pending` | 已经禁止新操作，等待 VM 完成撤权清理的权限 |

撤权会立即阻止后续需要该权限的调用。已通过检查的同步操作可能完成。VM 在下一次回调前、暂停轮询或本次运行结束时清理资源。清理期间可以发送 `grant`，相应权限要等清理完成才生效。再次查询，看到对应的 `pending` 位清零后即可核对 `effective`。已关闭的句柄不会恢复，应用需要重新打开资源。

| 权限 | 位 | 撤销后的行为 |
| --- | ---: | --- |
| `fs` | `0x01` | 关闭文件和目录，停止本次运行启动的文件播放，禁止后续文件访问 |
| `kv` | `0x02` | 禁止读写和删除键值 |
| `appmgr` | `0x04` | 禁止管理应用，取消尚未执行的应用交接 |
| `sd` | `0x08` | 关闭经 `/sd` 打开的文件、目录和文件播放。使用 `/sd` 还需要 `fs`。不关闭经 `/data`、`/cache`、`/assets`、`/music` 打开的资源 |
| `wifi` | `0x10` | 禁止后续 Wi-Fi 管理和 CLI 重连。系统已有连接和已提交给系统的操作保持原状 |
| `net` | `0x20` | 注销当前网络会话和事件，取消对应的 TCP、UDP、HTTP、MQTT、WebSocket 任务 |
| `cli` | `0x40` | 禁止应用内 CLI 调用 |
| `pcm` | `0x80` | 取消当前实时 PCM 播放流和排队样本 |
| `mic` | `0x100` | 请求取消阻塞录音，关闭当前麦克风采集流。播放流独立 |
| `camera` | `0x200` | 禁止相机读取。授予权限不会新增板端硬件能力 |
| `ipc` | `0x400` | 取消待交付或尚未读取的应用间消息 |
| `ime` | `0x800` | 撤销输入请求、未读取的结果和输入法的单次回复资格 |

文件关联的两端均需 `fs` 和 `sd`。撤销任一权限也会取消相应的交接。各实例重新授权后需要重新发起请求。文件内容、消息以及输入文字不写入权限日志。

应用若已提交安装并请求退出，在安装执行前撤销 `appmgr`、`fs` 或 `kv` 会使本次退出走停止流程，取消排队安装。撤权不会清除已有文件、键值、应用已复制到内存的数据或已完成的操作。系统播放器可以跨应用运行，撤权只处理本次运行启动的文件播放。

没有活动实例、正在停止或运行裸诊断镜像时返回 `ASTER_ESTATE`。ID 不匹配返回 `ASTER_ENOENT`。清单未声明的已知权限返回 `ASTER_EPERM`。未知名称和参数数量错误返回 `ASTER_EINVAL`。查询和授权均不会启动应用。

权限修改只在本次运行内有效，不改安装清单或持久化授权。应用退出、崩溃或切换后，下一次启动从自己的清单重新计算权限。此命令用于有物理访问控制的调试环境。

## 离线回归

在 Linux 或 WSL 的仓库 `tests` 目录执行。测试使用 C 编译器、pthread、ASan 和 UBSan，构建产物写入临时目录。

```sh
python3 -B -m unittest -v test_runtime_permissions test_touch_inject test_pcm test_audio_effect_engine test_player test_install_io test_net_unified test_net_event test_runtime_faults test_service_gate
```
