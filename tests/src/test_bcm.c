#include "bcm_core.h"
#include <errno.h>
#include <zephyr/ztest.h>
#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/time_units.h>
#include <zephyr/sys/util_macro.h>
#include <string.h>

#ifndef BCM_TEST_GROUP
#define BCM_TEST_GROUP 0
#endif

#ifndef BCM_RETRY_CASES
#define BCM_RETRY_CASES ""
#endif

#ifndef BCM_RETRY_CASE_ID
#define BCM_RETRY_CASE_ID 0
#endif

static bool testcase_selected_for_retry(unsigned int tc)
{
    const char *cases = BCM_RETRY_CASES;
    char wanted[8];
    const char *cursor;

    if (cases[0] == '\0') {
        return true;
    }

    snprintk(wanted, sizeof(wanted), "TC_%03u", tc);
    cursor = cases;
    while (*cursor != '\0') {
        const char *end = strchr(cursor, ',');
        size_t length = end ? (size_t)(end - cursor) : strlen(cursor);

        if (length == strlen(wanted) && strncmp(cursor, wanted, length) == 0) {
            return true;
        }
        if (!end) {
            break;
        }
        cursor = end + 1;
    }
    return false;
}

static struct bcm_ctx g_ctx;
static uint32_t g_now;
static const struct device *const can_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_canbus));
static int test_can_filter_id = -1;
#if defined(CONFIG_SOC_SERIES_ESP32S3)
static bool serial_capture_delay_done;
#endif
CAN_MSGQ_DEFINE(test_rx_q, 24);

static void cleanup_test_can(void)
{
    enum can_state state;

    if (!device_is_ready(can_dev)) {
        return;
    }

    if (test_can_filter_id >= 0) {
        can_remove_rx_filter(can_dev, test_can_filter_id);
        test_can_filter_id = -1;
    }

    if (can_get_state(can_dev, &state, NULL) == 0 && state != CAN_STATE_STOPPED) {
        (void)can_stop(can_dev);
    }
}

static void before_each(void *f)
{
    ARG_UNUSED(f);
    cleanup_test_can();
    bcm_core_reset(&g_ctx);
    g_now = 0U;
    k_msgq_purge(&test_rx_q);
#if defined(CONFIG_SOC_SERIES_ESP32S3)
    if (!serial_capture_delay_done) {
        serial_capture_delay_done = true;
        printk("SERIAL_CAPTURE_READY\n");
        k_sleep(K_SECONDS(3));
    }
#endif
}

static void after_each(void *f)
{
    ARG_UNUSED(f);
    cleanup_test_can();
}

ZTEST_SUITE(bcm_suite, NULL, NULL, before_each, after_each, NULL);

static void set_inputs(uint16_t mask)
{
    bcm_core_step(&g_ctx, mask, g_now);
}

static void wait_ms(uint32_t ms)
{
    g_now += ms;
    bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
}

static void press(uint16_t mask, uint32_t hold_ms)
{
    set_inputs(g_ctx.raw_mask | mask);
    wait_ms(hold_ms);
}

static void release(uint16_t mask, uint32_t settle_ms)
{
    set_inputs(g_ctx.raw_mask & ~mask);
    wait_ms(settle_ms);
}

static void tap(uint16_t mask, uint32_t hold_ms)
{
    press(mask, hold_ms);
    set_inputs(g_ctx.raw_mask & ~mask);
}

static void start_ignition_with_brake_held(void)
{
    press(BCM_BTN_BRAKE, 40U);
    press(BCM_BTN_IGN, 40U);
    release(BCM_BTN_IGN, 10U);
}

static void enter_ign_on(void)
{
    start_ignition_with_brake_held();
    release(BCM_BTN_BRAKE, 10U);
    if (g_now < g_ctx.welcome_until_ms) {
        g_now = g_ctx.welcome_until_ms;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
    }
}

static void enter_acc(void)
{
    tap(BCM_BTN_IGN, 40U);
}

static void shift_gear(void)
{
    press(BCM_BTN_BRAKE, 40U);
    tap(BCM_BTN_GEAR, 40U);
}

static void enter_drive(void)
{
    if (g_ctx.pwr != BCM_PWR_IGN_ON) {
        enter_ign_on();
    }
    shift_gear();
    release(BCM_BTN_BRAKE, 10U);
}

static void turn_on(enum bcm_turn turn)
{
    tap(turn == BCM_TURN_LEFT ? BCM_BTN_LEFT : BCM_BTN_RIGHT, 40U);
}

static void set_head(enum bcm_head head)
{
    unsigned int taps = head == BCM_HEAD_COS ? 1U : (head == BCM_HEAD_PHA ? 2U : 0U);
    while (taps-- > 0U) {
        tap(BCM_BTN_HEADLIGHT, 40U);
    }
}

static void set_wiper(enum bcm_wiper wiper)
{
    unsigned int taps = (unsigned int)wiper;
    while (taps-- > 0U) {
        tap(BCM_BTN_WIPER, 40U);
    }
}

static void fault_on(void)
{
    if (!g_ctx.fault_src) {
        tap(BCM_BTN_FAULT, 40U);
    }
}

static void fault_source_off(void)
{
    if (g_ctx.fault_src) {
        tap(BCM_BTN_FAULT, 40U);
    }
}

static void clear_fault(void)
{
    fault_source_off();
    tap(BCM_BTN_HAZARD, BCM_HZD_CLEAR_MS);
}

static void sample_blink(uint16_t bits, uint32_t half_period_ms, bool on)
{
    uint32_t phase = (g_now / half_period_ms) % 2U;
    if ((phase == 0U) != on) {
        uint32_t to_boundary = half_period_ms - (g_now % half_period_ms);
        g_now += to_boundary;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
    }
    zassert_equal(g_ctx.led_mask & bits, on ? bits : 0U,
                  "blink bits 0x%x half-period %u ms", bits, half_period_ms);
}

static void assert_leds_on(uint16_t bits)
{
    zassert_equal(g_ctx.led_mask & bits, bits, "LED bits 0x%x should be on", bits);
}

static void assert_leds_off(uint16_t bits)
{
    zassert_equal(g_ctx.led_mask & bits, 0U, "LED bits 0x%x should be off", bits);
}

static void assert_all_leds_off(void)
{
    zassert_equal(g_ctx.led_mask & 0x03FFU, 0U, "all ten LED outputs should be off");
}

static void assert_can_state(void)
{
    struct can_frame frame;
    bcm_pack_frame(&g_ctx, &frame);
    zassert_equal(frame.id, g_ctx.fault_latched ? BCM_CAN_ID_FAULT : BCM_CAN_ID_NORMAL,
                  "CAN ID follows normal/fault state");
    zassert_equal(frame.dlc, BCM_CAN_DLC, "CAN DLC");
    zassert_equal(frame.data[0], (uint8_t)(g_ctx.stable_mask & 0xFFU), "CAN button low byte");
    zassert_equal(frame.data[1], (uint8_t)((g_ctx.stable_mask >> 8) & 0x03U), "CAN button high byte");
    zassert_equal(frame.data[2], (uint8_t)(g_ctx.led_mask & 0xFFU), "CAN LED low byte");
    zassert_equal(frame.data[3], (uint8_t)((g_ctx.led_mask >> 8) & 0x03U), "CAN LED high byte");
    uint8_t expected_state = (uint8_t)((g_ctx.pwr & 0x03U) |
                                       ((g_ctx.gear & 0x01U) << 2) |
                                       ((g_ctx.head & 0x03U) << 3) |
                                       ((g_ctx.wiper & 0x03U) << 5) |
                                       ((g_ctx.fault_latched ? 1U : 0U) << 7));
    zassert_equal(frame.data[4], expected_state, "CAN packed state byte");
    zassert_equal(frame.data[5], bcm_crc_xor(frame.data), "CAN XOR checksum");
}

