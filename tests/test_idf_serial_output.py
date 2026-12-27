"""Run the actual IDF response writer with bounded USB and UART stubs."""
import unittest
from test_waveshare import ROOT, run_c


class ControlOutput(unittest.TestCase):
    def test_control_lines_use_the_selected_console(self):
        serial = (ROOT / "systems/espidf/components/aster_transfer/serial.c").read_text()
        writer = serial[serial.index("static int control_line("):serial.index("static int receive(")]
        for usb in (0, 1):
            with self.subTest(usb=usb):
                run_c(f"#define CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG {usb}\n" + r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CONFIG_ASTER_BOARD_ID "fakepod-s31"
#define ASTER_ABI_MAJOR 5
#define ASTER_ABI_MINOR 0
#define pdMS_TO_TICKS(ms) (ms)
static int aster_storage_mounted(void) { return 1; }
static int aster_sysinfo_has_feature(unsigned bit) { return bit == 0; }
static char wire[256];
static int usb_writes, console_writes, flushes, fail, short_write;

static int usb_serial_jtag_write_bytes(const void *data, size_t n, unsigned ticks)
{
    assert(n < sizeof(wire) && ticks > 0 && ticks <= 1000);
    usb_writes++;
    if (fail) return 0;
    memcpy(wire, data, n);
    wire[n] = 0;
    return (int)n - short_write;
}
static int console_printf(const char *fmt, ...)
{
    console_writes++;
    if (fail) return -1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(wire, sizeof(wire), fmt, ap);
    va_end(ap);
    return n;
}
static int console_flush(FILE *stream)
{
    assert(stream == stdout);
    flushes++;
    return 0;
}
#define printf console_printf
#define fflush console_flush
''' + writer + r'''
int main(void)
{
    const char *tests[] = {"ACK 0", "ACK 33553920", "RESUME 512", "ERR retry", "OK", "DROP 0"};
    for (unsigned i = 0; i < sizeof(tests) / sizeof(*tests); ++i) {
        char expected[64];
        snprintf(expected, sizeof(expected),
                 CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG ? "\r\n%s\r\n" : "\n%s\n", tests[i]);
        assert(control_line(tests[i]) == 0);
        assert(!strcmp(expected, wire));
    }
    assert(!ping(0, NULL));
    assert(strstr(wire, "PONG sd=1 product=aster target=riscv abi=5.0 caps=1 "));
    assert(strstr(wire, " board=fakepod-s31 drop=crc32"));
    fail = 1;
    assert(control_line("ACK 512") == -EIO);
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    fail = 0;
    short_write = 1;
    assert(control_line("ACK 512") == -EIO);
    char oversized[300];
    memset(oversized, 'X', sizeof(oversized)-1);
    oversized[sizeof(oversized)-1] = 0;
    assert(control_line(oversized) == -EMSGSIZE);
    assert(usb_writes == 9 && !console_writes && !flushes);
#else
    assert(!usb_writes && console_writes == 8 && flushes == 7);
#endif
    return 0;
}
''')
