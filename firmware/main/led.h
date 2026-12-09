#pragma once
#include <stdbool.h>

typedef enum { LED_OFF, LED_RED, LED_GREEN, LED_BLUE, LED_YELLOW, LED_CYAN, LED_MAGENTA, LED_WHITE } led_color_t;

void led_init(void);
void led_set(led_color_t c);               // steady
void led_blink(led_color_t c, int period_ms);
void beep(int freq_hz, int ms);            // non-blocking
void beep_attention(void);                 // two short beeps: "Claude needs you"
void beep_done(void);                      // rising chirp: "turn finished"
