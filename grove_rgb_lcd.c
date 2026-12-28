#include "grove_rgb_lcd.h"

#include <stdio.h>
#include <string.h>
#include "hardware/gpio.h"
#include "pico/stdlib.h"

/* I2C addresses */
#define LCD_I2C_ADDR          0x3E
#define RGB_V3_I2C_ADDR       0x62 /* PCA9633 (Grove-LCD RGB Backlight v2.0 / v3.0 / v4.0) */
#define RGB_V5_I2C_ADDR       0x30 /* SGM31323 (Grove-LCD RGB Backlight v5.0 fallback) */

/* LCD command bytes */
#define LCD_CTRL_CMD          0x80
#define LCD_CTRL_DATA         0x40
#define LCD_CLEARDISPLAY      0x01
#define LCD_ENTRYMODESET      0x04
#define LCD_DISPLAYCONTROL    0x08
#define LCD_FUNCTIONSET       0x20

#define LCD_ENTRYLEFT         0x02
#define LCD_DISPLAYON         0x04
#define LCD_2LINE             0x08

/* PCA9633 registers (v3.0) */
#define REG_MODE1             0x00
#define REG_MODE2             0x01
#define REG_BLUE              0x02
#define REG_GREEN             0x03
#define REG_RED               0x04
#define REG_OUTPUT            0x08

#define I2C_TIMEOUT_US        20000

static i2c_inst_t *s_i2c = NULL;
static uint8_t s_rgb_addr = RGB_V3_I2C_ADDR;
static bool s_rgb_is_v5 = false;

static bool i2c_write_bytes(uint8_t addr, const uint8_t *buf, size_t len) {
    if (!s_i2c) {
        return false;
    }
    int ret = i2c_write_timeout_us(s_i2c, addr, buf, len, false, I2C_TIMEOUT_US);
    return ret == (int)len;
}

static bool lcd_send_cmd(uint8_t cmd) {
    uint8_t data[2] = { LCD_CTRL_CMD, cmd };
    return i2c_write_bytes(LCD_I2C_ADDR, data, sizeof(data));
}

static bool lcd_send_data(uint8_t value) {
    uint8_t data[2] = { LCD_CTRL_DATA, value };
    return i2c_write_bytes(LCD_I2C_ADDR, data, sizeof(data));
}

static bool rgb_set_reg(uint8_t reg, uint8_t val) {
    uint8_t data[2] = { reg, val };
    return i2c_write_bytes(s_rgb_addr, data, sizeof(data));
}

static bool rgb_probe_and_init(void) {
    uint8_t dummy = 0;

    /* Probe v3.0 PCA9633 (0x62) first */
    if (i2c_read_timeout_us(s_i2c, RGB_V3_I2C_ADDR, &dummy, 1, false, I2C_TIMEOUT_US) >= 0) {
        s_rgb_addr = RGB_V3_I2C_ADDR;
        s_rgb_is_v5 = false;
        rgb_set_reg(REG_MODE1, 0x00);
        rgb_set_reg(REG_OUTPUT, 0xFF);
        rgb_set_reg(REG_MODE2, 0x20);
        return true;
    }

    /* Fallback probe v5.0 SGM31323 (0x30) */
    if (i2c_read_timeout_us(s_i2c, RGB_V5_I2C_ADDR, &dummy, 1, false, I2C_TIMEOUT_US) >= 0) {
        s_rgb_addr = RGB_V5_I2C_ADDR;
        s_rgb_is_v5 = true;
        rgb_set_reg(0x00, 0x07); /* Reset */
        sleep_us(200);
        rgb_set_reg(0x04, 0x15); /* All LEDs always on via PWM registers */
        return true;
    }

    return false;
}

