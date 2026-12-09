#include "led.h"

#include "board.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static led_color_t s_color = LED_OFF;
static bool s_on;
static esp_timer_handle_t s_blink;

typedef struct { int freq, ms; } tone_t;
static QueueHandle_t s_tones;

static void write_rgb(led_color_t c)
{
    // active low
    bool r = c == LED_RED || c == LED_YELLOW || c == LED_MAGENTA || c == LED_WHITE;
    bool g = c == LED_GREEN || c == LED_YELLOW || c == LED_CYAN || c == LED_WHITE;
    bool b = c == LED_BLUE || c == LED_CYAN || c == LED_MAGENTA || c == LED_WHITE;
    gpio_set_level(LED_PIN_R, !r);
    gpio_set_level(LED_PIN_G, !g);
    gpio_set_level(LED_PIN_B, !b);
}

static void blink_cb(void *arg)
{
    s_on = !s_on;
    write_rgb(s_on ? s_color : LED_OFF);
}

static void tone_task(void *arg)
{
    tone_t t;
    for (;;) {
        xQueueReceive(s_tones, &t, portMAX_DELAY);
        if (t.freq > 0) {
            ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_2, t.freq);
            ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, 128);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2);
        }
        vTaskDelay(pdMS_TO_TICKS(t.ms));
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, 0);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2);
    }
}

void led_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << LED_PIN_R) | (1ULL << LED_PIN_G) | (1ULL << LED_PIN_B),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    write_rgb(LED_OFF);
    esp_timer_create_args_t ta = {.callback = blink_cb, .name = "led"};
    esp_timer_create(&ta, &s_blink);

#if CONFIG_VIBE_SPEAKER
    ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_2, .freq_hz = 2000, .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&t);
    ledc_channel_config_t c = {
        .gpio_num = SPEAKER_PIN, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_2,
        .timer_sel = LEDC_TIMER_2, .duty = 0,
    };
    ledc_channel_config(&c);
    s_tones = xQueueCreate(8, sizeof(tone_t));
    xTaskCreate(tone_task, "tone", 2048, NULL, 3, NULL);
#endif
}

void led_set(led_color_t c)
{
    esp_timer_stop(s_blink);
    s_color = c;
    write_rgb(c);
}

void led_blink(led_color_t c, int period_ms)
{
    esp_timer_stop(s_blink);
    s_color = c;
    s_on = true;
    write_rgb(c);
    esp_timer_start_periodic(s_blink, (uint64_t)period_ms * 500);  // toggle every half period
}

void beep(int freq_hz, int ms)
{
    if (!s_tones) {
        return;
    }
    tone_t t = {freq_hz, ms};
    xQueueSend(s_tones, &t, 0);
}

void beep_attention(void)
{
    beep(2400, 70);
    beep(0, 60);
    beep(2400, 70);
}

void beep_done(void)
{
    beep(1500, 60);
    beep(2200, 90);
}
