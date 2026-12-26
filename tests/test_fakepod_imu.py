"""Check IMU registration, touch independence and recovery after I2C errors."""
import unittest

from test_waveshare import ROOT, run_c


class FakePodImu(unittest.TestCase):
    def test_first_probe_and_later_read_errors_recover(self):
        root = ROOT / "boards/fakepod_s31/idf/main"
        board = (root / "board_input.c").read_text()
        main = (root / "main.c").read_text()
        imu = board[board.index("static int imu_configure("):board.index("esp_err_t fakepod_input_init(")]
        callbacks = main[main.index(".imu_read ="):main.index(".max_touch_points =")]
        run_c(r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef unsigned TickType_t;
typedef void *i2c_master_bus_handle_t;
typedef struct { unsigned dev_addr_length, device_address, scl_speed_hz; } i2c_device_config_t;
static void *imu, *imu_lock;
static bool imu_ready, imu_retry_pending, fail_read, locked, device_ok, mutex_ok;
static unsigned imu_retry_at, imu_read_errors, now, probes, writes;
#define I2C_ADDR_BIT_LEN_7 7
#define FP_IMU_ADDRESS 0x6b
#define ESP_OK 0
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGI(tag, fmt, status, ...) ((void)(status))
static int i2c_master_bus_add_device(void *bus, const i2c_device_config_t *cfg, void **out) {
    assert(bus && cfg->device_address == FP_IMU_ADDRESS);
    if (!device_ok) return -1;
    *out = bus;
    return ESP_OK;
}
static unsigned removed;
static int i2c_master_bus_rm_device(void *device) { assert(device); removed++; return ESP_OK; }
static void *xSemaphoreCreateMutex(void) { return mutex_ok ? &locked : NULL; }
int fakepod_imu_read(float *, float *, float *, float *, float *, float *);
static TickType_t xTaskGetTickCount(void) { return now; }
#define vTaskDelay(ticks) (now += (ticks))
static bool xSemaphoreTake(bool lock, int ticks) {
    assert(lock && !locked && ticks == 0);
    return locked = true;
}
static void xSemaphoreGive(bool lock) { assert(lock && locked); locked = false; }
static int write_register(bool device, uint8_t reg, uint8_t value) {
    assert(device && locked && reg); (void)value; writes++; return 0;
}
static int read_register(bool device, uint8_t reg, void *out, size_t len) {
    assert(device && locked);
    if (reg == 0) {
        assert(len == 1);
        *(uint8_t *)out = ++probes == 1 ? 0xff : 0x05;
        return 0;
    }
    assert(reg == 0x35 && len == 12);
    memset(out, 0, len);
    ((uint8_t *)out)[5] = 0x20;
    return fail_read ? -1 : 0;
}
""" + imu + r"""
static int fakepod_touch_read(uint32_t *x, uint32_t *y) { (void)x; (void)y; return 0; }
static void check_callbacks(int touch, bool expect_imu) {
    struct {
        int (*imu_read)(float *, float *, float *, float *, float *, float *);
        int (*touch)(uint32_t *, uint32_t *);
    } io = {
""" + callbacks + r"""
    };
    assert((io.imu_read != NULL) == expect_imu);
    assert((io.touch != NULL) == (touch == ESP_OK));
}
int main(void) {
    float v[6];
    #define READ() fakepod_imu_read(v,v+1,v+2,v+3,v+4,v+5)
    imu_init(&now); /* No device. */
    check_callbacks(ESP_OK, false);
    assert(READ() == -ENODEV && !probes && !removed);
    device_ok = true;
    imu_init(&now); /* No mutex. */
    check_callbacks(ESP_OK, false);
    assert(READ() == -ENODEV && !probes && removed == 1 && !imu);
    mutex_ok = true;
    imu_init(&now); /* First register probe fails; the callback can retry. */
    check_callbacks(-1, true);
    check_callbacks(ESP_OK, true);
    assert(!imu_ready && !locked && probes == 1);
    now = 999; assert(READ() == -EAGAIN && probes == 1);
    now++; assert(READ() == 0 && probes == 2 && writes == 5 && imu_ready);
    assert(v[2] > 9.80f && v[2] < 9.81f);
    fail_read = true;
    for (int n = 0; n < 3; ++n) assert(READ() == -EIO && !locked);
    check_callbacks(-1, true);
    fail_read = false;
    assert(READ() == 0 && imu_ready && writes == 10 && probes == 3);
    return 0;
}
""")