bool grove_lcd_init(i2c_inst_t *i2c, uint sda_pin, uint scl_pin) {
    s_i2c = i2c;

    /* 100 kHz is safe and reliable for Grove-LCD RGB Backlight v3.0 */
    i2c_init(s_i2c, 100 * 1000);
    gpio_set_function(sda_pin, GPIO_FUNC_I2C);
    gpio_set_function(scl_pin, GPIO_FUNC_I2C);
    gpio_pull_up(sda_pin);
    gpio_pull_up(scl_pin);

    /* Wait for LCD power stabilization */
    sleep_ms(50);

    /* Standard HD44780 / AIP31068L 2-line initialization sequence */
    bool ok = lcd_send_cmd(LCD_FUNCTIONSET | LCD_2LINE);
    sleep_us(4500);
    lcd_send_cmd(LCD_FUNCTIONSET | LCD_2LINE);
    sleep_us(150);
    lcd_send_cmd(LCD_FUNCTIONSET | LCD_2LINE);
    sleep_us(150);

    /* Display ON, cursor OFF, blink OFF */
    lcd_send_cmd(LCD_DISPLAYCONTROL | LCD_DISPLAYON);
    grove_lcd_clear();

    /* Left-to-right text entry */
    lcd_send_cmd(LCD_ENTRYMODESET | LCD_ENTRYLEFT);

    bool rgb_ok = rgb_probe_and_init();
    if (rgb_ok) {
        grove_lcd_set_rgb(180, 180, 255);
    }

    return ok && rgb_ok;
}

void grove_lcd_clear(void) {
    lcd_send_cmd(LCD_CLEARDISPLAY);
    sleep_us(2000);
}

void grove_lcd_set_cursor(uint8_t col, uint8_t row) {
    if (col >= GROVE_LCD_COLS) {
        col = GROVE_LCD_COLS - 1;
    }
    uint8_t cmd = (row == 0) ? (uint8_t)(col | 0x80) : (uint8_t)(col | 0xC0);
    lcd_send_cmd(cmd);
}

void grove_lcd_print(const char *str) {
    if (!str) {
        return;
    }
    while (*str) {
        lcd_send_data((uint8_t)(*str++));
    }
}

void grove_lcd_print_line(uint8_t row, const char *str) {
    char line[GROVE_LCD_COLS + 1];
    size_t len = str ? strlen(str) : 0;
    if (len > GROVE_LCD_COLS) {
        len = GROVE_LCD_COLS;
    }
    if (len > 0) {
        memcpy(line, str, len);
    }
    if (len < GROVE_LCD_COLS) {
        memset(line + len, ' ', GROVE_LCD_COLS - len);
    }
    line[GROVE_LCD_COLS] = '\0';

    grove_lcd_set_cursor(0, row);
    grove_lcd_print(line);
}

void grove_lcd_set_rgb(uint8_t r, uint8_t g, uint8_t b) {
    if (s_rgb_is_v5) {
        rgb_set_reg(0x06, r);
        rgb_set_reg(0x07, g);
        rgb_set_reg(0x08, b);
    } else {
        rgb_set_reg(REG_RED, r);
        rgb_set_reg(REG_GREEN, g);
        rgb_set_reg(REG_BLUE, b);
    }
}

void grove_lcd_sleep(void) {
    grove_lcd_set_rgb(0, 0, 0);
    if (!s_rgb_is_v5) {
        /* Force all PCA9633 LED driver outputs hardware OFF */
        rgb_set_reg(REG_OUTPUT, 0x00);
    }
    grove_lcd_clear();
    /* Display OFF (bit 2 cleared), cursor OFF, blink OFF */
    lcd_send_cmd(LCD_DISPLAYCONTROL);
}

void grove_lcd_wake(void) {
    lcd_send_cmd(LCD_DISPLAYCONTROL | LCD_DISPLAYON);
    grove_lcd_clear();
    if (!s_rgb_is_v5) {
        rgb_set_reg(REG_MODE1, 0x00);
        rgb_set_reg(REG_OUTPUT, 0xFF);
        rgb_set_reg(REG_MODE2, 0x20);
    }
}
