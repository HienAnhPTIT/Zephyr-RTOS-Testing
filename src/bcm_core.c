#include "bcm_core.h"
#include <string.h>

void bcm_core_reset(struct bcm_ctx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
}

uint8_t bcm_crc_xor(const uint8_t data[5])
{
    return data[0] ^ data[1] ^ data[2] ^ data[3] ^ data[4];
}

static bool blink_on(uint32_t now_ms, uint32_t half_period_ms)
{
    return ((now_ms / half_period_ms) % 2U) == 0U;
}

static void refresh_outputs(struct bcm_ctx *ctx, uint32_t now_ms)
{
    uint16_t out = 0;

    if (now_ms < ctx->welcome_until_ms) {
        ctx->led_mask = 0x03FFU;
        ctx->head_pct = 100U;
        return;
    }

    if (ctx->lamp_test && !ctx->hazard) {
        uint8_t idx = (now_ms / 120U) % 10U;
        out |= BIT(idx);
        if (ctx->stable_mask & BCM_BTN_BRAKE) {
            out |= BCM_LED_BRAKE;
        }
        ctx->led_mask = out;
        ctx->head_pct = (out & BCM_LED_HEADLIGHT) ? 100U : 0U;
        return;
    }

    if (ctx->pwr == BCM_PWR_IGN_ON) {
        out |= BCM_LED_IGN;
    } else if (ctx->pwr == BCM_PWR_ACC && blink_on(now_ms, 1000U)) {
        out |= BCM_LED_IGN;
    }

    if (ctx->stable_mask & BCM_BTN_BRAKE) {
        out |= BCM_LED_BRAKE;
    }

    if (ctx->hazard) {
        if (blink_on(now_ms, 500U)) {
            out |= BCM_LED_LEFT | BCM_LED_RIGHT | BCM_LED_HAZARD;
        }
    } else if (!ctx->fault_latched && ctx->pwr == BCM_PWR_IGN_ON) {
        if (ctx->turn == BCM_TURN_LEFT && blink_on(now_ms, 500U)) {
            out |= BCM_LED_LEFT;
        } else if (ctx->turn == BCM_TURN_RIGHT && blink_on(now_ms, 500U)) {
            out |= BCM_LED_RIGHT;
        }
    }

    if (ctx->fault_latched) {
        if (blink_on(now_ms, 125U)) {
            out |= BCM_LED_ERR;
        }
    } else if (ctx->interlock_err) {
        out |= BCM_LED_ERR;
    }

    if (ctx->passing) {
        out |= BCM_LED_HEADLIGHT;
        ctx->head_pct = 100U;
    } else if (ctx->fmh_active) {
        out |= BCM_LED_HEADLIGHT;
        ctx->head_pct = 35U;
    } else if (ctx->pwr == BCM_PWR_IGN_ON && ctx->head == BCM_HEAD_COS) {
        out |= BCM_LED_HEADLIGHT;
        ctx->head_pct = 35U;
    } else if (ctx->pwr == BCM_PWR_IGN_ON && !ctx->fault_latched && ctx->head == BCM_HEAD_PHA) {
        out |= BCM_LED_HEADLIGHT;
        ctx->head_pct = 100U;
    } else {
        ctx->head_pct = 0U;
    }

    if (ctx->locked) {
        out |= BCM_LED_LOCK;
    }

    if (!ctx->fault_latched && ctx->pwr >= BCM_PWR_ACC) {
        if (ctx->wiper == BCM_WIPER_INT && blink_on(now_ms, 1500U)) {
            out |= BCM_LED_WIPER;
        } else if (ctx->wiper == BCM_WIPER_FAST && blink_on(now_ms, 400U)) {
            out |= BCM_LED_WIPER;
        }
    }

    if (ctx->gear == BCM_GEAR_DRIVE) {
        out |= BCM_LED_GEAR;
    }

    ctx->led_mask = out;
}

