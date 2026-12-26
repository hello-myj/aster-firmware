# 连续相机采集

ABI 5 的 `CAMERA_STREAM` 服务使用已有的 `env.aster_hw_call`，服务号为 17，版本为 1.0，完整操作掩码为 `0x1e`。应用可以先调用 `aster_svc_query(17, 1, 0, &info)` 和 `aster_cam_info` 查询支持情况与原生尺寸。打开、读取和查询流状态需要清单权限 `camera`。关闭无需权限。

| 操作 | SDK 接口 | 成功结果 |
| --- | --- | --- |
| 1 | `aster_cam_stream_open(max_fps, &handle)` | 写入本实例拥有的非零句柄 |
| 2 | `aster_cam_stream_read(handle, pixels, capacity, &frame)` | 复制并消费最新一帧，写入对应的元数据 |
| 3 | `aster_cam_stream_status(handle, &status)` | 查询尺寸、格式、最新元数据和错误，保留未读帧 |
| 4 | `aster_cam_stream_close(handle)` | 停止生产线程，丢弃未读帧，释放句柄和缓冲区 |

每个接口成功时返回 `ASTER_OK`。一台相机同时只允许一个会话。已有会话时再次打开或调用单拍 `aster_cam_read` 会得到 `ASTER_EBUSY`。句柄在关闭、所属实例销毁或撤权回收后失效。错误实例或过期句柄返回 `ASTER_EBADF`。

## 权限与关闭

Zephyr 目前没有供实机用户即时撤销运行中应用相机权限的入口。权限检查发生在应用调用受保护的相机接口时。若运行时发现权限已失效，会拒绝本次调用、回收该实例的相机会话并返回 `ASTER_EPERM`。如果应用没有再调用这些接口，权限位变化本身不会立即停止后台线程。应用应在结束预览时主动关闭，实例销毁时运行时也会清理会话。

调用 `aster_cam_stream_close` 后，应用应检查返回值。即使底层关闭出错，已关闭的会话也会停止回调并使句柄失效。请清除本地句柄并向用户报告错误，避免重复关闭旧句柄。异常退出或撤权触发的清理没有单独的关闭返回值，驱动会记录硬件关闭失败。

S3 驱动分别检查 DMA 停止和传感器 PWDN 引脚配置。即使 DMA 停止失败，驱动也会尝试让传感器进入掉电状态。

- 配置了 PWDN 的板卡每次关闭最多尝试三次，重试间隔 2 毫秒。如果三次均失败，驱动会记录错误，传感器可能仍处于上电状态。仅 PWDN 失败时，关闭返回 `ASTER_EIO`，已安全停止的 DMA 缓冲区会被释放。
- 停止 DMA 失败时，关闭优先返回对应错误。驱动会保留可能仍由硬件持有的缓冲区，避免释放后继续写入。
- 下次启动流或单拍前，驱动先重试未完成的关闭操作。若仍无法完成，启动返回错误。单拍关闭失败时不会把这一帧写入应用缓冲区或文件。

## 读取约定

- `max_fps` 的范围是 1 至 30，限制交付频率。实际帧率受传感器、预热和处理速度影响。
- `status.format` 为 `ASTER_PIXEL_RGB565`。每行紧密排列，像素按小端存放。红色 `0xf800` 对应字节 `00 f8`。缓冲区至少需要 `status.frame_bytes` 字节，即 `width × height × 2`。
- 整个 `capacity` 范围和 12 字节的 `aster_cam_frame_t` 必须位于当前线性内存中，起始地址非零，彼此不重叠。允许非对齐地址。失败保留应用原有输出，参数错误不会消费帧。
- `status.ready` 为 1 表示存在未读帧。没有新帧时读取返回 `ASTER_EAGAIN`，应在后续事件重试。发生终止性错误后，`status.last_error` 和读取返回相同的负错误码，此时关闭会话后再尝试打开。
- `frame.sequence` 从 1 开始。`frame.timestamp_ms` 是主机单调时钟上的毫秒值。`frame.dropped` 累计应用尚未读取就被新帧覆盖的次数。预热、主动限速跳过的帧和传感器内部丢帧不计入。三个值都按 32 位无符号数回绕。状态结构为 40 字节，其中 `latest` 是最近一次交付的元数据。

下面的示例给预览保留 150 KiB。应用应根据自己的内存预算调整容量，并在退出或不再预览时调用 `preview_stop`。

```c
#include <aster/aster.h>

static aster_handle_t camera;
static uint8_t pixels[320 * 240 * 2];
static aster_cam_frame_t frame;

static int preview_stop(void)
{
    int rc = camera ? aster_cam_stream_close(camera) : ASTER_OK;
    camera = 0;
    return rc;
}

static int preview_fail(int cause)
{
    int rc = preview_stop();
    /* Revocation may already have reclaimed the handle. */
    return rc && rc != ASTER_EBADF ? rc : cause;
}

static int preview_start(void)
{
    aster_cam_stream_status_t status;
    int rc = aster_cam_stream_open(10, &camera);
    if (rc)
        return rc;
    rc = aster_cam_stream_status(camera, &status);
    if (!rc && status.frame_bytes > sizeof(pixels))
        rc = ASTER_ENOSPC;
    return rc ? preview_fail(rc) : ASTER_OK;
}

static int preview_poll(void)
{
    int rc = aster_cam_stream_read(camera, pixels, sizeof(pixels), &frame);
    if (rc != ASTER_OK && rc != ASTER_EAGAIN)
        return preview_fail(rc);
    return rc;
}
```

## 设备与模拟器

S3 GC0308 适配器一次启动 DVP，使用三个 DMA 缓冲区，跳过前四帧，然后在后台线程处理并归还每个缓冲区。公共模型保留一帧独立的 RGB565 数据。以 320 × 240 为例，四帧合计 614400 字节，另有线程栈和应用自己的读取缓冲区。后台不持有任何应用内存地址。正常关闭会等待生产线程退出后再释放会话数据。

未声明相机或未注册驱动的板卡（包括当前 P4C5 配置）不提供流服务，调用会返回 `ASTER_ENOTSUP` 或 `ASTER_ENODEV`。

模拟器使用配置的相机图像或测试注入的画布。按模拟时钟计算已到期的帧，在读取或查询状态时采样最新画布。相同周期内已生成的帧不会随画布变化。大幅推进时钟只需采样一次。静态图像会产生序号不同、像素相同的帧。模拟器不会访问桌面摄像头。

## 离线验证

在固件仓库根目录运行下列命令。测试通过模拟传感器和 pthread 运行原生桥接、公共模型及 S3 生产线程，并注入 PWDN 短暂失败、持续失败、GPIO 控制器失联和 DMA 停止失败，检查重试次数、错误返回、旧句柄失效与缓冲区释放。

```sh
CAMERA_TEST_CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -no-pie" \
  python3 -B tests/test_camera_stream.py -v
```

在模拟器仓库根目录运行 `node --test test/camera-stream.test.js`。夹具用合成画布和可控时钟验证像素、限速、覆盖计数、越界、模拟撤权和异常退出。离线验证无法确认实际传感器时序、持续帧率、板上内存余量或 PWDN 的实际电气状态。
