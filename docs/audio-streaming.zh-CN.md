# MP3 分段流输入与在线音乐（ABI 3.10）

本页保留分段 MP3 接口在 ABI 3.10 引入时的资源测量。使用当前 SDK 的应用应查询 `audio-stream`；从 HTTP 下载还需要 `http` 能力和 `net` 权限。此流接口由应用提供压缩数据，FAKE POD 从 SD 播放则由系统媒体服务管理会话。[HTTP 调试](network-http-cli.zh-CN.md) · [本地播放](fakepod-s31-hifi-design.zh-CN.md)

## 实现边界

- 公共契约：`contract/include/aster/audio_stream.h`，open/write/finish/status/close五接口，feature18 `audio-stream`。正数会话句柄属于当前APP；数据先复制后返回，不保留WASM指针。退出、trap与初始化失败统一回收。
- 后端：32 KiB PSRAM输入环＋16 KiB连续解码窗口，复用minimp3和I²S输出；音质优化分支按MP3源采样率输出，详见[音质验证](audio-quality.zh-CN.md)。预缓冲约24 KiB或EOF后播放，欠载重新缓冲。按窗口跳过ID3，不整首复制或写SD。
- SDK示例：`apps/online-music`，申请公开128kbps MP3地址，固定2KiB待写块，保存部分写入尾部；成功HTTP EOF才finish，等待DONE，失败直接close。切歌先回收旧会话。
- 五个 SDK 接口在 ABI 5 共用 `env.aster_media_call`。源码模拟器未提供 `audio-stream`，依赖该能力的应用应在实机上验证。[离线 PCM 模型](https://github.com/hello-myj/aster-sim/blob/main/docs/continuous-audio.md)单独测试未压缩采样。

## 网络配置与资源

日常HTTPS配置补齐16KiB TLS记录缓冲；旧日常配置继承1500字节，而N2诊断配置已经是16384，导致两者不一致。修正后微雪直连海外站点TLS握手成功。但海外源实测供给不足以播放320kbps，最终改用国内网络源。

两板TCP接收窗口由2KiB调为8KiB，RX packet 8→24、RX fragment 24→80（256B各片，共20KiB载荷池）。两条8KiB窗口外预留约4KiB载荷余量；还需包描述符、协议栈和系统并发验证，不能据此宣称永不丢包。服务公开TCP/HTTP队列仍为2KiB，最大连接数仍为2、HTTPS最多1，不增加无限缓存。

微雪构建：内部DRAM段184688B，IRAM74720B，修改网络池前后DRAM段不变；PSRAM静态段257568→274496B，增加16928B。该工程将这些网络池数据映射到PSRAM。TLS堆96KiB、内核动态堆96KiB、屏幕40MHz双8KiB内部中转保持原配置。音频会话另按需分配48KiBPSRAM和既有音频线程/解码器；不能把静态预留或WAMR上限误报成实际应用活跃使用量。

## 来源与验证原则

默认使用网易云站点的未登录HTTP端点获取三首示例元数据和当次公开播放地址；只接受code200、MP3、非试听限制且实际返回的URL，限定music.126.net CDN。不是承诺稳定的第三方开放API，不绕过付费/登录限制，不附带音乐素材，不意味着获得商用/再分发版权。可用状态取决于平台。本轮以开发板直连为准；PC使用VPN，PC能访问不等于开发板可访问。

## 验证记录

主机ASan/UBSan：输入环跨尾部、写满/读空、顺序完整性；真实native桥的WASM越界、未对齐状态、外部APP句柄、部分接受、EAGAIN关闭、退出回收通过。原TCP/HTTP服务和ABI兼容测试通过。SDK有界JSON按字节输入、Unicode、嵌套属性与字段上限测试通过。

微雪实机音频自检通过：131072B合法MP3前缀解码6456ms、89次部分写入、实际缓冲写满、暂停冻结/恢复、finish后拒写、正常EOF、空流及非法ID3失败、旧句柄拒绝。最后故意留空会话不关闭，再停止APP验证runtime回收，随后重新播放可申请会话。临时测试APP已卸载。原始日志和样本不入Git。

可复现自检生成器（输出目录必须为空，MP3样本64–256KiB，需含至少2秒音频）：

```bash
python tools/validation/audio_stream_check.py --sdk ../aster-sdk \
  --sample /path/to/sample.mp3 --output /tmp/aster-stream-check
```

构建生成`test.audio.stream.ast`后用SDK部署、运行，观察`STREAMCHECK PASS`。完成后停止、卸载并删除传输的AST文件。测试样本、生成工程、包和串口日志都放在仓库之外。

微雪国内在线音乐：优化前128kbps供给约12–13KiB/s，欠载持续增长；单改8KiB窗口仍约11KiB/s，约54秒检测到10次欠载。后续将底层TCP改为每轮最多4次非阻塞接收（总量仍2KiB）、HTTP内部块1024→2048B，并将音乐静态页面全屏绘制限制到5fps、网络仍按30fps事件推进：微雪约58秒测试（含约3秒暂停）得到48408ms PCM输出进度，欠载0，输入环维持32000–32768B；接收825344B时完整MP3总量3576621B，eof=0，确认并非下载完才播放。用户实体听感确认“现在连续播放正常”。不能将背压限速后的16KiB/s当作网络峰值吞吐。HTTP单请求PSRAM23312B、线程栈8192B；内核动态堆used32780/free65284B，libc used72404/free43444B。LCKFB新配置已构建通过，但本次未接入，流式播放及扩大协议池的真实并发峰值仍待实机补测。不得标记本增量已双板验收。

最终控制回归：三首示例曲目分别在国内CDN直连播放，三轮欠载均为0；上一会话关闭后切歌成功，UI停止后HTTP和原始TCP均active=0、closing=0、psram=0。临时检查APP及传输AST文件已清理，在线音乐保留安装并恢复第一首前台播放，串口已释放。此项不包含LCKFB实体播放验收或长时并发压力验收。
