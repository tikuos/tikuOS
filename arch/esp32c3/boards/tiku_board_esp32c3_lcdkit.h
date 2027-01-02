/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_board_esp32c3_lcdkit.h - Espressif ESP32-C3-LCDkit.
 *
 * What the two boards add to the part: an addressable RGB LED, a knob with a
 * push button, a round 240x240 display, a speaker amplifier and an infrared
 * port.  The USB-C connector is the chip's own USB Serial/JTAG port.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_BOARD_ESP32C3_LCDKIT_H_
#define TIKU_BOARD_ESP32C3_LCDKIT_H_

#include <arch/esp32c3/tiku_gpio_arch.h>

#define TIKU_BOARD_NAME             "ESP32-C3-LCDkit"

/* One addressable RGB LED (WS2812-class, GRB order) on GPIO8. */
#define TIKU_BOARD_RGB_LED_GPIO     8U

/* The kernel's three LEDs are that LED's red, green and blue channels
 * (tiku_esp32c3_led_set() channels 0, 1 and 2), each switched alone. */
#define TIKU_BOARD_LED_COUNT        3
#define TIKU_BOARD_LED_PIN          TIKU_BOARD_RGB_LED_GPIO
#define TIKU_BOARD_LED1_INIT()      tiku_esp32c3_gpio_init_output(TIKU_BOARD_LED_PIN)
#define TIKU_BOARD_LED1_ON()        tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 0U, 1)
#define TIKU_BOARD_LED1_OFF()       tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 0U, 0)
#define TIKU_BOARD_LED1_TOGGLE()    tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 0U, -1)
#define TIKU_BOARD_LED2_INIT()      tiku_esp32c3_gpio_init_output(TIKU_BOARD_LED_PIN)
#define TIKU_BOARD_LED2_ON()        tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 1U, 1)
#define TIKU_BOARD_LED2_OFF()       tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 1U, 0)
#define TIKU_BOARD_LED2_TOGGLE()    tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 1U, -1)
#define TIKU_BOARD_LED3_INIT()      tiku_esp32c3_gpio_init_output(TIKU_BOARD_LED_PIN)
#define TIKU_BOARD_LED3_ON()        tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 2U, 1)
#define TIKU_BOARD_LED3_OFF()       tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 2U, 0)
#define TIKU_BOARD_LED3_TOGGLE()    tiku_esp32c3_led_set(TIKU_BOARD_LED_PIN, 2U, -1)

/* The knob's push button: GPIO9 (port 2 pin 1), low when pressed; held at
 * reset it enters the ROM's download mode.  Its two turn contacts are GPIO10
 * and GPIO6; interfaces/knob counts their clicks.  The knob rests with both
 * contacts open at one click and both closed at the next: 2 edges a click. */
#define TIKU_BOARD_KNOB             1
#define TIKU_BOARD_KNOB_CLICK_EDGES 2
#define TIKU_BOARD_BOOT_BUTTON_GPIO 9U
#define TIKU_BOARD_KNOB_A_GPIO      10U
#define TIKU_BOARD_KNOB_B_GPIO      6U
#define TIKU_BOARD_BTN1_PORT        2U
#define TIKU_BOARD_BTN1_PIN         1U
#define TIKU_BOARD_BTN1_INIT()      (void)tiku_gpio_arch_set_input(TIKU_BOARD_BTN1_PORT, TIKU_BOARD_BTN1_PIN)
#define TIKU_BOARD_BTN1_PRESSED()   (tiku_gpio_arch_read(TIKU_BOARD_BTN1_PORT, TIKU_BOARD_BTN1_PIN) == 0)
#define TIKU_BOARD_BTN2_INIT()      do { } while (0)
#define TIKU_BOARD_BTN2_PRESSED()   (0)

/* The display, a GC9A01 controller on SPI2 that only listens: no MISO is
 * wired, and its reset follows the 3.3 V supply. */
#define TIKU_BOARD_SPI0_SCK_PIN     1U
#define TIKU_BOARD_SPI0_MOSI_PIN    0U
#define TIKU_BOARD_SPI0_MISO_PIN    0xFFU
#define TIKU_BOARD_LCD_DC_GPIO      2U
#define TIKU_BOARD_LCD_CS_GPIO      7U
#define TIKU_BOARD_LCD_LIGHT_GPIO   5U      /* high lights it */
#define TIKU_BOARD_LCD_WIDTH        240U
#define TIKU_BOARD_LCD_HEIGHT       240U

/* ADC, I2C and 1-Wire have no driver on this port, so their pins are
 * placeholders. */
#define TIKU_BOARD_ADC_AVAILABLE    0
#define TIKU_BOARD_I2C_BRW_100K     1   /* symbolic */
#define TIKU_BOARD_OW_AVAILABLE     0
#define TIKU_BOARD_OW_PIN           0U
#define TIKU_BOARD_I2C0_SDA_PIN     0U
#define TIKU_BOARD_I2C0_SCL_PIN     0U

#endif /* TIKU_BOARD_ESP32C3_LCDKIT_H_ */
