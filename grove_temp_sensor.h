#ifndef GROVE_TEMP_SENSOR_H
#define GROVE_TEMP_SENSOR_H

#include <stdbool.h>
#include "pico/stdlib.h"

/*
 * Grove - Temperature Sensor v1.2 (Passive 100k NTC Thermistor + 100k R1, B=4275)
 *
 * Plug directly into Grove Shield A0 (GP26 / ADC0) with standard 4-pin Grove cable.
 * When Grove Shield switch is at 5V (required for Grove-LCD RGB Backlight v3.0):
 *   - Indoor room temperatures (~10C ~ 38C) produce V_sig = 1.65V ~ 3.17V (< 3.3V).
 *   - Avoid touching heat sources > 40C (ADC saturates at 3.3V).
 *   - If reading is slightly off compared to a reference thermometer, tune
 *     GROVE_TEMP_SUPPLY_V (e.g. 4.85f ~ 5.05f) to match your USB 5V rail.
 */
#define GROVE_TEMP_DEFAULT_GPIO   26
#define GROVE_TEMP_DEFAULT_ADC_CH 0

#define GROVE_TEMP_SUPPLY_V       5.0f
#define GROVE_TEMP_ADC_VREF_V     3.3f

void grove_temp_init(uint gpio_pin);

/*
 * Read averaged indoor temperature in Celsius.
 * Returns false if the sensor appears disconnected or saturated.
 */
bool grove_temp_read_c(uint adc_channel, float *out_temp_c);

#endif /* GROVE_TEMP_SENSOR_H */