static void test_loopback_start(int *filter_id)
{
    const struct can_filter filter = {
        .id = BCM_CAN_ID_NORMAL,
        .mask = 0x7FEU,
    };
    zassert_true(device_is_ready(can_dev), "CAN device ready");
    printk("CAN loopback setup: set mode\n");
    zassert_ok(can_set_mode(can_dev, CAN_MODE_LOOPBACK));
    printk("CAN loopback setup: start controller\n");
    zassert_ok(can_start(can_dev));
    printk("CAN loopback setup: install RX filter\n");
    *filter_id = can_add_rx_filter_msgq(can_dev, &test_rx_q, &filter);
    zassert_true(*filter_id >= 0, "CAN RX filter installed");
    test_can_filter_id = *filter_id;
    printk("CAN loopback setup: ready, filter=%d\n", *filter_id);
}

static void test_loopback_stop(int filter_id)
{
    can_remove_rx_filter(can_dev, filter_id);
    test_can_filter_id = -1;
    zassert_ok(can_stop(can_dev));
}

static void test_tc(unsigned int tc)
{
    switch (tc) {
    case 1:
        assert_all_leds_off();
        break;
    case 2:
        press(BCM_BTN_BRAKE, 40U);
        assert_leds_on(BCM_LED_BRAKE);
        break;
    case 3:
        tap(BCM_BTN_LEFT, 40U);
        assert_all_leds_off();
        break;
    case 4:
        tap(BCM_BTN_RIGHT, 40U);
        assert_all_leds_off();
        break;
    case 5:
        tap(BCM_BTN_HAZARD, 40U);
        zassert_true(g_ctx.hazard, "hazard latched on");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 6:
        tap(BCM_BTN_HEADLIGHT, 100U);
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "short headlight press ignored outside IGN_ON");
        assert_all_leds_off();
        break;
    case 7:
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        zassert_true(g_ctx.passing, "passing mode starts at 400 ms");
        zassert_equal(g_ctx.head_pct, 100U, "passing brightness");
        assert_leds_on(BCM_LED_HEADLIGHT);
        break;
    case 8:
        tap(BCM_BTN_LOCK, 40U);
        zassert_true(g_ctx.locked, "central lock toggles on");
        assert_leds_on(BCM_LED_LOCK);
        break;
    case 9:
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "wiper unavailable in OFF");
        assert_all_leds_off();
        break;
    case 10:
        tap(BCM_BTN_GEAR, 40U);
        zassert_true(g_ctx.interlock_err, "gear change in OFF is rejected");
        assert_leds_on(BCM_LED_ERR);
        break;
    case 11:
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_HAZARD, 40U);
        assert_leds_on(BCM_LED_BRAKE);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 12:
        press(BCM_BTN_BRAKE, 40U);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        assert_leds_on(BCM_LED_BRAKE | BCM_LED_HEADLIGHT);
        zassert_equal(g_ctx.head_pct, 100U, "passing brightness while braking");
        break;
    case 13:
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_LOCK, 40U);
        assert_leds_on(BCM_LED_BRAKE | BCM_LED_LOCK);
        break;
    case 14:
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_LEFT, 40U);
        assert_leds_on(BCM_LED_BRAKE);
        assert_leds_off(BCM_LED_LEFT | BCM_LED_RIGHT);
        break;
    case 15:
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_RIGHT, 40U);
        assert_leds_on(BCM_LED_BRAKE);
        assert_leds_off(BCM_LED_LEFT | BCM_LED_RIGHT);
        break;
    case 16:
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "brake does not enable OFF wiper");
        assert_leds_on(BCM_LED_BRAKE);
        break;
    case 17:
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_GEAR, 40U);
        zassert_true(g_ctx.interlock_err, "gear needs IGN_ON as well as brake");
        assert_leds_on(BCM_LED_BRAKE | BCM_LED_ERR);
        break;
    case 18:
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_LOCK, 40U);
        assert_leds_on(BCM_LED_LOCK);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 19:
        tap(BCM_BTN_HAZARD, 40U);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        zassert_true(g_ctx.passing, "passing remains available with hazard");
        assert_leds_on(BCM_LED_HEADLIGHT);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 20:
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_LEFT, 40U);
        zassert_true(g_ctx.hazard, "OFF turn signal does not cancel hazard");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 21:
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_RIGHT, 40U);
        zassert_true(g_ctx.hazard, "OFF turn signal does not cancel hazard");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 22:
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "hazard does not enable OFF wiper");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 23:
        tap(BCM_BTN_LOCK, 40U);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        assert_leds_on(BCM_LED_LOCK | BCM_LED_HEADLIGHT);
        break;
    case 24:
        tap(BCM_BTN_LOCK, 40U);
        tap(BCM_BTN_LOCK, 40U);
        zassert_false(g_ctx.locked, "lock toggles back open");
        assert_all_leds_off();
        break;
    case 25:
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_false(g_ctx.hazard, "hazard toggles off");
        assert_all_leds_off();
        break;
    case 26:
        enter_acc();
        zassert_equal(g_ctx.pwr, BCM_PWR_ACC, "ignition without brake selects ACC");
        sample_blink(BCM_LED_IGN, 1000U, true);
        break;
    case 27:
        enter_acc();
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_INT, "ACC wiper OFF to INT");
        sample_blink(BCM_LED_IGN, 1000U, true);
        sample_blink(BCM_LED_WIPER, 1500U, true);
        break;
    case 28:
        enter_acc();
        set_wiper(BCM_WIPER_FAST);
        sample_blink(BCM_LED_IGN, 1000U, true);
        sample_blink(BCM_LED_WIPER, 400U, true);
        break;
    case 29:
        enter_acc();
        tap(BCM_BTN_LEFT, 40U);
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "turn signal unavailable in ACC");
        sample_blink(BCM_LED_IGN, 1000U, true);
        break;
    case 30:
        enter_acc();
        tap(BCM_BTN_HEADLIGHT, 40U);
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "headlight fixed modes require IGN_ON");
        sample_blink(BCM_LED_IGN, 1000U, true);
        break;
    case 31:
        enter_acc();
        tap(BCM_BTN_WIPER, 40U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "ACC toggles to OFF");
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "OFF stops wiper");
        assert_all_leds_off();
        break;
    case 32:
        start_ignition_with_brake_held();
        zassert_equal(g_ctx.pwr, BCM_PWR_IGN_ON, "brake plus ignition enters IGN_ON");
        g_now = g_ctx.welcome_until_ms;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        break;
    case 33:
        enter_ign_on();
        assert_leds_on(BCM_LED_IGN);
        break;
    case 34:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        zassert_equal(g_ctx.turn, BCM_TURN_LEFT, "left turn selected");
        sample_blink(BCM_LED_LEFT, 500U, true);
        assert_leds_on(BCM_LED_IGN);
        break;
    case 35:
        enter_ign_on();
        turn_on(BCM_TURN_RIGHT);
        zassert_equal(g_ctx.turn, BCM_TURN_RIGHT, "right turn selected");
        sample_blink(BCM_LED_RIGHT, 500U, true);
        assert_leds_on(BCM_LED_IGN);
        break;
    case 36:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        turn_on(BCM_TURN_LEFT);
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "second same-direction press cancels turn");
        assert_leds_off(BCM_LED_LEFT | BCM_LED_RIGHT);
        break;
    case 37:
        enter_ign_on();
        turn_on(BCM_TURN_RIGHT);
        turn_on(BCM_TURN_RIGHT);
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "second same-direction press cancels turn");
        assert_leds_off(BCM_LED_LEFT | BCM_LED_RIGHT);
        break;
    case 38:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        turn_on(BCM_TURN_RIGHT);
        zassert_equal(g_ctx.turn, BCM_TURN_RIGHT, "right replaces left");
        sample_blink(BCM_LED_RIGHT, 500U, true);
        break;
    case 39:
        enter_ign_on();
        turn_on(BCM_TURN_RIGHT);
        turn_on(BCM_TURN_LEFT);
        zassert_equal(g_ctx.turn, BCM_TURN_LEFT, "left replaces right");
        sample_blink(BCM_LED_LEFT, 500U, true);
        break;
    case 40:
        enter_ign_on();
        tap(BCM_BTN_HEADLIGHT, 40U);
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "OFF to COS");
        zassert_equal(g_ctx.head_pct, 35U, "COS brightness");
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        break;
    case 41:
        enter_ign_on();
        set_head(BCM_HEAD_PHA);
        zassert_equal(g_ctx.head, BCM_HEAD_PHA, "COS to PHA");
        zassert_equal(g_ctx.head_pct, 100U, "PHA brightness");
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        break;
    case 42:
        enter_ign_on();
        set_head(BCM_HEAD_PHA);
        tap(BCM_BTN_HEADLIGHT, 40U);
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "PHA cycles to OFF");
        zassert_equal(g_ctx.head_pct, 0U, "headlight off");
        assert_leds_on(BCM_LED_IGN);
        break;
    case 43:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        assert_leds_on(BCM_LED_HEADLIGHT);
        release(BCM_BTN_HEADLIGHT, 10U);
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "passing does not change stored COS mode");
        zassert_equal(g_ctx.head_pct, 35U, "COS restored after pass");
        break;
    case 44:
        enter_ign_on();
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_INT, "OFF to INT");
        sample_blink(BCM_LED_WIPER, 1500U, true);
        break;
    case 45:
        enter_ign_on();
        set_wiper(BCM_WIPER_FAST);
        zassert_equal(g_ctx.wiper, BCM_WIPER_FAST, "INT to FAST");
        sample_blink(BCM_LED_WIPER, 400U, true);
        break;
    case 46:
        enter_ign_on();
        set_wiper(BCM_WIPER_FAST);
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "FAST cycles to OFF");
        assert_leds_off(BCM_LED_WIPER);
        break;
    case 47:
        enter_ign_on();
        tap(BCM_BTN_LOCK, 40U);
        zassert_true(g_ctx.locked, "manual lock");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK);
        break;
    case 48:
        enter_ign_on();
        tap(BCM_BTN_HAZARD, 40U);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        assert_leds_on(BCM_LED_IGN);
        break;
    case 49:
        enter_ign_on();
        shift_gear();
        zassert_equal(g_ctx.gear, BCM_GEAR_DRIVE, "brake permits PARK to DRIVE");
        zassert_true(g_ctx.locked, "DRIVE locks doors");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_GEAR | BCM_LED_LOCK);
        break;
    case 50:
        enter_ign_on();
        tap(BCM_BTN_GEAR, 40U);
        zassert_true(g_ctx.interlock_err, "gear change without brake is rejected");
        assert_leds_on(BCM_LED_IGN | BCM_LED_ERR);
        break;
    case 51:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        set_head(BCM_HEAD_COS);
        set_wiper(BCM_WIPER_INT);
        sample_blink(BCM_LED_LEFT, 500U, true);
        sample_blink(BCM_LED_WIPER, 1500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        zassert_equal(g_ctx.head_pct, 35U, "COS brightness");
        break;
    case 52:
        enter_ign_on();
        turn_on(BCM_TURN_RIGHT);
        set_head(BCM_HEAD_PHA);
        set_wiper(BCM_WIPER_FAST);
        sample_blink(BCM_LED_RIGHT, 500U, true);
        sample_blink(BCM_LED_WIPER, 400U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        zassert_equal(g_ctx.head_pct, 100U, "PHA brightness");
        break;
    case 53:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        set_head(BCM_HEAD_COS);
        press(BCM_BTN_BRAKE, 40U);
        sample_blink(BCM_LED_LEFT, 500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_HEADLIGHT);
        break;
    case 54:
        enter_ign_on();
        tap(BCM_BTN_HAZARD, 40U);
        set_head(BCM_HEAD_PHA);
        set_wiper(BCM_WIPER_FAST);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        sample_blink(BCM_LED_WIPER, 400U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        break;
    case 55:
        enter_drive();
        turn_on(BCM_TURN_LEFT);
        set_head(BCM_HEAD_COS);
        sample_blink(BCM_LED_LEFT, 500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_HEADLIGHT);
        break;
    case 56:
        enter_drive();
        turn_on(BCM_TURN_RIGHT);
        set_head(BCM_HEAD_PHA);
        set_wiper(BCM_WIPER_INT);
        sample_blink(BCM_LED_RIGHT, 500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_HEADLIGHT);
        sample_blink(BCM_LED_WIPER, 1500U, true);
        break;
    case 57:
        enter_drive();
        tap(BCM_BTN_LOCK, 40U);
        zassert_false(g_ctx.locked, "manual unlock in DRIVE is allowed");
        assert_leds_on(BCM_LED_IGN | BCM_LED_GEAR);
        break;
    case 58:
        enter_drive();
        shift_gear();
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "brake permits DRIVE to PARK");
        zassert_false(g_ctx.locked, "PARK unlocks doors");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        break;
    case 59:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "ignition off in PARK");
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "shutdown cancels turn signal");
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "shutdown stops wiper");
        assert_leds_on(BCM_LED_BRAKE);
        break;
    case 60:
        enter_ign_on();
        set_wiper(BCM_WIPER_INT);
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "ignition off in PARK");
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "shutdown cancels turn signal");
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "shutdown stops wiper");
        assert_leds_on(BCM_LED_BRAKE);
        break;
    case 61:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        zassert_true(g_ctx.fmh_active, "COS shutdown starts Follow-Me-Home");
        zassert_equal(g_ctx.head_pct, 35U, "FMH brightness");
        assert_leds_on(BCM_LED_HEADLIGHT);
        break;
    case 62:
        enter_ign_on();
        set_head(BCM_HEAD_PHA);
        tap(BCM_BTN_IGN, 40U);
        zassert_false(g_ctx.fmh_active, "PHA shutdown does not start FMH");
        assert_all_leds_off();
        break;
    case 63:
        enter_ign_on();
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_IGN, 40U);
        zassert_true(g_ctx.hazard, "hazard remains active after shutdown");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 64:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        turn_on(BCM_TURN_RIGHT);
        set_head(BCM_HEAD_COS);
        set_wiper(BCM_WIPER_INT);
        enter_drive();
        zassert_equal(g_ctx.turn, BCM_TURN_RIGHT, "last direction retained");
        sample_blink(BCM_LED_RIGHT, 500U, true);
        sample_blink(BCM_LED_WIPER, 1500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_HEADLIGHT);
        break;
    case 65:
        tap(BCM_BTN_IGN, 40U);
        start_ignition_with_brake_held();
        zassert_equal(g_ctx.pwr, BCM_PWR_IGN_ON, "OFF to ACC to IGN_ON");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        break;
    case 66:
        enter_ign_on();
        enter_drive();
        zassert_equal(g_ctx.gear, BCM_GEAR_DRIVE, "DRIVE sequence");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR);
        break;
    case 67:
        enter_drive();
        shift_gear();
        release(BCM_BTN_BRAKE, 10U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "park then shutdown");
        assert_all_leds_off();
        break;
    case 68:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_true(g_ctx.hazard, "hazard has priority over turn signal");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 69:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_true(g_ctx.hazard, "hazard has priority over turn signal");
        tap(BCM_BTN_HAZARD, 40U);
        zassert_equal(g_ctx.turn, BCM_TURN_LEFT, "left turn restored");
        sample_blink(BCM_LED_LEFT, 500U, true);
        break;
    case 70:
        enter_ign_on();
        turn_on(BCM_TURN_RIGHT);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_true(g_ctx.hazard, "hazard has priority over turn signal");
        tap(BCM_BTN_HAZARD, 40U);
        zassert_equal(g_ctx.turn, BCM_TURN_RIGHT, "right turn restored");
        sample_blink(BCM_LED_RIGHT, 500U, true);
        break;
    case 71:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        tap(BCM_BTN_HAZARD, 40U);
        turn_on(BCM_TURN_RIGHT);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_equal(g_ctx.turn, BCM_TURN_RIGHT, "turn memory updates under hazard");
        sample_blink(BCM_LED_RIGHT, 500U, true);
        break;
    case 72:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_IGN, 40U);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_equal(g_ctx.turn_mem, BCM_TURN_OFF, "shutdown clears remembered turn");
        assert_all_leds_off();
        break;
    case 73:
        tap(BCM_BTN_HAZARD, 40U);
        enter_ign_on();
        zassert_true(g_ctx.hazard, "hazard survives ignition startup");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 74:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        tap(BCM_BTN_LOCK, 40U);
        zassert_false(g_ctx.fmh_active, "lock button cancels FMH early");
        zassert_true(g_ctx.locked, "lock button locks door");
        assert_leds_on(BCM_LED_LOCK);
        break;
    case 75:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        zassert_true(g_ctx.fmh_active, "FMH starts");
        g_now = g_ctx.fmh_deadline_ms;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        zassert_false(g_ctx.fmh_active, "FMH ends at five seconds");
        assert_all_leds_off();
        break;
    case 76:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        zassert_true(g_ctx.fmh_active, "FMH starts");
        start_ignition_with_brake_held();
        zassert_false(g_ctx.fmh_active, "restarting cancels FMH timer");
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "restart retains COS");
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        break;
    case 77:
        enter_acc();
        set_wiper(BCM_WIPER_INT);
        start_ignition_with_brake_held();
        release(BCM_BTN_BRAKE, 10U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_INT, "ACC to IGN_ON retains INT");
        sample_blink(BCM_LED_WIPER, 1500U, true);
        assert_leds_on(BCM_LED_IGN);
        break;
    case 78:
        enter_ign_on();
        set_wiper(BCM_WIPER_FAST);
        tap(BCM_BTN_IGN, 40U);
        enter_acc();
        zassert_equal(g_ctx.pwr, BCM_PWR_ACC, "re-entry selects ACC");
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "OFF cycle resets wiper");
        sample_blink(BCM_LED_IGN, 1000U, true);
        break;
    case 79:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        g_now = g_ctx.fmh_deadline_ms;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        start_ignition_with_brake_held();
        zassert_equal(g_ctx.pwr, BCM_PWR_IGN_ON, "restart returns to IGN_ON");
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "expired FMH does not restore headlight");
        assert_leds_on(BCM_LED_IGN);
        break;
    case 80:
        enter_ign_on();
        set_head(BCM_HEAD_PHA);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        release(BCM_BTN_HEADLIGHT, 10U);
        zassert_equal(g_ctx.head, BCM_HEAD_PHA, "pass does not change PHA selection");
        zassert_equal(g_ctx.head_pct, 100U, "PHA remains at full brightness");
        break;
    case 81:
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        zassert_true(g_ctx.passing, "passing while OFF");
        release(BCM_BTN_HEADLIGHT, 10U);
        assert_all_leds_off();
        break;
    case 82:
        enter_acc();
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        assert_leds_on(BCM_LED_HEADLIGHT);
        release(BCM_BTN_HEADLIGHT, 10U);
        assert_leds_off(BCM_LED_HEADLIGHT);
        sample_blink(BCM_LED_IGN, 1000U, true);
        break;
    case 83:
        enter_drive();
        tap(BCM_BTN_LOCK, 40U);
        shift_gear();
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "return to PARK");
        zassert_false(g_ctx.locked, "PARK remains unlocked");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        break;
    case 84:
        enter_drive();
        shift_gear();
        zassert_false(g_ctx.locked, "PARK unlocks");
        shift_gear();
        zassert_true(g_ctx.locked, "DRIVE relocks");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_LOCK | BCM_LED_GEAR);
        break;
    case 85:
        enter_ign_on();
        tap(BCM_BTN_LOCK, 40U);
        enter_drive();
        press(BCM_BTN_BRAKE, 40U);
        zassert_true(g_ctx.locked, "already-locked door stays locked in DRIVE");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_LOCK | BCM_LED_GEAR);
        break;
    case 86:
        tap(BCM_BTN_LOCK, 40U);
        enter_ign_on();
        zassert_true(g_ctx.locked, "ignition startup does not unlock doors");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK);
        break;
    case 87:
        enter_drive();
        press(BCM_BTN_BRAKE, 40U);
        zassert_equal(g_ctx.gear, BCM_GEAR_DRIVE, "brake alone does not shift gear");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_LOCK | BCM_LED_GEAR);
        break;
    case 88:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        turn_on(BCM_TURN_RIGHT);
        turn_on(BCM_TURN_LEFT);
        turn_on(BCM_TURN_LEFT);
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "alternating turns can be cancelled");
        assert_leds_off(BCM_LED_LEFT | BCM_LED_RIGHT);
        break;
    case 89:
        enter_ign_on();
        for (int i = 0; i < 4; i++) tap(BCM_BTN_HEADLIGHT, 40U);
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "headlight cycles modulo three");
        assert_leds_on(BCM_LED_HEADLIGHT);
        zassert_equal(g_ctx.head_pct, 35U, "COS after four taps");
        break;
    case 90:
        enter_ign_on();
        for (int i = 0; i < 4; i++) tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_INT, "wiper cycles modulo three");
        sample_blink(BCM_LED_WIPER, 1500U, true);
        break;
    case 91:
        enter_drive();
        tap(BCM_BTN_HAZARD, 40U);
        shift_gear();
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "return to PARK with hazard");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        break;
    case 92:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        enter_drive();
        shift_gear();
        release(BCM_BTN_BRAKE, 10U);
        tap(BCM_BTN_IGN, 40U);
        zassert_true(g_ctx.fmh_active, "PARK then shutdown from COS starts FMH");
        assert_leds_on(BCM_LED_HEADLIGHT);
        break;
    case 93:
        enter_acc();
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "ACC to OFF");
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_ACC, "OFF to ACC");
        sample_blink(BCM_LED_IGN, 1000U, true);
        break;
    case 94:
        enter_ign_on();
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "PARK shutdown needs no brake");
        assert_all_leds_off();
        break;
    case 95:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        enter_drive();
        shift_gear();
        zassert_equal(g_ctx.turn, BCM_TURN_LEFT, "gear changes preserve turn signal");
        sample_blink(BCM_LED_LEFT, 500U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        break;
    case 96:
        enter_ign_on();
        set_wiper(BCM_WIPER_INT);
        enter_drive();
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_FAST, "wiper speed can increase in DRIVE");
        sample_blink(BCM_LED_WIPER, 400U, true);
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR);
        break;
    case 97:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        enter_drive();
        tap(BCM_BTN_HEADLIGHT, 40U);
        zassert_equal(g_ctx.head, BCM_HEAD_PHA, "COS to PHA allowed in DRIVE");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_HEADLIGHT);
        break;
    case 98:
        enter_drive();
        set_head(BCM_HEAD_PHA);
        tap(BCM_BTN_HEADLIGHT, 40U);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "short press selected OFF");
        zassert_true(g_ctx.passing, "long press passes without changing stored mode");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_HEADLIGHT);
        break;
    case 99:
        enter_acc();
        start_ignition_with_brake_held();
        release(BCM_BTN_BRAKE, 10U);
        enter_drive();
        shift_gear();
        release(BCM_BTN_BRAKE, 10U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "trip sequence returns to OFF");
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "trip ends in PARK");
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "trip clears turn state");
        assert_all_leds_off();
        break;
    case 100:
        enter_acc();
        tap(BCM_BTN_HAZARD, 40U);
        start_ignition_with_brake_held();
        release(BCM_BTN_BRAKE, 10U);
        enter_drive();
        shift_gear();
        release(BCM_BTN_BRAKE, 10U);
        tap(BCM_BTN_HAZARD, 40U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "trip sequence returns to OFF");
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "trip ends in PARK");
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "trip clears turn state");
        zassert_false(g_ctx.hazard, "hazard is cleared in trip variant");
        assert_all_leds_off();
        break;
    case 101:
        fault_on();
        zassert_true(g_ctx.fault_latched, "fault latches");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 102:
        tap(BCM_BTN_LOCK, 40U);
        fault_on();
        zassert_true(g_ctx.fault_latched, "fault latches");
        sample_blink(BCM_LED_ERR, 125U, true);
        zassert_false(g_ctx.locked, "fault unlocks doors");
        break;
    case 103:
        enter_drive();
        fault_on();
        zassert_true(g_ctx.fault_latched, "fault latches");
        sample_blink(BCM_LED_ERR, 125U, true);
        zassert_false(g_ctx.locked, "fault unlocks doors");
        assert_leds_on(BCM_LED_IGN | BCM_LED_GEAR);
        break;
    case 104:
        fault_on();
        clear_fault();
        zassert_false(g_ctx.fault_latched, "inactive source can be cleared");
        sample_blink(BCM_LED_ERR, 125U, false);
        break;
    case 105:
        fault_on();
        tap(BCM_BTN_HAZARD, BCM_HZD_CLEAR_MS);
        zassert_true(g_ctx.fault_latched, "active fault source prevents clear");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 106:
        fault_on();
        tap(BCM_BTN_HAZARD, 100U);
        zassert_true(g_ctx.hazard, "short hazard works during FAULT");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 107:
        fault_on();
        press(BCM_BTN_BRAKE, 40U);
        assert_leds_on(BCM_LED_BRAKE);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 108:
        fault_on();
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        zassert_true(g_ctx.passing, "passing remains available in FAULT");
        assert_leds_on(BCM_LED_HEADLIGHT);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 109:
        enter_ign_on();
        fault_on();
        tap(BCM_BTN_LEFT, 40U);
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "turn signal blocked during FAULT");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 110:
        enter_ign_on();
        fault_on();
        tap(BCM_BTN_RIGHT, 40U);
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "turn signal blocked during FAULT");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 111:
        enter_ign_on();
        fault_on();
        tap(BCM_BTN_HEADLIGHT, 40U);
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "fixed headlight mode blocked during FAULT");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 112:
        enter_ign_on();
        fault_on();
        tap(BCM_BTN_WIPER, 40U);
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "wiper blocked during FAULT");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 113:
        enter_ign_on();
        fault_on();
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_GEAR, 40U);
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "gear shift blocked during FAULT");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 114:
        fault_on();
        tap(BCM_BTN_LOCK, 40U);
        zassert_false(g_ctx.locked, "locking blocked during FAULT");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 115:
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        fault_on();
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "FAULT clears turn signal");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 116:
        enter_ign_on();
        set_wiper(BCM_WIPER_INT);
        fault_on();
        zassert_equal(g_ctx.wiper, BCM_WIPER_OFF, "FAULT stops wiper");
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 117:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        fault_on();
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "FAULT retains COS");
        zassert_equal(g_ctx.head_pct, 35U, "COS remains illuminated in FAULT");
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 118:
        enter_ign_on();
        tap(BCM_BTN_HAZARD, 40U);
        fault_on();
        zassert_true(g_ctx.hazard, "FAULT preserves hazard");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 119:
        fault_on();
        fault_source_off();
        zassert_true(g_ctx.fault_latched, "fault remains latched until acknowledgement");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 120:
        fault_on();
        clear_fault();
        tap(BCM_BTN_LOCK, 40U);
        zassert_true(g_ctx.locked, "lock recovers after clearing FAULT");
        assert_leds_on(BCM_LED_LOCK);
        break;
    case 121:
        fault_on();
        clear_fault();
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        zassert_equal(g_ctx.turn, BCM_TURN_LEFT, "turn recovers after FAULT");
        sample_blink(BCM_LED_LEFT, 500U, true);
        assert_leds_on(BCM_LED_IGN);
        break;
    case 122:
        enter_ign_on();
        fault_on();
        clear_fault();
        shift_gear();
        zassert_equal(g_ctx.gear, BCM_GEAR_DRIVE, "gear recovers after FAULT");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_GEAR | BCM_LED_LOCK);
        break;
    case 123:
        enter_ign_on();
        fault_on();
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "ignition can shut down during FAULT");
        zassert_true(g_ctx.fault_latched, "shutdown does not clear FAULT");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 124:
        fault_on();
        clear_fault();
        fault_on();
        zassert_true(g_ctx.fault_latched, "repeated fault relatches");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 125: {
        int filter_id;
        struct can_frame frame;
        struct can_frame rx;
        printk("TC_125: prepare BCM state\n");
        enter_ign_on();
        printk("TC_125: start CAN loopback\n");
        test_loopback_start(&filter_id);
        printk("TC_125: pack malformed-CRC frame\n");
        bcm_pack_frame(&g_ctx, &frame);
        frame.data[5] ^= 0x01U;
        printk("TC_125: call can_send\n");
        int err = can_send(can_dev, &frame, K_MSEC(100), NULL, NULL);
        zassert_ok(err, "TC_125 can_send failed: %d", err);
        printk("TC_125: frame sent, wait for RX\n");
        err = k_msgq_get(&test_rx_q, &rx, K_MSEC(200));
        zassert_ok(err, "TC_125 RX timeout/error: %d", err);
        printk("TC_125: RX received, apply malformed frame\n");
        err = bcm_apply_rx_frame(&g_ctx, &rx);
        zassert_not_ok(err, "bad CAN CRC rejected; result=%d", err);
        printk("TC_125: malformed frame rejected, stop CAN\n");
        test_loopback_stop(filter_id);
        zassert_true(g_ctx.fault_latched, "malformed CAN frame latches FAULT");
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        assert_leds_on(BCM_LED_IGN);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    }
    case 126: {
        int filter_id;
        struct can_frame frame;
        struct can_frame rx;
        test_loopback_start(&filter_id);
        bcm_pack_frame(&g_ctx, &frame);
        frame.dlc = 4U;
        zassert_ok(can_send(can_dev, &frame, K_MSEC(100), NULL, NULL));
        zassert_ok(k_msgq_get(&test_rx_q, &rx, K_MSEC(200)));
        zassert_not_ok(bcm_apply_rx_frame(&g_ctx, &rx), "malformed CAN frame rejected");
        test_loopback_stop(filter_id);
        zassert_true(g_ctx.fault_latched, "malformed CAN frame latches FAULT");
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    }
    case 127: {
        int filter_id;
        struct can_frame frame;
        struct can_frame rx;
        test_loopback_start(&filter_id);
        bcm_pack_frame(&g_ctx, &frame);
        frame.id = 0x199U;
        zassert_ok(can_send(can_dev, &frame, K_MSEC(100), NULL, NULL));
        zassert_equal(k_msgq_get(&test_rx_q, &rx, K_MSEC(20)), -EAGAIN,
                      "acceptance filter drops unknown CAN ID");
        test_loopback_stop(filter_id);
        zassert_false(g_ctx.fault_latched, "unknown ID alone does not latch FAULT");
        assert_all_leds_off();
        break;
    }
    case 128:
        enter_ign_on();
        bcm_core_step(&g_ctx, 0U, g_now);
        struct can_frame bad_frame;
        bcm_pack_frame(&g_ctx, &bad_frame);
        bad_frame.data[5] ^= 1U;
        zassert_not_ok(bcm_apply_rx_frame(&g_ctx, &bad_frame));
        clear_fault();
        zassert_false(g_ctx.fault_latched, "fault clear after bad CAN frame");
        assert_leds_on(BCM_LED_IGN);
        break;
    case 129:
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        zassert_true(g_ctx.lamp_test, "OFF left/right chord starts lamp test");
        for (uint32_t led = 0U; led < 10U; led++) {
            g_now = 40U + led * 120U;
            bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
            zassert_equal(g_ctx.led_mask, BIT(led),
                          "lamp scan LED %u of 10", led + 1U);
        }
        break;
    case 130:
        enter_ign_on();
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        zassert_true(g_ctx.interlock_err, "opposite turn chord reports conflict");
        assert_leds_on(BCM_LED_IGN | BCM_LED_ERR);
        break;
    case 131:
        enter_ign_on();
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        release(BCM_BTN_LEFT | BCM_BTN_RIGHT, 10U);
        zassert_false(g_ctx.interlock_err, "conflict clears after chord release");
        assert_leds_on(BCM_LED_IGN);
        break;
    case 132:
        enter_drive();
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_IGN_ON, "shutdown blocked in DRIVE");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_ERR);
        break;
    case 133:
        enter_drive();
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_IGN, 40U);
        zassert_equal(g_ctx.pwr, BCM_PWR_IGN_ON, "shutdown blocked in DRIVE");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_ERR);
        assert_leds_on(BCM_LED_BRAKE);
        break;
    case 134:
        enter_drive();
        tap(BCM_BTN_GEAR, 40U);
        zassert_equal(g_ctx.gear, BCM_GEAR_DRIVE, "DRIVE to PARK needs brake");
        zassert_true(g_ctx.interlock_err, "missing brake warns");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK | BCM_LED_GEAR | BCM_LED_ERR);
        break;
    case 135:
        enter_acc();
        press(BCM_BTN_BRAKE, 40U);
        tap(BCM_BTN_GEAR, 40U);
        zassert_true(g_ctx.interlock_err, "ACC cannot shift gear");
        assert_leds_on(BCM_LED_IGN);
        assert_leds_on(BCM_LED_BRAKE | BCM_LED_ERR);
        break;
    case 136:
        press(BCM_BTN_BRAKE, 40U);
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        zassert_true(g_ctx.lamp_test, "OFF left/right chord starts lamp test");
        for (uint32_t led = 0U; led < 10U; led++) {
            g_now = 80U + led * 120U;
            bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
            zassert_equal(g_ctx.led_mask, BIT(led) | BCM_LED_BRAKE,
                          "lamp scan LED %u of 10 preserves brake", led + 1U);
        }
        break;
    case 137:
        enter_ign_on();
        tap(BCM_BTN_HAZARD, 40U);
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        zassert_true(g_ctx.interlock_err, "chord conflict is reported with hazard");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        sample_blink(BCM_LED_ERR, 100000U, true);
        break;
    case 138:
        enter_ign_on();
        press(BCM_BTN_HAZARD | BCM_BTN_LOCK, 40U);
        release(BCM_BTN_HAZARD | BCM_BTN_LOCK, 10U);
        zassert_true(g_ctx.hazard, "hazard input accepted");
        zassert_true(g_ctx.locked, "lock input accepted");
        assert_leds_on(BCM_LED_IGN | BCM_LED_LOCK);
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 139:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        press(BCM_BTN_BRAKE | BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_HEADLIGHT);
        zassert_equal(g_ctx.head_pct, 100U, "passing overrides COS while held");
        break;
    case 140:
        enter_ign_on();
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        press(BCM_BTN_IGN, 40U);
        release(BCM_BTN_IGN, 10U);
        zassert_equal(g_ctx.pwr, BCM_PWR_OFF, "ignition shuts down while pass held");
        zassert_true(g_ctx.passing, "passing remains while button held");
        assert_leds_on(BCM_LED_HEADLIGHT);
        break;
    case 141:
        press(BCM_BTN_BRAKE | BCM_BTN_IGN | BCM_BTN_GEAR, 40U);
        set_inputs(g_ctx.raw_mask & ~(BCM_BTN_IGN | BCM_BTN_GEAR));
        zassert_equal(g_ctx.pwr, BCM_PWR_IGN_ON, "simultaneous start reaches IGN_ON");
        zassert_equal(g_ctx.gear, BCM_GEAR_PARK, "same-beat gear shift is rejected");
        zassert_true(g_ctx.interlock_err, "same-beat shift reports error");
        assert_leds_on(BCM_LED_IGN | BCM_LED_BRAKE | BCM_LED_ERR);
        break;
    case 142:
        enter_ign_on();
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT | BCM_BTN_FAULT, 40U);
        release(BCM_BTN_LEFT | BCM_BTN_RIGHT | BCM_BTN_FAULT, 10U);
        zassert_true(g_ctx.fault_latched, "FAULT has priority over conflict");
        assert_can_state();
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 143:
        enter_ign_on();
        press(BCM_BTN_WIPER | BCM_BTN_HEADLIGHT, 40U);
        release(BCM_BTN_WIPER | BCM_BTN_HEADLIGHT, 10U);
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "headlight cycle advances independently");
        zassert_equal(g_ctx.wiper, BCM_WIPER_INT, "wiper cycle advances independently");
        assert_leds_on(BCM_LED_IGN | BCM_LED_HEADLIGHT);
        sample_blink(BCM_LED_WIPER, 1500U, true);
        break;
    case 144:
        press(BCM_BTN_HAZARD | BCM_BTN_FAULT, 40U);
        release(BCM_BTN_HAZARD | BCM_BTN_FAULT, 10U);
        zassert_true(g_ctx.hazard, "hazard remains active");
        zassert_true(g_ctx.fault_latched, "fault is latched");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 145:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        assert_leds_on(BCM_LED_HEADLIGHT);
        release(BCM_BTN_HEADLIGHT, 10U);
        zassert_true(g_ctx.fmh_active, "pass release restores active FMH");
        zassert_equal(g_ctx.head_pct, 35U, "FMH brightness restored");
        break;
    case 146:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_true(g_ctx.fmh_active, "hazard does not cancel FMH");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        assert_leds_on(BCM_LED_HEADLIGHT);
        break;
    case 147:
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        tap(BCM_BTN_HAZARD, 40U);
        zassert_true(g_ctx.hazard, "hazard overrides lamp test");
        sample_blink(BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD, 500U, true);
        break;
    case 148:
        press(BCM_BTN_LEFT | BCM_BTN_RIGHT, 40U);
        release(BCM_BTN_LEFT | BCM_BTN_RIGHT, 10U);
        zassert_false(g_ctx.lamp_test, "lamp test exits when chord released");
        assert_all_leds_off();
        break;
    case 149:
        enter_ign_on();
        tap(BCM_BTN_LEFT, 29U);
        zassert_equal(g_ctx.stats.debounce_reject, 1U, "29 ms pulse rejected");
        zassert_equal(g_ctx.turn, BCM_TURN_OFF, "29 ms pulse does not turn on indicator");
        assert_leds_off(BCM_LED_LEFT);
        break;
    case 150:
        enter_ign_on();
        tap(BCM_BTN_LEFT, BCM_DEBOUNCE_MS);
        zassert_equal(g_ctx.turn, BCM_TURN_LEFT, "30 ms pulse accepted");
        sample_blink(BCM_LED_LEFT, 500U, true);
        assert_can_state();
        break;
    case 151:
        fault_on();
        fault_source_off();
        tap(BCM_BTN_HAZARD, BCM_HZD_CLEAR_MS - 1U);
        zassert_true(g_ctx.fault_latched, "1999 ms must retain FAULT");
        sample_blink(BCM_LED_ERR, 125U, true);
        break;
    case 152:
        fault_on();
        fault_source_off();
        tap(BCM_BTN_HAZARD, BCM_HZD_CLEAR_MS);
        zassert_false(g_ctx.fault_latched, "2000 ms clears FAULT");
        assert_leds_off(BCM_LED_ERR);
        sample_blink(BCM_LED_HAZARD, 500U, false);
        break;
    case 153:
        enter_ign_on();
        tap(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS - 1U);
        zassert_equal(g_ctx.head, BCM_HEAD_COS, "399 ms is short press");
        zassert_equal(g_ctx.head_pct, 35U, "COS output level");
        break;
    case 154:
        enter_ign_on();
        press(BCM_BTN_HEADLIGHT, BCM_HL_PASS_MS);
        zassert_equal(g_ctx.head, BCM_HEAD_OFF, "400 ms does not change stored mode");
        zassert_true(g_ctx.passing, "passing is active at 400 ms while held");
        zassert_equal(g_ctx.head_pct, 100U, "passing output is 100 percent while held");
        assert_leds_on(BCM_LED_HEADLIGHT);
        release(BCM_BTN_HEADLIGHT, 10U);
        zassert_false(g_ctx.passing, "passing ends on release");
        zassert_equal(g_ctx.head_pct, 0U, "passing output extinguishes on release");
        break;
    case 155:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        g_now = g_ctx.fmh_deadline_ms - 1U;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        zassert_true(g_ctx.fmh_active, "FMH active one millisecond before deadline");
        zassert_equal(g_ctx.head_pct, 35U, "FMH LED level before deadline");
        break;
    case 156:
        enter_ign_on();
        set_head(BCM_HEAD_COS);
        tap(BCM_BTN_IGN, 40U);
        g_now = g_ctx.fmh_deadline_ms;
        bcm_core_step(&g_ctx, g_ctx.raw_mask, g_now);
        zassert_false(g_ctx.fmh_active, "FMH inactive at deadline");
        zassert_equal(g_ctx.head_pct, 0U, "FMH LED off at deadline");
        break;
    case 157: {
        enter_ign_on();
        turn_on(BCM_TURN_LEFT);
        uint32_t start_ms = g_now;
        uint16_t previous = g_ctx.led_mask & BCM_LED_LEFT;
        unsigned int transitions = 0U;
        for (uint32_t elapsed = 100U; elapsed <= 2000U; elapsed += 100U) {
            bcm_core_step(&g_ctx, g_ctx.raw_mask, start_ms + elapsed);
            uint16_t current = g_ctx.led_mask & BCM_LED_LEFT;
            if (current != previous) transitions++;
            previous = current;
        }
        zassert_equal(transitions, 4U, "500 ms half-period gives four edges in 2 s");
        break;
    }
    case 158: {
        fault_on();
        unsigned int transitions = 0U;
        uint32_t start_ms = g_now;
        uint16_t previous = g_ctx.led_mask & BCM_LED_ERR;
        for (uint32_t elapsed = 25U; elapsed <= 1000U; elapsed += 25U) {
            bcm_core_step(&g_ctx, g_ctx.raw_mask, start_ms + elapsed);
            uint16_t current = g_ctx.led_mask & BCM_LED_ERR;
            if (current != previous) transitions++;
            previous = current;
        }
        zassert_equal(transitions, 8U, "125 ms half-period gives eight edges in 1 s");
        break;
    }
    case 159: {
        int filter_id;
        test_loopback_start(&filter_id);
        struct can_frame tx, rx;
        bcm_pack_frame(&g_ctx, &tx);
        for (unsigned int i = 0U; i < 16U; i++) {
            printk("TC_159 frame %u: calling can_send\n", i);
            int err = can_send(can_dev, &tx, K_MSEC(100), NULL, NULL);
            zassert_ok(err, "can_send failed at frame %u: %d", i, err);
            printk("TC_159 frame %u: sent, waiting for RX\n", i);
            zassert_ok(k_msgq_get(&test_rx_q, &rx, K_MSEC(200)));
            printk("TC_159 frame %u: RX received\n", i);
            zassert_ok(bcm_apply_rx_frame(&g_ctx, &rx));
        }
        zassert_equal(g_ctx.stats.rx_ok, 16U, "all 16 loopback frames received");
        zassert_equal(g_ctx.stats.rx_drop, 0U, "no frame dropped");
        test_loopback_stop(filter_id);
        break;
    }
    case 160: {
        int filter_id;
        test_loopback_start(&filter_id);
        struct can_frame tx, rx;
        bcm_pack_frame(&g_ctx, &tx);
        uint32_t start = k_cycle_get_32();
        int err = can_send(can_dev, &tx, K_MSEC(100), NULL, NULL);
        zassert_ok(err, "can_send failed in loopback RTT test: %d", err);
        k_busy_wait(10U);
        zassert_ok(k_msgq_get(&test_rx_q, &rx, K_MSEC(200)));
        uint64_t rtt_us = k_cyc_to_us_ceil64(k_cycle_get_32() - start);
        zassert_true(rtt_us > 0U, "loopback RTT must be positive");
        zassert_ok(bcm_apply_rx_frame(&g_ctx, &rx));
        printk("METRIC target=%s test=loopback_rtt_us value=%llu\n",
               CONFIG_BOARD_TARGET, (unsigned long long)rtt_us);
        test_loopback_stop(filter_id);
        break;
    }
    default:
        zassert_unreachable("Unknown testcase %u", tc);
    }

    assert_can_state();
}

