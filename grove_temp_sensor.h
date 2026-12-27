#ifndef GROVE_TEMP_SENSOR_H
#define GROVE_TEMP_SENSOR_H

#include <stdbool.h>
#include "pico/stdlib.h"

/*
 * Grove - Temperature Sensor v1.2 (Analog NTC Thermistor, B=4275, R0=100k)
 *
 * IMPORTANT HARDWARE WIRING (when Grove Shield switch is at 5V for LCD v3.0):
 *   Do NOT plug this sensor directly into the 5V Grove Shield A0 socket!
 *   Wire its 3 pins to the Pico header pins at 3.3V instead:
 *     VCC -> 3V3 (Pin 36)
 *     GND -> GND (Pin 38)
 *     SIG -> GP26 / ADC0 (Pin 31)
 */
#define GROVE_TEMP_DEFAULT_GPIO   26
#define GROVE_TEMP_DEFAULT_ADC_CH 0

void grove_temp_init(uint gpio_pin);

/*
 * Read averaged indoor temperature in Celsius.
 * Returns false if the sensor appears disconnected or out of range.
 */
bool grove_temp_read_c(uint adc_channel, float *out_temp_c);

#endif /* GROVE_TEMP_SENSOR_H */
