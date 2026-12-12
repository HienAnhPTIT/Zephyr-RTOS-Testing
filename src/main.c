#include "bcm_core.h"
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/can.h>

static const struct gpio_dt_spec btns[10] = {
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_ign), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_brake), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_left), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_right), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_hazard), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_fault), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_headlight), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_lock), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_wiper), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(btn_gear), gpios),
};

static const struct gpio_dt_spec leds[10] = {
    GPIO_DT_SPEC_GET(DT_ALIAS(led_ign), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_brake), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_left), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_right), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_hazard), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_err), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_headlight), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_lock), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_wiper), gpios),
    GPIO_DT_SPEC_GET(DT_ALIAS(led_gear), gpios),
};

static const struct device *const can_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_canbus));
CAN_MSGQ_DEFINE(rx_q, 16);

int main(void)
{
    struct bcm_ctx ctx;
    bcm_core_reset(&ctx);

    for (size_t i = 0; i < 10; i++) {
        gpio_pin_configure_dt(&btns[i], GPIO_INPUT);
        gpio_pin_configure_dt(&leds[i], GPIO_OUTPUT_INACTIVE);
    }

    can_set_mode(can_dev, CAN_MODE_LOOPBACK);
    can_start(can_dev);
    const struct can_filter flt = { .id = 0x120U, .mask = 0x7FEU }; /* 0x120 & 0x121 */
    can_add_rx_filter_msgq(can_dev, &rx_q, &flt);

    while (1) {
        uint16_t raw = 0;
        for (size_t i = 0; i < 10; i++) {
            if (gpio_pin_get_dt(&btns[i]) > 0) {
                raw |= BIT(i);
            }
        }
        bcm_core_step(&ctx, raw, k_uptime_get_32());

        struct can_frame tx, rx;
        bcm_pack_frame(&ctx, &tx);
        if (can_send(can_dev, &tx, K_MSEC(50), NULL, NULL) == 0 &&
            k_msgq_get(&rx_q, &rx, K_MSEC(50)) == 0 &&
            bcm_apply_rx_frame(&ctx, &rx) == 0) {
            ctx.stats.tx_ok++;
            for (size_t i = 0; i < 10; i++) {
                gpio_pin_set_dt(&leds[i], (ctx.led_mask & BIT(i)) ? 1 : 0);
            }
        } else {
            ctx.stats.tx_fail++;
            gpio_pin_set_dt(&leds[5], 1); /* led-err GPIO 15 */
        }
        k_msleep(10);
    }
}
