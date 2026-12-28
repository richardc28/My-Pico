#ifndef GROVE_RGB_LCD_H
#define GROVE_RGB_LCD_H

#include <stdbool.h>
#include <stdint.h>
#include "hardware/i2c.h"

#define GROVE_LCD_COLS 16
#define GROVE_LCD_ROWS 2

/* Default Grove Shield for Pi Pico I2C1 mapping */
#define GROVE_LCD_DEFAULT_I2C     i2c1
#define GROVE_LCD_DEFAULT_SDA_PIN 6
#define GROVE_LCD_DEFAULT_SCL_PIN 7

/* Initialize I2C peripheral, 16x2 LCD controller (0x3E), and RGB backlight (0x62 for v3.0) */
bool grove_lcd_init(i2c_inst_t *i2c, uint sda_pin, uint scl_pin);

/* Clear display and reset cursor to (0, 0) */
void grove_lcd_clear(void);

/* Position cursor (col: 0..15, row: 0..1) */
void grove_lcd_set_cursor(uint8_t col, uint8_t row);

/* Print raw string at current cursor position */
void grove_lcd_print(const char *str);

/* Print string to a specific row (0 or 1), padded with spaces to 16 chars */
void grove_lcd_print_line(uint8_t row, const char *str);

/* Set RGB backlight color (0..255 per channel) */
void grove_lcd_set_rgb(uint8_t r, uint8_t g, uint8_t b);

/* Turn display panel and RGB backlight completely off (sleep mode) */
void grove_lcd_sleep(void);

/* Turn display panel back on and clear stale text */
void grove_lcd_wake(void);

#endif /* GROVE_RGB_LCD_H */
