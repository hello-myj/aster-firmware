"""Check P4 audio probing before touch and recovery from a failed bus open."""
import unittest
from test_waveshare import ROOT, run_c


class P4ControlBus(unittest.TestCase):
    def test_independent_clients(self):
        board = ROOT / 'boards/osptek_p4/idf'
        src = (board / 'port/control_bus.c').read_text()
        main = (board / 'main/main.c').read_text()
        self.assertIn('osptek_control_bus(&i2c_bus)', main)
        self.assertNotIn('i2c_new_master_bus(', main)
        self.assertIn('esp_lcd_panel_io_del(tp_io_handle)', main)
        audio = (ROOT / 'systems/espidf/adapters/es8311_i2s/port.c').read_text()
        probe = audio[audio.index('const struct device *aster_idf_audio_i2c('):
                      audio.index('const struct device *aster_idf_audio_i2s(')]
        run_c(r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
typedef int esp_err_t;
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
enum {ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE, I2C_CLK_SRC_DEFAULT,
      I2C_ADDR_BIT_LEN_7, CONFIG_ASTER_P4_TOUCH_SCL_GPIO=8, CONFIG_ASTER_P4_TOUCH_SDA_GPIO=7};
typedef struct {
    int clk_source,i2c_port,scl_io_num,sda_io_num,glitch_ignore_cnt;
    struct {bool enable_internal_pullup;} flags;
} i2c_master_bus_config_t;
typedef struct {int dev_addr_length,device_address,scl_speed_hz;} i2c_device_config_t;
static int opens, adds, controller, peripheral;
esp_err_t osptek_control_bus(i2c_master_bus_handle_t *);
static int i2c_new_master_bus(const i2c_master_bus_config_t *cfg,i2c_master_bus_handle_t *bus)
{
    assert(cfg->i2c_port==1 && cfg->scl_io_num==8 && cfg->sda_io_num==7);
    assert(cfg->flags.enable_internal_pullup);
    void *nested=&controller;
    assert(osptek_control_bus(&nested)==ESP_ERR_INVALID_STATE && !nested);
    *bus=&controller;
    return ++opens==1 ? 73 : ESP_OK;
}
static int i2c_master_bus_add_device(void *bus,const i2c_device_config_t *cfg,void **out)
{
    assert(bus==&controller && cfg->device_address==0x19 && cfg->scl_speed_hz==100000);
    *out=&peripheral;
    return ++adds==1 ? 74 : ESP_OK;
}
struct device {int role;};
static struct device i2c_device;
static void *codec;
typedef struct {
    esp_err_t (*control_bus)(void **);
    uint8_t codec_address;
    uint32_t codec_hz;
} aster_es8311_i2s_wiring_t;
static aster_es8311_i2s_wiring_t aster_es8311_wiring={osptek_control_bus,0x19,100000};
''' + src[src.index('esp_err_t osptek_control_bus('):] + probe + r'''
int main(void) {
    assert(osptek_control_bus(NULL)==ESP_ERR_INVALID_ARG);
    assert(!aster_idf_audio_i2c() && opens==1 && adds==0);
    assert(!aster_idf_audio_i2c() && opens==2 && adds==1 && !codec);
    assert(aster_idf_audio_i2c()==&i2c_device && codec==&peripheral);
    void *touch=NULL;
    assert(!osptek_control_bus(&touch) && touch==&controller);
    assert(aster_idf_audio_i2c()==&i2c_device && opens==2 && adds==2);
    return 0;
}
''')
