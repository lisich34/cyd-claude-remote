// Minimal XPT2046 driver (the CYD wires it to its own SPI pins, so it gets SPI3 to itself).
#include "touch.h"

#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "driver/spi_master.h"
#include "esp_log.h"

static const char *TAG = "touch";

#define CMD_X   0xD0   // differential, 12-bit, A2..A0=101
#define CMD_Y   0x90   // A2..A0=001
#define CMD_Z1  0xB0
#define CMD_Z2  0xC0
#define Z_THRESHOLD 300
#define SAMPLES 5

static spi_device_handle_t s_dev;
static touch_cal_t s_cal;

void touch_init(void)
{
    spi_bus_config_t bus = {
        .sclk_io_num = TOUCH_PIN_SCLK, .mosi_io_num = TOUCH_PIN_MOSI, .miso_io_num = TOUCH_PIN_MISO,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 32,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(TOUCH_SPI_HOST, &bus, SPI_DMA_DISABLED));
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 2 * 1000 * 1000, .mode = 0, .spics_io_num = TOUCH_PIN_CS, .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(TOUCH_SPI_HOST, &dev, &s_dev));
    gpio_config_t irq = {.pin_bit_mask = 1ULL << TOUCH_PIN_IRQ, .mode = GPIO_MODE_INPUT};
    gpio_config(&irq);

    // Defaults for an uncalibrated CYD; the first boot runs calibration anyway.
    s_cal = (touch_cal_t){.valid = false, .swap = false, .x_min = 200, .x_max = 3700, .y_min = 240, .y_max = 3800};
    ESP_LOGI(TAG, "XPT2046 ready");
}

static uint16_t xfer(uint8_t cmd)
{
    uint8_t tx[3] = {cmd, 0, 0}, rx[3] = {0};
    spi_transaction_t t = {.length = 24, .tx_buffer = tx, .rx_buffer = rx};
    spi_device_polling_transmit(s_dev, &t);
    return ((rx[1] << 8) | rx[2]) >> 3;
}

static int cmp16(const void *a, const void *b)
{
    return *(const int16_t *)a - *(const int16_t *)b;
}

bool touch_read_raw(int16_t *x, int16_t *y)
{
    // Pressure check instead of PENIRQ: works the same on every CYD revision.
    int z = xfer(CMD_Z1) + 4095 - xfer(CMD_Z2);
    if (z < Z_THRESHOLD) {
        return false;
    }
    int16_t xs[SAMPLES], ys[SAMPLES];
    xfer(CMD_X);  // first conversion after switching channels is noisy
    for (int i = 0; i < SAMPLES; i++) {
        xs[i] = xfer(CMD_X);
        ys[i] = xfer(CMD_Y);
    }
    xfer(0x80);  // power down, keep PENIRQ enabled
    qsort(xs, SAMPLES, sizeof(int16_t), cmp16);
    qsort(ys, SAMPLES, sizeof(int16_t), cmp16);
    if (xs[SAMPLES - 1] - xs[0] > 250 || ys[SAMPLES - 1] - ys[0] > 250) {
        return false;  // finger moving / bouncing
    }
    *x = xs[SAMPLES / 2];
    *y = ys[SAMPLES / 2];
    return true;
}

void touch_set_cal(const touch_cal_t *cal)
{
    s_cal = *cal;
}

static int map(int v, int in_min, int in_max, int out_max)
{
    if (in_max == in_min) {
        return 0;
    }
    int o = (v - in_min) * out_max / (in_max - in_min);
    return o < 0 ? 0 : (o >= out_max ? out_max - 1 : o);
}

static lv_point_t s_last;

static void lvgl_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    int16_t rx, ry;
    if (touch_read_raw(&rx, &ry)) {
        int16_t a = s_cal.swap ? ry : rx;
        int16_t b = s_cal.swap ? rx : ry;
        s_last.x = map(a, s_cal.x_min, s_cal.x_max, LCD_H_RES);
        s_last.y = map(b, s_cal.y_min, s_cal.y_max, LCD_V_RES);
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    data->point = s_last;
}

lv_indev_t *touch_register_lvgl(void)
{
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, lvgl_read);
    return indev;
}

touch_cal_t touch_compute_cal(const int16_t raw[3][2], const int16_t scr[3][2])
{
    touch_cal_t c = {.valid = true};
    // P0 -> P1 moves along screen X only. Whichever raw axis changed more is the X axis.
    int dx_raw_x = abs(raw[1][0] - raw[0][0]);
    int dx_raw_y = abs(raw[1][1] - raw[0][1]);
    c.swap = dx_raw_y > dx_raw_x;
    int ax = c.swap ? 1 : 0, ay = c.swap ? 0 : 1;

    float sx = (float)(raw[1][ax] - raw[0][ax]) / (scr[1][0] - scr[0][0]);  // raw units per pixel
    float sy = (float)(raw[2][ay] - raw[0][ay]) / (scr[2][1] - scr[0][1]);
    c.x_min = (int16_t)(raw[0][ax] - sx * scr[0][0]);
    c.x_max = (int16_t)(c.x_min + sx * LCD_H_RES);
    c.y_min = (int16_t)(raw[0][ay] - sy * scr[0][1]);
    c.y_max = (int16_t)(c.y_min + sy * LCD_V_RES);
    ESP_LOGI(TAG, "cal: swap=%d x %d..%d y %d..%d", c.swap, c.x_min, c.x_max, c.y_min, c.y_max);
    return c;
}