static void handle_short_press(struct bcm_ctx *ctx, uint8_t bit, uint32_t now_ms)
{
    bool brake = (ctx->stable_mask & BCM_BTN_BRAKE) != 0U;

    switch (bit) {
    case 0: /* btn-ign */
        if (ctx->gear == BCM_GEAR_DRIVE) {
            ctx->interlock_err = true;
            return;
        }
        if (ctx->pwr == BCM_PWR_IGN_ON) {
            bool start_fmh = (ctx->head == BCM_HEAD_COS);
            ctx->pwr = BCM_PWR_OFF;
            ctx->turn = BCM_TURN_OFF;
            ctx->turn_mem = BCM_TURN_OFF;
            ctx->wiper = BCM_WIPER_OFF;
            ctx->head = BCM_HEAD_OFF;
            if (start_fmh) {
                ctx->fmh_active = true;
                ctx->fmh_deadline_ms = now_ms + BCM_FMH_MS;
            }
        } else if (brake && ctx->gear == BCM_GEAR_PARK) {
            ctx->pwr = BCM_PWR_IGN_ON;
            if (ctx->fmh_active) {
                ctx->fmh_active = false;
                ctx->head = BCM_HEAD_COS;
            } else {
                ctx->welcome_until_ms = now_ms + 150U;
            }
        } else {
            ctx->pwr = (ctx->pwr == BCM_PWR_OFF) ? BCM_PWR_ACC : BCM_PWR_OFF;
            if (ctx->pwr == BCM_PWR_OFF) {
                ctx->wiper = BCM_WIPER_OFF;
            }
        }
        break;
    case 2: /* btn-left */
        if (!ctx->fault_latched && ctx->pwr == BCM_PWR_IGN_ON) {
            enum bcm_turn next = (ctx->turn == BCM_TURN_LEFT) ? BCM_TURN_OFF : BCM_TURN_LEFT;
            if (ctx->hazard) {
                ctx->turn_mem = next;
            } else {
                ctx->turn = next;
            }
        }
        break;
    case 3: /* btn-right */
        if (!ctx->fault_latched && ctx->pwr == BCM_PWR_IGN_ON) {
            enum bcm_turn next = (ctx->turn == BCM_TURN_RIGHT) ? BCM_TURN_OFF : BCM_TURN_RIGHT;
            if (ctx->hazard) {
                ctx->turn_mem = next;
            } else {
                ctx->turn = next;
            }
        }
        break;
    case 4: /* btn-hazard */
        ctx->hazard = !ctx->hazard;
        if (ctx->hazard) {
            ctx->turn_mem = ctx->turn;
            ctx->turn = BCM_TURN_OFF;
        } else if (ctx->pwr == BCM_PWR_IGN_ON && !ctx->fault_latched) {
            ctx->turn = ctx->turn_mem;
        }
        break;
    case 5: /* btn-fault */
        ctx->fault_src = !ctx->fault_src;
        if (ctx->fault_src) {
            ctx->fault_latched = true;
            ctx->locked = false;
            ctx->turn = BCM_TURN_OFF;
            ctx->wiper = BCM_WIPER_OFF;
            ctx->stats.fault_count++;
        }
        break;
    case 6: /* btn-headlight (short) */
        if (!ctx->fault_latched && ctx->pwr == BCM_PWR_IGN_ON) {
            ctx->head = (enum bcm_head)((ctx->head + 1U) % 3U);
        }
        break;
    case 7: /* btn-lock */
        if (ctx->fmh_active) {
            ctx->fmh_active = false;
            ctx->locked = true;
        } else if (!ctx->fault_latched) {
            ctx->locked = !ctx->locked;
        }
        break;
    case 8: /* btn-wiper */
        if (!ctx->fault_latched && ctx->pwr >= BCM_PWR_ACC) {
            ctx->wiper = (enum bcm_wiper)((ctx->wiper + 1U) % 3U);
        }
        break;
    case 9: /* btn-gear */
        if (!ctx->fault_latched && ctx->pwr == BCM_PWR_IGN_ON && brake) {
            ctx->gear = (ctx->gear == BCM_GEAR_PARK) ? BCM_GEAR_DRIVE : BCM_GEAR_PARK;
            ctx->locked = (ctx->gear == BCM_GEAR_DRIVE);
        } else {
            ctx->interlock_err = true;
        }
        break;
    default:
        break;
    }
}

