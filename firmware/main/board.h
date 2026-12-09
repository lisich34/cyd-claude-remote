// ESP32-2432S028R "Cheap Yellow Display" pinout
#pragma once
#include "driver/gpio.h"

#define LCD_H_RES        320
#define LCD_V_RES        240

// ILI9341 on HSPI (SPI2)
#define LCD_SPI_HOST     SPI2_HOST
#define LCD_PIN_SCLK     GPIO_NUM_14
#define LCD_PIN_MOSI     GPIO_NUM_13
#define LCD_PIN_MISO     GPIO_NUM_12
#define LCD_PIN_CS       GPIO_NUM_15
#define LCD_PIN_DC       GPIO_NUM_2
#define LCD_PIN_RST      GPIO_NUM_NC     // tied to EN
#define LCD_PIN_BL       GPIO_NUM_21

// XPT2046 resistive touch on its own pins (VSPI / SPI3)
#define TOUCH_SPI_HOST   SPI3_HOST
#define TOUCH_PIN_SCLK   GPIO_NUM_25
#define TOUCH_PIN_MOSI   GPIO_NUM_32
#define TOUCH_PIN_MISO   GPIO_NUM_39
#define TOUCH_PIN_CS     GPIO_NUM_33
#define TOUCH_PIN_IRQ    GPIO_NUM_36

// RGB LED, active low
#define LED_PIN_R        GPIO_NUM_4
#define LED_PIN_G        GPIO_NUM_16
#define LED_PIN_B        GPIO_NUM_17

#define SPEAKER_PIN      GPIO_NUM_26
#define BOOT_BTN_PIN     GPIO_NUM_0
