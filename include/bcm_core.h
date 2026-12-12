#ifndef BCM_CORE_H_
#define BCM_CORE_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/drivers/can.h>

#define BCM_BTN_IGN       BIT(0) /* GPIO 4  */
#define BCM_BTN_BRAKE     BIT(1) /* GPIO 5  */
#define BCM_BTN_LEFT      BIT(2) /* GPIO 6  */
#define BCM_BTN_RIGHT     BIT(3) /* GPIO 7  */
#define BCM_BTN_HAZARD    BIT(4) /* GPIO 8  */
#define BCM_BTN_FAULT     BIT(5) /* GPIO 9  */
#define BCM_BTN_HEADLIGHT BIT(6) /* GPIO 16 */
#define BCM_BTN_LOCK      BIT(7) /* GPIO 2  */
#define BCM_BTN_WIPER     BIT(8) /* GPIO 1  */
#define BCM_BTN_GEAR      BIT(9) /* GPIO 42 */

#define BCM_LED_IGN       BIT(0) /* GPIO 10 */
#define BCM_LED_BRAKE     BIT(1) /* GPIO 11 */
#define BCM_LED_LEFT      BIT(2) /* GPIO 12 */
#define BCM_LED_RIGHT     BIT(3) /* GPIO 13 */
#define BCM_LED_HAZARD    BIT(4) /* GPIO 14 */
#define BCM_LED_ERR       BIT(5) /* GPIO 15 */
#define BCM_LED_HEADLIGHT BIT(6) /* GPIO 21 */
#define BCM_LED_LOCK      BIT(7) /* GPIO 47 */
#define BCM_LED_WIPER     BIT(8) /* GPIO 41 */
#define BCM_LED_GEAR      BIT(9) /* GPIO 40 */

#define BCM_CAN_ID_NORMAL 0x120U
#define BCM_CAN_ID_FAULT  0x121U
#define BCM_CAN_DLC       6U

#define BCM_DEBOUNCE_MS   30U
#define BCM_HL_PASS_MS    400U
#define BCM_HZD_CLEAR_MS  2000U
#define BCM_FMH_MS        5000U

enum bcm_power { BCM_PWR_OFF = 0, BCM_PWR_ACC = 1, BCM_PWR_IGN_ON = 2 };
enum bcm_gear  { BCM_GEAR_PARK = 0, BCM_GEAR_DRIVE = 1 };
enum bcm_head  { BCM_HEAD_OFF = 0, BCM_HEAD_COS = 1, BCM_HEAD_PHA = 2 };
enum bcm_wiper { BCM_WIPER_OFF = 0, BCM_WIPER_INT = 1, BCM_WIPER_FAST = 2 };
enum bcm_turn  { BCM_TURN_OFF = 0, BCM_TURN_LEFT = 1, BCM_TURN_RIGHT = 2 };

struct bcm_stats {
    uint32_t tx_ok;
    uint32_t tx_fail;
    uint32_t rx_ok;
    uint32_t rx_drop;
    uint32_t debounce_reject;
    uint32_t fault_count;
};

struct bcm_ctx {
    enum bcm_power pwr;
    enum bcm_gear gear;
    enum bcm_head head;
    enum bcm_wiper wiper;
    enum bcm_turn turn;
    enum bcm_turn turn_mem;
    bool hazard;
    bool locked;
    bool fault_src;
    bool fault_latched;
    bool interlock_err;
    bool lamp_test;
    bool passing;
    bool fmh_active;
    uint32_t fmh_deadline_ms;
    uint32_t welcome_until_ms;
    uint16_t raw_mask;
    uint16_t stable_mask;
    uint32_t press_ts[10];
    bool long_fired[10];
    uint16_t led_mask;
    uint8_t head_pct;
    struct bcm_stats stats;
};

void bcm_core_reset(struct bcm_ctx *ctx);
uint8_t bcm_crc_xor(const uint8_t data[5]);
void bcm_pack_frame(const struct bcm_ctx *ctx, struct can_frame *out);
int bcm_apply_rx_frame(struct bcm_ctx *ctx, const struct can_frame *rx);
void bcm_core_step(struct bcm_ctx *ctx, uint16_t raw_mask, uint32_t now_ms);

#endif
