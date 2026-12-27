#include "grove_temp_sensor.h"

#include <math.h>
#include "hardware/adc.h"

/* Grove - Temperature Sensor v1.2 thermistor constants (NCP18WF104F03RC) */
#define GROVE_TEMP_B_VALUE    4275.0f
#define GROVE_TEMP_R0_OHMS    100000.0f
#define GROVE_TEMP_T0_KELVIN  298.15f   /* 25.0 C */
#define GROVE_TEMP_ADC_MAX    4095.0f   /* RP2350 12-bit ADC */
#define GROVE_TEMP_SAMPLES    16

void grove_temp_init(uint gpio_pin) {
    adc_init();
    adc_gpio_init(gpio_pin);
}

bool grove_temp_read_c(uint adc_channel, float *out_temp_c) {
    if (!out_temp_c || adc_channel > 3) {
        return false;
    }

    adc_select_input(adc_channel);
    /* Discard first sample after channel select for settling */
    (void)adc_read();

    uint32_t sum = 0;
    for (int i = 0; i < GROVE_TEMP_SAMPLES; i++) {
        sum += adc_read();
        sleep_us(200);
    }

    float avg_adc = (float)sum / (float)GROVE_TEMP_SAMPLES;

    /* Guard against open/shorted pin or disconnected sensor */
    if (avg_adc < 50.0f || avg_adc > (GROVE_TEMP_ADC_MAX - 50.0f)) {
        return false;
    }

    /* Ratiometric divider (sensor powered by 3.3V matching ADC_VREF) */
    float resistance = GROVE_TEMP_R0_OHMS * (GROVE_TEMP_ADC_MAX / avg_adc - 1.0f);
    if (resistance <= 0.0f) {
        return false;
    }

    float inv_t = (logf(resistance / GROVE_TEMP_R0_OHMS) / GROVE_TEMP_B_VALUE) +
                  (1.0f / GROVE_TEMP_T0_KELVIN);
    float temp_c = (1.0f / inv_t) - 273.15f;

    if (temp_c < -30.0f || temp_c > 90.0f) {
        return false;
    }

    *out_temp_c = temp_c;
    return true;
}