void bcm_core_step(struct bcm_ctx *ctx, uint16_t raw_mask, uint32_t now_ms)
{
    uint16_t start_and_gear = BCM_BTN_IGN | BCM_BTN_GEAR;
    bool same_beat_start_shift = ctx->pwr != BCM_PWR_IGN_ON &&
                                 (ctx->raw_mask & start_and_gear) == start_and_gear &&
                                 (raw_mask & start_and_gear) == 0U;
    ctx->interlock_err = false;

    for (uint8_t i = 0; i < 10U; i++) {
        bool was_raw = (ctx->raw_mask & BIT(i)) != 0U;
        bool now_raw = (raw_mask & BIT(i)) != 0U;
        bool was_st  = (ctx->stable_mask & BIT(i)) != 0U;

        if (now_raw && !was_raw) {
            ctx->press_ts[i] = now_ms;
            ctx->long_fired[i] = false;
        } else if (now_raw && (now_ms - ctx->press_ts[i]) >= BCM_DEBOUNCE_MS) {
            ctx->stable_mask |= BIT(i);
            if (i == 6U && (now_ms - ctx->press_ts[i]) >= BCM_HL_PASS_MS) {
                ctx->passing = true;
                ctx->long_fired[i] = true;
            }
            if (i == 4U && !ctx->long_fired[i] &&
                (now_ms - ctx->press_ts[i]) >= BCM_HZD_CLEAR_MS) {
                ctx->long_fired[i] = true;
                if (ctx->fault_latched && !ctx->fault_src) {
                    ctx->fault_latched = false;
                }
            }
        } else if (!now_raw && was_raw) {
            uint32_t held = now_ms - ctx->press_ts[i];
            if (!was_st && held < BCM_DEBOUNCE_MS) {
                ctx->stats.debounce_reject++;
            } else if (!ctx->long_fired[i]) {
                if (i == 9U && same_beat_start_shift) {
                    ctx->interlock_err = true;
                } else {
                    handle_short_press(ctx, i, now_ms);
                }
            }
            if (i == 6U) {
                ctx->passing = false;
            }
            ctx->stable_mask &= ~BIT(i);
            ctx->long_fired[i] = false;
        }
    }

    ctx->raw_mask = raw_mask;

    bool chord_lr = ((ctx->stable_mask & (BCM_BTN_LEFT | BCM_BTN_RIGHT)) ==
                     (BCM_BTN_LEFT | BCM_BTN_RIGHT));
    ctx->lamp_test = (ctx->pwr == BCM_PWR_OFF) && chord_lr;
    if (ctx->pwr == BCM_PWR_IGN_ON && chord_lr && !ctx->fault_latched) {
        ctx->interlock_err = true;
    }

    if (ctx->fmh_active && (int32_t)(now_ms - ctx->fmh_deadline_ms) >= 0) {
        ctx->fmh_active = false;
    }

    refresh_outputs(ctx, now_ms);
}

void bcm_pack_frame(const struct bcm_ctx *ctx, struct can_frame *out)
{
    memset(out, 0, sizeof(*out));
    out->id = ctx->fault_latched ? BCM_CAN_ID_FAULT : BCM_CAN_ID_NORMAL;
    out->dlc = BCM_CAN_DLC;
    out->data[0] = (uint8_t)(ctx->stable_mask & 0xFFU);
    out->data[1] = (uint8_t)((ctx->stable_mask >> 8) & 0x03U);
    out->data[2] = (uint8_t)(ctx->led_mask & 0xFFU);
    out->data[3] = (uint8_t)((ctx->led_mask >> 8) & 0x03U);
    out->data[4] = (uint8_t)((ctx->pwr & 0x03U) |
                             ((ctx->gear & 0x01U) << 2) |
                             ((ctx->head & 0x03U) << 3) |
                             ((ctx->wiper & 0x03U) << 5) |
                             ((ctx->fault_latched ? 1U : 0U) << 7));
    out->data[5] = bcm_crc_xor(out->data);
}

int bcm_apply_rx_frame(struct bcm_ctx *ctx, const struct can_frame *rx)
{
    if (rx->id != BCM_CAN_ID_NORMAL && rx->id != BCM_CAN_ID_FAULT) {
        return -ENOENT;
    }
    if (rx->dlc != BCM_CAN_DLC || rx->data[5] != bcm_crc_xor(rx->data)) {
        ctx->fault_latched = true;
        ctx->stats.rx_drop++;
        return -EBADMSG;
    }
    ctx->stats.rx_ok++;
    return 0;
}
