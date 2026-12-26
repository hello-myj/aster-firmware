# ESP32-P4 启动复位日志分析

`tools/validation/p4_boot_report.py` 使用 Python 标准库读取已有日志。它不会连接串口、探测设备、运行引导器或修改启动配置。唯一可选写入项是 `--output` 指定的 JSON 报告。原始串口记录可能含有用户信息，请保留在本地。

## 复现

在固件仓库根目录执行。使用与采集时引导器对应的旧构建制品。只分析复位顺序时可以同时省略 `--bin` 和 `--elf`。

```powershell
$logs = "build/p4-service-evidence"
$loader = "build/osptek-p4/bootloader/bootloader"
python -B tools/validation/p4_boot_report.py $logs --bin "$loader.bin" --elf "$loader.elf" --json --output "$logs/p2-boot-report.json"
python -B tools/validation/p4_boot_report.py $logs --require-clean
python -B tools/validation/p4_boot_report.py "$logs/software-restart.log" --require-clean
python -B tests/test_p4_boot_report.py -v
```

目录输入按名称排序处理 `boot-*.log`，再处理存在的 `software-restart.log`。也可传入一个或多个文件。按原始文件字节的 SHA-256 去重，`captures[].inputs` 记录从 1 开始的输入序号，`sha256` 用于本地核对。相同文本若换行编码不同，会视为不同输入。报告不回显路径、原始日志行、项目名、用户配置或原始栈数据。

| 退出码 | 含义 |
| --- | --- |
| 0 | 已完成分析。未指定严格模式时，存在复位异常仍可正常产出报告。 |
| 1 | 指定 `--require-clean` 后，至少一份记录不满足单次完整启动条件。 |
| 2 | 参数、输入或制品校验失败。若仅故障记录与制品无法对应，报告保留观测值，省略地址解释并返回 2。 |

`--json` 在标准输出打印详细报告。`--output` 指定单独的 `.json` 文件。未指定 `--json` 时，标准输出仅列出汇总、日志摘要前缀及复位次序。

## 如何解读

每个 `ESP-ROM:esp32p4` 标记开始一段启动记录，紧随其后的首个 `rst:` 归入同一段。再次出现 `rst:` 时即使 ROM 标记缺失也会另起一段。截断的首段若保留异常或加载标记，工具也会保留它。每段有独立的 `markers` 行号、复位原因、入口、横幅、应用分区偏移、`app_main` 和故障记录。行号从 1 开始。缺少某条日志只能说明当时未观测到对应标记。

严格模式要求只有一段启动，依次看到 ROM、复位、入口、二级引导横幅、应用分区加载和 `Calling app_main()`，且无 panic 和看门狗记录。当前仅将本批日志中明确识别的 `POWERON` 与 `SW_CPU_RESET` 作为正常复位原因。未知原因、日志不完整、重复启动均无法通过。多段记录的末段完整到达 `app_main` 且没有 panic 时，`recovered` 为真，`clean` 仍为假。这一结论不代表应用随后一直健康运行。

## 已有记录的结果

本次离线分析使用 [ABI 5.0 验证记录](p4c5-abi5-verification.zh-CN.md) 同批留存日志。计数只适用于这些记录，不能用于估计硬件故障概率。

| 样本 | 原始文件数 | 去重后 | 观察结果 |
| --- | ---: | ---: | --- |
| `boot-*.log` | 11 | 9 | 各有两段启动，先为 `POWERON`，随后为 `HP_SYS_HP_WDT_RESET`。首段均已打印入口，未见二级引导横幅和应用分区加载标记。 |
| `software-restart.log` | 1 | 1 | 仅一次 `SW_CPU_RESET`，按序进入应用。 |

10 份不同记录合计 19 个复位标记。9 次看门狗复位后的启动都记录了从偏移 `0x20000` 加载应用并调用 `app_main`。其中两份记录在首次启动时出现 `Load access fault`。完整目录的严格检查返回 1，单独检查软件重启记录返回 0。

## 校验故障地址

给定制品时，先检查 ESP32-P4 BIN 头部、段边界、校验字节和尾部 SHA-256。再核对 32 位小端 RISC-V ELF 的入口和 `PT_LOAD` 段，按加载地址逐字节比对。允许 ELF 段包含未装入镜像的前缀，以及 BIN 段末最多三个对齐零字节。对齐填充不会计入可执行字节。工具只支持本项目使用的平坦地址布局和带尾部摘要的镜像。

仅对尚未观测到应用加载的故障段尝试关联。要求该段的 ROM 入口、各次 `load` 地址及长度与镜像一致，并且在同一次 panic 的连续栈行里找到完整 32 字节摘要。栈字按小端排列，可跨行匹配。比较对象是 BIN 末尾保存的摘要，按除去最后 32 字节后的镜像内容计算。该检查用于关联离线材料，不能代替板上镜像回读或签名验证。

这两份 panic 的栈均在距栈转储起点 368 字节处匹配旧引导器尾部摘要。对应该版镜像的实际加载范围如下，右端点均不包含在内。

| 起点 | 终点 | 属性 |
| --- | --- | --- |
| `0x4ffb60d0` | `0x4ffb76b0` | 数据 |
| `0x4ffac2c0` | `0x4ffad25c` | 可执行 |
| `0x4ffaefc0` | `0x4ffb25a4` | 最后两个字节为零填充 |

两次故障均记录 `PC=0x4ffb41c8`、`RA=0x4ffad12a`。**PC 位于全部三个加载段之外。** 在 `RA-4=0x4ffad126` 处，已匹配的可执行字节可解码为写回返回地址寄存器的直接 `jal`，目标为 `0x4ffb21c8`，与报告的 PC 不同。该位置只能作为候选调用点。已有验证记录中关于时钟初始化的线索不能据此确认为故障函数。现有日志无法确定根因，也无法区分复位时序、运行状态或其他因素的影响。