#define REGISTER_CASE(name, id) \
    ZTEST(bcm_suite, test_##name) { \
        if (!testcase_selected_for_retry(id)) { \
            ztest_test_skip(); \
            return; \
        } \
        test_tc(id); \
    }

#define DECLARE_CASE(name, id) \
    COND_CODE_1(IS_EQ(BCM_RETRY_CASE_ID, 0), \
        (REGISTER_CASE(name, id)), \
        (COND_CODE_1(IS_EQ(id, BCM_RETRY_CASE_ID), \
            (REGISTER_CASE(name, id)), ())))

#if BCM_TEST_GROUP == 1
DECLARE_CASE(TC_001, 1)
DECLARE_CASE(TC_002, 2)
DECLARE_CASE(TC_003, 3)
DECLARE_CASE(TC_004, 4)
DECLARE_CASE(TC_005, 5)
DECLARE_CASE(TC_006, 6)
DECLARE_CASE(TC_007, 7)
DECLARE_CASE(TC_008, 8)
DECLARE_CASE(TC_009, 9)
DECLARE_CASE(TC_010, 10)
DECLARE_CASE(TC_011, 11)
DECLARE_CASE(TC_012, 12)
DECLARE_CASE(TC_013, 13)
DECLARE_CASE(TC_014, 14)
DECLARE_CASE(TC_015, 15)
DECLARE_CASE(TC_016, 16)
DECLARE_CASE(TC_017, 17)
DECLARE_CASE(TC_018, 18)
DECLARE_CASE(TC_019, 19)
DECLARE_CASE(TC_020, 20)
DECLARE_CASE(TC_021, 21)
DECLARE_CASE(TC_022, 22)
DECLARE_CASE(TC_023, 23)
DECLARE_CASE(TC_024, 24)
DECLARE_CASE(TC_025, 25)
DECLARE_CASE(TC_026, 26)
DECLARE_CASE(TC_027, 27)
DECLARE_CASE(TC_028, 28)
DECLARE_CASE(TC_029, 29)
DECLARE_CASE(TC_030, 30)
DECLARE_CASE(TC_031, 31)
DECLARE_CASE(TC_032, 32)
#elif BCM_TEST_GROUP == 2
DECLARE_CASE(TC_033, 33)
DECLARE_CASE(TC_034, 34)
DECLARE_CASE(TC_035, 35)
DECLARE_CASE(TC_036, 36)
DECLARE_CASE(TC_037, 37)
DECLARE_CASE(TC_038, 38)
DECLARE_CASE(TC_039, 39)
DECLARE_CASE(TC_040, 40)
DECLARE_CASE(TC_041, 41)
DECLARE_CASE(TC_042, 42)
DECLARE_CASE(TC_043, 43)
DECLARE_CASE(TC_044, 44)
DECLARE_CASE(TC_045, 45)
DECLARE_CASE(TC_046, 46)
DECLARE_CASE(TC_047, 47)
DECLARE_CASE(TC_048, 48)
DECLARE_CASE(TC_049, 49)
DECLARE_CASE(TC_050, 50)
DECLARE_CASE(TC_051, 51)
DECLARE_CASE(TC_052, 52)
DECLARE_CASE(TC_053, 53)
DECLARE_CASE(TC_054, 54)
DECLARE_CASE(TC_055, 55)
DECLARE_CASE(TC_056, 56)
DECLARE_CASE(TC_057, 57)
DECLARE_CASE(TC_058, 58)
DECLARE_CASE(TC_059, 59)
DECLARE_CASE(TC_060, 60)
DECLARE_CASE(TC_061, 61)
DECLARE_CASE(TC_062, 62)
DECLARE_CASE(TC_063, 63)
DECLARE_CASE(TC_064, 64)
#elif BCM_TEST_GROUP == 3
DECLARE_CASE(TC_065, 65)
DECLARE_CASE(TC_066, 66)
DECLARE_CASE(TC_067, 67)
DECLARE_CASE(TC_068, 68)
DECLARE_CASE(TC_069, 69)
DECLARE_CASE(TC_070, 70)
DECLARE_CASE(TC_071, 71)
DECLARE_CASE(TC_072, 72)
DECLARE_CASE(TC_073, 73)
DECLARE_CASE(TC_074, 74)
DECLARE_CASE(TC_075, 75)
DECLARE_CASE(TC_076, 76)
DECLARE_CASE(TC_077, 77)
DECLARE_CASE(TC_078, 78)
DECLARE_CASE(TC_079, 79)
DECLARE_CASE(TC_080, 80)
DECLARE_CASE(TC_081, 81)
DECLARE_CASE(TC_082, 82)
DECLARE_CASE(TC_083, 83)
DECLARE_CASE(TC_084, 84)
DECLARE_CASE(TC_085, 85)
DECLARE_CASE(TC_086, 86)
DECLARE_CASE(TC_087, 87)
DECLARE_CASE(TC_088, 88)
DECLARE_CASE(TC_089, 89)
DECLARE_CASE(TC_090, 90)
DECLARE_CASE(TC_091, 91)
DECLARE_CASE(TC_092, 92)
DECLARE_CASE(TC_093, 93)
DECLARE_CASE(TC_094, 94)
DECLARE_CASE(TC_095, 95)
DECLARE_CASE(TC_096, 96)
DECLARE_CASE(TC_097, 97)
DECLARE_CASE(TC_098, 98)
DECLARE_CASE(TC_099, 99)
DECLARE_CASE(TC_100, 100)
#elif BCM_TEST_GROUP == 4
DECLARE_CASE(TC_101, 101)
DECLARE_CASE(TC_102, 102)
DECLARE_CASE(TC_103, 103)
DECLARE_CASE(TC_104, 104)
DECLARE_CASE(TC_105, 105)
DECLARE_CASE(TC_106, 106)
DECLARE_CASE(TC_107, 107)
DECLARE_CASE(TC_108, 108)
DECLARE_CASE(TC_109, 109)
DECLARE_CASE(TC_110, 110)
DECLARE_CASE(TC_111, 111)
DECLARE_CASE(TC_112, 112)
DECLARE_CASE(TC_113, 113)
DECLARE_CASE(TC_114, 114)
DECLARE_CASE(TC_115, 115)
DECLARE_CASE(TC_116, 116)
DECLARE_CASE(TC_117, 117)
DECLARE_CASE(TC_118, 118)
DECLARE_CASE(TC_119, 119)
DECLARE_CASE(TC_120, 120)
DECLARE_CASE(TC_121, 121)
DECLARE_CASE(TC_122, 122)
DECLARE_CASE(TC_123, 123)
DECLARE_CASE(TC_124, 124)
DECLARE_CASE(TC_125, 125)
DECLARE_CASE(TC_126, 126)
DECLARE_CASE(TC_127, 127)
DECLARE_CASE(TC_128, 128)
#elif BCM_TEST_GROUP == 5
DECLARE_CASE(TC_129, 129)
DECLARE_CASE(TC_130, 130)
DECLARE_CASE(TC_131, 131)
DECLARE_CASE(TC_132, 132)
DECLARE_CASE(TC_133, 133)
DECLARE_CASE(TC_134, 134)
DECLARE_CASE(TC_135, 135)
DECLARE_CASE(TC_136, 136)
DECLARE_CASE(TC_137, 137)
DECLARE_CASE(TC_138, 138)
DECLARE_CASE(TC_139, 139)
DECLARE_CASE(TC_140, 140)
DECLARE_CASE(TC_141, 141)
DECLARE_CASE(TC_142, 142)
DECLARE_CASE(TC_143, 143)
DECLARE_CASE(TC_144, 144)
DECLARE_CASE(TC_145, 145)
DECLARE_CASE(TC_146, 146)
DECLARE_CASE(TC_147, 147)
DECLARE_CASE(TC_148, 148)
#elif BCM_TEST_GROUP == 6
DECLARE_CASE(TC_149, 149)
DECLARE_CASE(TC_150, 150)
DECLARE_CASE(TC_151, 151)
DECLARE_CASE(TC_152, 152)
DECLARE_CASE(TC_153, 153)
DECLARE_CASE(TC_154, 154)
DECLARE_CASE(TC_155, 155)
DECLARE_CASE(TC_156, 156)
DECLARE_CASE(TC_157, 157)
DECLARE_CASE(TC_158, 158)
DECLARE_CASE(TC_159, 159)
DECLARE_CASE(TC_160, 160)
#else
#error "Select BCM_TEST_GROUP 1..6 in testcase.yaml"
#endif
