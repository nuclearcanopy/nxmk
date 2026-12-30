#include "ec_settings.h"
#ifdef EC_SETTINGS_MASK_HOST_TEST
#include "task.h"
static bool s_custom_calibration = true;
static rt_cfg_t s_rt_cfg;
static uint16_t s_classic_release_pm = 100;
static bool s_settings_dirty;
#if HHKB_RT_KEYMASK
static hhkb_rt_mask_t s_rt_mask;
static uint32_t s_rt_mask_revision;
static volatile bool s_rt_mask_storage_event;
static void rt_mask_init(void);
#endif
#else
#ifdef HHKB_COMPACT_STORAGE
#include "../via_settings/hhkb_compact_storage.h"
#endif
#include "FreeRTOS.h"
#include "classic_matrix.h"
#include "deep_repeat.h"
#include "dip_switch.h"
#include "dmk_fmt.h"
#include "layers.h"
#include "settings_storage_guard.h"
#include "socd.h"
#include "stm32l0xx.h"
#include "task.h"
#include "usb.h"
#include "usb_descriptors.h"
#include <string.h>
#define CAL_REQ_ENTER() taskENTER_CRITICAL()
#define CAL_REQ_EXIT() taskEXIT_CRITICAL()
#include "cal_request.h"

#define TOPRE_TYPICAL_TRAVEL_COUNTS 2370U
#define CAL_BASELINE_SAMPLES 16U
// Drift-aware capture (aroum/dmk#18). The drift/spread thresholds are
// unmeasured placeholders pending a hardware noise trace ("Needs hardware" in
// docs/analysis/calibration-sag.md). Keep them tunable and do not tune them
// from theory; the per-key retry below limits the cost of a wrong threshold.
#define CAL_SETTLE_SCANS 16       // scans discarded after start/period change
#define CAL_MAX_CAPTURE_SCANS 128 // counted scans before instability rejects
#define CAL_DRIFT_ABS 8           // |mean(last8)-mean(first8)| floor, counts
#define CAL_DRIFT_MEAN_DIV 64     // ... plus mean/64 of the window
#define CAL_SPREAD_MAX 64         // max-min over one window, counts
#define CAL_UNSTABLE_LIMIT 3      // failed windows before a key is rejected
#define HHKB_SETTINGS_SAVE_DELAY_MS 500U

static uint16_t s_cal_baseline[MATRIX_COLS][MATRIX_ROWS];
uint16_t s_cal_peak[MATRIX_COLS][MATRIX_ROWS];
rt_key_t s_rt_keys[MATRIX_COLS][MATRIX_ROWS];

static bool s_custom_calibration = true;
static bool s_calibration_mode = false;
static bool s_capture_baseline = false;
static uint8_t s_cal_baseline_samples = 0;

#define MATRIX_MASK_WORDS ((MATRIX_COLS * MATRIX_ROWS + 31) / 32)
static uint32_t s_calibrated_mask[MATRIX_MASK_WORDS];
static uint8_t calibrated_key_count(void) {
    uint8_t count = 0;
    for (unsigned i = 0; i < MATRIX_MASK_WORDS; ++i)
        count += __builtin_popcount(s_calibrated_mask[i]);
    return count;
}
static uint32_t s_cal_down_mask[MATRIX_MASK_WORDS];
// Press-start peak for the [CAL] peak log. While a baseline capture is running
// the array is dead (record_peak cannot run yet), so it doubles as the per-key
// capture state: failed windows so far, or CAL_STATE_DONE once the key's mean
// is frozen or the key is rejected. Both roles fit 16 bits and never overlap;
// the per-key retry must not add arrays because the STM32L072 RAM budget is
// full (aroum/dmk#18).
#define CAL_STATE_DONE 0xFFFFu // resolved (frozen mean) or rejected
// Rejected at capture. Not zero: a zero baseline is a valid measurement.
#define CAL_BASE_REJECTED 0xFFFFu
static uint16_t s_cal_press_start_peak[MATRIX_COLS][MATRIX_ROWS];
static uint16_t s_capture_base[MATRIX_COLS][MATRIX_ROWS];
static uint16_t s_capture_peak[MATRIX_COLS][MATRIX_ROWS];
// Per-key window statistics for the drift check (aroum/dmk#18).
static uint16_t s_capture_first8[MATRIX_COLS][MATRIX_ROWS];
static uint16_t s_capture_min[MATRIX_COLS][MATRIX_ROWS], s_capture_max[MATRIX_COLS][MATRIX_ROWS];
static uint8_t s_cal_settle_scans = 0;
static uint8_t s_cal_windows = 0;   // completed capture windows in this run
static bool s_cal_unstable = false; // last capture rejected keys as unstable

static uint8_t s_gesc_overrides, s_gesc_ignore;

static rt_cfg_t s_rt_cfg = {
    .rt_enabled = false,
    .bottom_dz = 5,
    .act_pm = 350, // 1.4 mm actuation (35% of the 4 mm range)
    .press_pm = 25,
    .release_pm = 25,
    .reset_pm = 50, // 0.2 mm top dead zone
};
static uint16_t s_classic_release_pm = 100; // Default 10% travel hysteresis (0.4 mm)
static uint8_t s_actuation_offset_pct = 35;
#if HHKB_RT_KEYMASK
static hhkb_rt_mask_t s_rt_mask;
static uint32_t s_rt_mask_revision;
static volatile bool s_rt_mask_storage_event;
static void rt_mask_init(void);
#endif

static uint8_t s_scan_rate = 4;    // 1000 Hz
static bool s_power_saving = true; // Enabled by default
static bool s_oversampling_requested = false;
static uint8_t s_tapping_term_10ms = 22; // 220 ms
static uint8_t s_quick_tap_10ms = 15;    // 150 ms
static uint8_t s_permissive_hold = 1;
static uint8_t s_tap_preferred = 0;
static uint8_t s_led_mode[2] = {2, 3};

static volatile bool s_settings_dirty = false;
static volatile TickType_t s_settings_dirty_time = 0;

// Debug console & monitoring
static volatile uint8_t s_debug_flags = 0;
static volatile uint32_t s_matrix_scans_total = 0;
static volatile uint32_t s_matrix_scans_prev = 0;
static volatile uint32_t s_matrix_rate_hz = 0;
static volatile uint8_t s_dbg_col = 0;
static volatile uint8_t s_dbg_row = 0;
static volatile uint16_t s_dbg_raw = 0;
static volatile uint16_t s_dbg_norm = 0;
static volatile bool s_dbg_pending;
static volatile bool s_dbg_down = false;
static uint16_t s_last_reported_raw[MATRIX_COLS][MATRIX_ROWS];
static uint32_t s_last_reported_down_mask[MATRIX_MASK_WORDS];
static uint32_t s_debug_rest_pending[MATRIX_MASK_WORDS];

static inline bool is_reported_down(uint8_t col, uint8_t row) {
    uint8_t idx = col * MATRIX_ROWS + row;
    return (s_last_reported_down_mask[idx / 32] & (1U << (idx % 32))) != 0;
}

static inline void set_reported_down(uint8_t col, uint8_t row, bool down) {
    uint8_t idx = col * MATRIX_ROWS + row;
    if (down) {
        s_last_reported_down_mask[idx / 32] |= (1U << (idx % 32));
    } else {
        s_last_reported_down_mask[idx / 32] &= ~(1U << (idx % 32));
    }
}

static uint16_t compute_crc16(const uint8_t *data, size_t len) {
#ifdef HHKB_COMPACT_STORAGE
    return hhkb_storage_crc16(data, len);
#else
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int j = 0; j < 8; j++) {
            if (crc & 0x8000)
                crc = (crc << 1) ^ 0x1021;
            else
                crc <<= 1;
        }
    }
    return crc;
#endif
}

#define HHKB_FACTORY_BASELINE_ADDR 0x08081000UL

#ifdef HHKB_HYBRID
// Per-key baseline/peak captured from this specific board's VIA calibration
// routine (hhkb_calibration_start/finish), read back over the debug channel
// and baked in here so a fresh flash/factory-reset starts from real measured
// values instead of the flat 800/3170 generic fallback. [col][row] indexed.
static const uint16_t HHKB_PERSONAL_CAL_BASELINE[MATRIX_COLS][MATRIX_ROWS] = {
    {784, 642, 468, 698}, // col 0
    {333, 595, 496, 823}, // col 1
    {564, 894, 617, 369}, // col 2
    {631, 468, 382, 894}, // col 3
    {639, 520, 312, 551}, // col 4
    {693, 389, 619, 346}, // col 5
    {580, 307, 391, 417}, // col 6
    {639, 571, 609, 456}, // col 7
    {742, 493, 459, 309}, // col 8
    {481, 523, 551, 376}, // col 9
    {752, 553, 711, 601}, // col 10
    {493, 560, 324, 390}, // col 11
    {596, 476, 700, 637}, // col 12
    {493, 604, 538, 616}, // col 13
    {435, 973, 639, 894}, // col 14
};
static const uint16_t HHKB_PERSONAL_CAL_PEAK[MATRIX_COLS][MATRIX_ROWS] = {
    {3149, 2702, 2581, 2771}, // col 0
    {2889, 3086, 3003, 2905}, // col 1
    {2912, 3222, 2876, 2927}, // col 2
    {2860, 2929, 2957, 3222}, // col 3
    {2892, 2928, 2853, 2988}, // col 4
    {2958, 2966, 2952, 3004}, // col 5
    {3064, 2853, 2872, 2800}, // col 6
    {2892, 2924, 2970, 2929}, // col 7
    {3029, 2940, 2927, 3016}, // col 8
    {3060, 2956, 2988, 3067}, // col 9
    {2946, 3044, 2852, 2980}, // col 10
    {3039, 2925, 2957, 3069}, // col 11
    {2992, 3051, 3065, 3013}, // col 12
    {2759, 3008, 3050, 3106}, // col 13
    {2808, 3093, 2892, 3222}, // col 14
};
#endif

static uint16_t get_factory_baseline(uint8_t col, uint8_t row) {
#ifdef HHKB_HYBRID
    return HHKB_PERSONAL_CAL_BASELINE[col][row];
#else
    const uint16_t *base = (const uint16_t *)HHKB_FACTORY_BASELINE_ADDR;
    uint8_t idx = (col << 3) | (row & 7);
    uint16_t val = base[idx];
    return (val >= 20u && val <= 2000) ? val : 0;
#endif
}

static uint16_t get_default_baseline(uint8_t col, uint8_t row) {
    uint16_t f_base = get_factory_baseline(col, row);
    return (f_base != 0) ? f_base : 800;
}

static uint16_t get_default_peak(uint8_t col, uint8_t row) {
#ifdef HHKB_HYBRID
    uint16_t p = HHKB_PERSONAL_CAL_PEAK[col][row];
    if (p != 0)
        return p;
#endif
    uint16_t base = get_default_baseline(col, row);
    uint32_t peak = (uint32_t)base + TOPRE_TYPICAL_TRAVEL_COUNTS;
    return (peak <= 4095) ? (uint16_t)peak : 4000;
}

// aroum/dmk#18: heal a sagged range saved by earlier firmware. A resting value
// below half the default combined with less than half of the typical Topre
// travel was sampled before the sensor settled, where the drifting resting
// level alone passed as a "press" (276/553 against a default of 800).
static bool cal_range_sagged(uint16_t base, uint16_t peak, uint16_t def_base) {
    if (base >= (uint16_t)(def_base / 2))
        return false;
    return (unsigned)peak - (unsigned)base < TOPRE_TYPICAL_TRAVEL_COUNTS / 2;
}

#define WORD_ALIGNED_SIZE(n) (((n) + 3U) & ~3U)
extern bool hhkb_eeprom_clear_words(volatile uint32_t *dst, size_t words);

bool vial_keyboard_reset_allowed(void) {
#if defined(HHKB_SW6_REBOOT_TO_BANK1) && HHKB_SW6_REBOOT_TO_BANK1
    return !dip_switch_get(DIP_SW6);
#else
    return true;
#endif
}

bool vial_keyboard_settings_reset(void) {
    s_settings_dirty = false;
#ifdef HHKB_COMPACT_STORAGE
    return hhkb_compact_reset();
#else
    volatile uint32_t *words = (volatile uint32_t *)USER_EEPROM_ADDR;
    const volatile hhkb_eeprom_cal_t *cal = (const volatile hhkb_eeprom_cal_t *)words;
    size_t current_size = cal->magic == USER_EEPROM_MAGIC && cal->version == USER_EEPROM_VERSION
                              ? sizeof(*cal)
                              : offsetof(hhkb_eeprom_cal_t, curve);
    size_t size = hhkb_settings_owned_size(cal->magic, USER_EEPROM_MAGIC, current_size, offsetof(hhkb_eeprom_cal_t, rt),
                                           WORD_ALIGNED_SIZE(offsetof(hhkb_eeprom_cal_t, scan_rate)),
                                           offsetof(hhkb_eeprom_cal_t, curve));
    if (size == SIZE_MAX)
        return true; // Foreign data has no DMK record to reset.
    // The version is cleared near the end of the erase. The appended bytes are cleared first.
    return hhkb_eeprom_clear_words(words, size / sizeof(*words));
#endif
}

bool hhkb_settings_storage_writable(void) {
#ifdef HHKB_COMPACT_STORAGE
    return hhkb_compact_writable();
#else
    const volatile uint8_t *bytes = (const volatile uint8_t *)USER_EEPROM_ADDR;
    if (bytes[4] != USER_EEPROM_VERSION || *(const volatile uint32_t *)bytes != USER_EEPROM_MAGIC) {
        for (size_t i = offsetof(hhkb_eeprom_cal_t, curve); i < sizeof(hhkb_eeprom_cal_t); ++i)
            if (bytes[i] != 0)
                return false;
    }
    return hhkb_settings_region_writable(
        bytes, USER_EEPROM_MAGIC, sizeof(hhkb_eeprom_cal_t), offsetof(hhkb_eeprom_cal_t, rt),
        WORD_ALIGNED_SIZE(offsetof(hhkb_eeprom_cal_t, scan_rate)), offsetof(hhkb_eeprom_cal_t, curve));
#endif
}

void hhkb_settings_mark_dirty(void) {
    TickType_t now = xTaskGetTickCount();
    taskENTER_CRITICAL();
    s_settings_dirty_time = now;
    s_settings_dirty = true;
    taskEXIT_CRITICAL();
}

// Cross-task request slot; see hhkb_calibration_request_start(). Declared here
// so the save path can hold off while a start request is still unapplied.
static volatile uint8_t s_cal_request;

// Called by vial_eeprom_task in the USB task, before the keymap writer.
// Do not call this EEPROM transaction concurrently from another task.
void hhkb_calibration_save_to_eeprom(void) {
    if (s_calibration_mode || s_cal_request == CAL_REQ_START) {
        // hhkb_calibration_finish() rewrites the calibration tables in the
        // matrix task with no lock; snapshotting mid-update could persist a
        // torn half-old/half-new table under a valid CRC. The whole rewrite
        // happens while s_calibration_mode is set, and finish marks the
        // settings dirty again, so deferring here loses nothing. A pending
        // start request is held off the same way (aroum/dmk#18): its capture
        // window must not overlap EEPROM programming.
        hhkb_settings_mark_dirty();
        return;
    }
    if (!hhkb_settings_storage_writable())
        return;
#ifndef HHKB_COMPACT_STORAGE
    if (FLASH->PECR & FLASH_PECR_PELOCK) {
        FLASH->PEKEYR = 0x89ABCDEF;
        FLASH->PEKEYR = 0x02030405;
    }
    if (FLASH->PECR & FLASH_PECR_PELOCK) {
#ifdef DEBUG_CONSOLE_ENABLE
        if (hhkb_get_debug_flag(DEBUG_FLAG_EEPROM))
            debug_console_printf("[EEPROM] write failed: PECR locked\r\n");
#endif
        hhkb_settings_mark_dirty();
        return;
    }

#endif
    hhkb_eeprom_cal_t cal = {0};
    cal.magic = USER_EEPROM_MAGIC;
    cal.version = USER_EEPROM_VERSION;
    // The matrix task owns calibration updates; snapshot them atomically.
    taskENTER_CRITICAL();
    cal.actuation_pct = (uint8_t)(s_rt_cfg.act_pm / 10);
    cal.rt = s_rt_cfg;
    // Store repeat settings in spare threshold bits without changing the EEPROM layout.
    uint16_t repeat = hhkb_repeat_save();
    cal.rt.act_pm |= (repeat & 31U) << 11;
    cal.rt.press_pm |= ((repeat >> 5) & 31U) << 11;
    cal.rt.reset_pm |= (repeat >> 10) << 8;
    memcpy(cal.curve, ec_curve_settings, sizeof(cal.curve));
    cal.debug_flags = s_debug_flags;
    cal.debug_flags |= 0x40; // rt.bottom_dz occupies the former RT padding byte.
    memcpy(cal.led_mode, s_led_mode, sizeof(cal.led_mode));
    cal.led_mode[1] |= s_gesc_overrides << 4;
    // Both thresholds use 11 bits. Keep the compact EEPROM record size and CRC.
    uint16_t socd = socd_config;
    cal.classic_release_pm = s_classic_release_pm | ((socd & 31U) << 11);
    cal.rt.release_pm |= (socd >> 5) << 11;
    cal.scan_rate = (s_scan_rate & 0x07) | ((s_gesc_ignore & 3) << 3) | (s_power_saving ? 0x80 : 0);
    cal.tapping_term_10ms = s_tapping_term_10ms;
    cal.quick_tap_10ms = s_quick_tap_10ms;
    cal.flags = (s_permissive_hold ? 1 : 0) | (s_tap_preferred ? 2 : 0) | (s_oversampling_requested ? 4 : 0) |
                (s_custom_calibration ? 8 : 0) | ((s_debug_flags & DEBUG_FLAG_TOPRE) ? 16 : 0) |
                ((s_led_mode[0] & 3) << 6);

    memcpy(cal.baseline, s_cal_baseline, sizeof(cal.baseline));
    memcpy(cal.peak, s_cal_peak, sizeof(cal.peak));
    taskEXIT_CRITICAL();
    cal.crc16 = compute_crc16((const uint8_t *)&cal.baseline, sizeof(cal) - offsetof(hhkb_eeprom_cal_t, baseline));

#ifdef HHKB_COMPACT_STORAGE
    hhkb_compact_save_cal(&cal);
#else
    volatile uint32_t *dst = (volatile uint32_t *)USER_EEPROM_ADDR;
    const uint32_t *src = (const uint32_t *)&cal;
    bool wrote = false;
    for (size_t i = 0; i < sizeof(hhkb_eeprom_cal_t) / 4; i++) {
        if (dst[i] != src[i]) {
            while (FLASH->SR & FLASH_SR_BSY)
                ;
            const uint32_t errors =
                FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_SIZERR | FLASH_SR_NOTZEROERR | FLASH_SR_FWWERR;
            FLASH->SR = errors | FLASH_SR_EOP;
            dst[i] = src[i];
            while (FLASH->SR & FLASH_SR_BSY)
                ;
            if ((FLASH->SR & errors) || dst[i] != src[i]) {
                FLASH->PECR |= FLASH_PECR_PELOCK;
#ifdef DEBUG_CONSOLE_ENABLE
                if (hhkb_get_debug_flag(DEBUG_FLAG_EEPROM))
                    debug_console_printf("[EEPROM] write failed at word %u\r\n", (unsigned)i);
#endif
                hhkb_settings_mark_dirty();
                return;
            }
            wrote = true;
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
    FLASH->PECR |= FLASH_PECR_PELOCK;
#ifdef DEBUG_CONSOLE_ENABLE
    if (wrote && hhkb_get_debug_flag(DEBUG_FLAG_EEPROM))
        debug_console_printf("[EEPROM] settings saved\r\n");
#else
    (void)wrote;
#endif
#endif
}

void hhkb_calibration_load(void) {
#if HHKB_RT_KEYMASK
    rt_mask_init();
#endif
    const volatile hhkb_eeprom_cal_t *cal = (const volatile hhkb_eeprom_cal_t *)USER_EEPROM_ADDR;
#ifdef HHKB_COMPACT_STORAGE
    hhkb_eeprom_cal_t restored = {0};
    hhkb_compact_load_cal(&restored);
    cal = &restored; // Legacy EEPROM is never imported; release upgrade requires a wipe.
#if HHKB_RT_KEYMASK
    hhkb_rt_mask_t restored_mask;
    if (hhkb_compact_load_mask(&restored_mask))
        hhkb_rt_mask_restore(&restored_mask);
#endif
#endif
    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
        for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
            s_cal_baseline[col][row] = get_default_baseline(col, row);
            s_cal_peak[col][row] = get_default_peak(col, row);
        }
    }
    rt_cfg_defaults(&s_rt_cfg);
    s_rt_cfg.act_pm = 350;
    s_actuation_offset_pct = 35;
    s_classic_release_pm = 100;
    s_rt_cfg.press_pm = 25;
    s_rt_cfg.release_pm = 25;
    // Factory default is mode 1 (seven-key Rapid Trigger): rt_mask_init() above
    // already set the default mask, so enable RT to match.
    s_rt_cfg.rt_enabled = true;
    s_debug_flags = 0;
    s_gesc_overrides = 0;
    s_gesc_ignore = 0;
    socd_config = 0;
    hhkb_repeat_load(0);

    if (cal->magic == USER_EEPROM_MAGIC && cal->version == USER_EEPROM_VERSION &&
        cal->crc16 ==
            compute_crc16((const uint8_t *)&cal->baseline, sizeof(*cal) - offsetof(hhkb_eeprom_cal_t, baseline))) {
        for (unsigned i = 0; i < EC_CURVE_FIELDS; ++i)
            ec_curve_set(EC_CURVE_ENABLE + i, cal->curve[i]);

        uint8_t raw_rate = cal->scan_rate & 0x07;
        if (raw_rate <= 4)
            s_scan_rate = raw_rate;
        s_power_saving = (cal->scan_rate & 0x80) != 0;
        if (cal->tapping_term_10ms >= 5 && cal->tapping_term_10ms <= 50)
            s_tapping_term_10ms = cal->tapping_term_10ms;
        if (cal->quick_tap_10ms <= 50)
            s_quick_tap_10ms = cal->quick_tap_10ms;
        s_permissive_hold = (cal->flags & 1) != 0;
        s_tap_preferred = (cal->flags & 2) != 0;
        s_oversampling_requested = (cal->flags & 4) != 0;
        s_custom_calibration = (cal->flags & 8) != 0;
        for (unsigned i = 0; i < 2; ++i) {
            uint8_t led = cal->led_mode[i] & 0x0f;
            if (led <= 4)
                s_led_mode[i] = led;
        }
        s_debug_flags = cal->debug_flags & 0x3f;
        s_gesc_overrides = cal->led_mode[1] >> 4;
        s_gesc_ignore = (cal->scan_rate >> 3) & 3;

        hhkb_repeat_load((cal->rt.act_pm >> 11) | ((cal->rt.press_pm >> 11) << 5) | ((cal->rt.reset_pm >> 8) << 10));
        uint16_t act_pm = cal->rt.act_pm & 0x7ff;
        uint16_t press_pm = cal->rt.press_pm & 0x7ff;
        if (act_pm >= 25 && act_pm <= 1125)
            s_rt_cfg.act_pm = act_pm;
        if (press_pm >= 25 && press_pm <= 1125)
            s_rt_cfg.press_pm = press_pm;
        uint16_t rt_release_pm = cal->rt.release_pm & 0x7ff;
        if (rt_release_pm >= 25 && rt_release_pm <= 1125)
            s_rt_cfg.release_pm = rt_release_pm;
        uint16_t reset_pm = cal->rt.reset_pm & 255;
        if (reset_pm <= 150)
            s_rt_cfg.reset_pm = reset_pm;
        if (s_rt_cfg.act_pm <= s_rt_cfg.reset_pm)
            s_rt_cfg.act_pm = s_rt_cfg.reset_pm + 25;
        s_rt_cfg.rt_enabled = cal->rt.rt_enabled;
        if ((cal->debug_flags & 0x40) && cal->rt.bottom_dz <= 10)
            s_rt_cfg.bottom_dz = cal->rt.bottom_dz;
        s_actuation_offset_pct = (uint8_t)(s_rt_cfg.act_pm / 10);
        uint16_t classic_release_pm = cal->classic_release_pm & 0x7ff;
        if (classic_release_pm >= 25 && classic_release_pm <= 1125)
            s_classic_release_pm = classic_release_pm;
        socd_config = (cal->classic_release_pm >> 11) | ((cal->rt.release_pm >> 11) << 5);

        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
                uint16_t def_b = get_default_baseline(col, row);
                uint16_t def_p = get_default_peak(col, row);
                uint16_t base = cal->baseline[col][row];
                uint16_t peak = cal->peak[col][row];
                // An already-saved sagged baseline self-heals to defaults.
                if (cal_range_sagged(base, peak, def_b)) {
                    base = def_b;
                    peak = def_p;
                }
                s_cal_baseline[col][row] =
                    (s_custom_calibration && base <= 2000) ? base : def_b;
                s_cal_peak[col][row] =
                    (s_custom_calibration && peak > s_cal_baseline[col][row] + RT_MIN_RANGE && peak <= 4095) ? peak
                                                                                                             : def_p;
            }
        }
    } else {
        // Defaults: factory baseline + typical travel
        for (uint8_t col = 0; col < MATRIX_COLS; col++) {
            for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
                s_cal_baseline[col][row] = get_default_baseline(col, row);
                s_cal_peak[col][row] = get_default_peak(col, row);
            }
        }
    }

    for (uint8_t c = 0; c < MATRIX_COLS; c++) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            rt_key_set_range(&s_rt_keys[c][r], s_cal_baseline[c][r], s_cal_peak[c][r]);
            rt_key_reset(&s_rt_keys[c][r]);
        }
    }
    // The hardware initializer rebuilds the LUT after this loader returns.
#ifdef HHKB_COMPACT_STORAGE
    hhkb_calibration_save_to_eeprom();
#endif
}

extern bool hhkb_compact_busy(void);
bool vial_keyboard_eeprom_busy(void) {
    taskENTER_CRITICAL();
    bool dirty = s_settings_dirty;
    taskEXIT_CRITICAL();
    return dirty || hhkb_compact_busy();
}

void vial_keyboard_eeprom_task(void) {
    TickType_t now = xTaskGetTickCount();
    taskENTER_CRITICAL();
    bool save = s_settings_dirty && (now - s_settings_dirty_time) >= pdMS_TO_TICKS(HHKB_SETTINGS_SAVE_DELAY_MS);
    if (save)
        s_settings_dirty = false;
    taskEXIT_CRITICAL();
    if (save) {
        ec_curve_rebuild();
        hhkb_calibration_save_to_eeprom();
    }
}

void hhkb_calibration_request_start(void) {
    // Hold off a pending save: restarting the 500 ms delay lets the matrix
    // task apply the request first, after which saves defer on calibration
    // (aroum/dmk#18).
    hhkb_settings_mark_dirty();
    cal_request_post(&s_cal_request, CAL_REQ_START);
}
void hhkb_calibration_request_finish(void) {
    cal_request_post(&s_cal_request, CAL_REQ_FINISH);
}

// Matrix task only, outside a scan.
void hhkb_calibration_apply_pending(void) {
    cal_request_t req = cal_request_take(&s_cal_request);
    if (req == CAL_REQ_START)
        hhkb_calibration_start();
    else if (req == CAL_REQ_FINISH)
        hhkb_calibration_finish();
}

// [CAL] lines are produced in the matrix task, whose 1 KB stack cannot carry
// the vsnprintf chain (~1 KB). Latch compact events here and let the USB task
// format them in hhkb_cal_log_flush(). Single producer (matrix task), single
// consumer (USB task); the barriers order the entry stores against the index.
enum { CAL_LOG_START = 1, CAL_LOG_BASELINE, CAL_LOG_KEY, CAL_LOG_PEAK, CAL_LOG_FINISH };
typedef struct {
    uint8_t kind, row, col, count;
    uint16_t a, b;
} cal_log_evt_t;
static cal_log_evt_t s_cal_log[8];
static volatile uint8_t s_cal_log_head, s_cal_log_tail;

static void cal_log_push(uint8_t kind, uint8_t row, uint8_t col, uint8_t count, uint16_t a, uint16_t b) {
    uint8_t head = s_cal_log_head;
    if ((uint8_t)(head - s_cal_log_tail) >= 8)
        return; // full: drop the event
    cal_log_evt_t *evt = &s_cal_log[head % 8];
    evt->kind = kind;
    evt->row = row;
    evt->col = col;
    evt->count = count;
    evt->a = a;
    evt->b = b;
    __asm volatile("" ::: "memory");
    s_cal_log_head = (uint8_t)(head + 1);
}

void hhkb_cal_log_flush(void) {
    while (s_cal_log_tail != s_cal_log_head) {
        __asm volatile("" ::: "memory");
        const cal_log_evt_t *evt = &s_cal_log[s_cal_log_tail % 8];
        switch (evt->kind) {
        case CAL_LOG_START:
            debug_console_printf("[CAL] baseline...\r\n");
            break;
        case CAL_LOG_BASELINE:
            // Per-key captured base is the direct sag measurement (aroum/dmk#18).
            debug_console_printf(s_cal_unstable ? "[CAL] unstable\r\n" : "[CAL] baseline ok\r\n");
            for (uint8_t c = 0; c < MATRIX_COLS; ++c) {
                for (uint8_t r = 0; r < MATRIX_ROWS; ++r) {
                    if (keyboard_get_flat_key_index(r, c) < 0)
                        continue;
                    debug_console_printf("[CAL] baseline R%u C%u=%u\r\n", r, c, s_capture_base[c][r]);
                }
            }
            break;
        case CAL_LOG_KEY: {
            char bar[21];
            uint8_t pct = (uint8_t)((evt->count * 100U) / NUM_KEYS);
            uint8_t filled = (uint8_t)((evt->count * 20U) / NUM_KEYS);
            for (uint8_t b = 0; b < 20; b++)
                bar[b] = (b < filled) ? '=' : ' ';
            bar[20] = '\0';
            debug_console_printf("[CAL] [%s] %u%% %u/%u R%u C%u peak=%u base=%u\r\n", bar, pct, evt->count, NUM_KEYS,
                                 evt->row, evt->col, evt->a, evt->b);
            if (evt->count >= NUM_KEYS) {
                debug_console_printf("[CAL] all %u keys done\r\n", (unsigned)NUM_KEYS);
            }
            break;
        }
        case CAL_LOG_PEAK:
            debug_console_printf("[CAL] R%u C%u peak: %u -> %u\r\n", evt->row, evt->col, evt->a, evt->b);
            break;
        case CAL_LOG_FINISH:
            debug_console_printf("[CAL] Finished. Updated %u/%u keys.\r\n", evt->count, NUM_KEYS);
            break;
        }
        s_cal_log_tail = (uint8_t)(s_cal_log_tail + 1);
    }
}

void hhkb_calibration_start(void) {
    memset(s_capture_base, 0, sizeof(s_capture_base));
    memset(s_capture_first8, 0, sizeof(s_capture_first8));
    // All keys pending again; this also resets the capture-state role of
    // s_cal_press_start_peak (see its declaration).
    memset(s_cal_press_start_peak, 0, sizeof(s_cal_press_start_peak));
    s_cal_baseline_samples = CAL_BASELINE_SAMPLES;
    // Discard the scans right after start: they carry the settle transient.
    s_cal_settle_scans = CAL_SETTLE_SCANS;
    s_cal_windows = 0;
    s_cal_unstable = false;
    memset(s_calibrated_mask, 0, sizeof(s_calibrated_mask));
    memset(s_cal_down_mask, 0, sizeof(s_cal_down_mask));
    s_capture_baseline = true;
    s_calibration_mode = true;
    if (hhkb_get_debug_flag(DEBUG_FLAG_CAL)) {
        cal_log_push(CAL_LOG_START, 0, 0, 0, 0, 0);
    }
}

void hhkb_calibration_finish(void) {
    if (!s_calibration_mode)
        return;
    for (uint8_t c = 0; c < MATRIX_COLS; c++) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            uint8_t k_idx = c * MATRIX_ROWS + r;
            bool was_actuated = (s_calibrated_mask[k_idx / 32] & (1U << (k_idx % 32))) != 0;
            // Do not save a range that the loader would reject after reboot.
            // A press must have been detected (was_actuated, base + a quarter
            // of the typical Topre travel) and carried the key through at
            // least half of that travel; the drifting resting level of a
            // sagged capture is not a press (aroum/dmk#18).
            if (was_actuated && s_capture_base[c][r] <= 2000 &&
                s_capture_peak[c][r] > s_capture_base[c][r] + RT_MIN_RANGE &&
                s_capture_peak[c][r] >= s_capture_base[c][r] + TOPRE_TYPICAL_TRAVEL_COUNTS / 2 &&
                s_capture_peak[c][r] <= 4095) {
                s_cal_baseline[c][r] = s_capture_base[c][r];
                s_cal_peak[c][r] = s_capture_peak[c][r];
            } else {
                // Unusable captures remain unchanged, and must not count as saved.
                s_calibrated_mask[k_idx / 32] &= ~(1U << (k_idx % 32));
            }
            rt_key_set_range(&s_rt_keys[c][r], s_cal_baseline[c][r], s_cal_peak[c][r]);
            rt_key_reset(&s_rt_keys[c][r]);
        }
    }
    if (hhkb_get_debug_flag(DEBUG_FLAG_CAL)) {
        cal_log_push(CAL_LOG_FINISH, 0, 0, calibrated_key_count(), 0, 0);
    }
    s_calibration_mode = false;
    s_custom_calibration = true;
    hhkb_settings_mark_dirty();
}

bool hhkb_calibration_enabled(void) {
    return s_custom_calibration;
}
void hhkb_calibration_set_enabled(bool enabled) {
    if (s_custom_calibration == enabled)
        return;
    s_custom_calibration = enabled;
    hhkb_settings_mark_dirty();
}
bool hhkb_is_calibrating(void) {
    return s_calibration_mode;
}

uint8_t hhkb_gesc_ignore(void) {
    return s_gesc_ignore;
}
void hhkb_gesc_set_ignore(uint8_t value) {
    if (value <= 3 && value != s_gesc_ignore) {
        s_gesc_ignore = value;
        hhkb_settings_mark_dirty();
    }
}
uint8_t hhkb_gesc_overrides(void) {
    return s_gesc_overrides;
}
void hhkb_gesc_set_override(uint8_t index, bool enabled) {
    if (index >= 4)
        return;
    uint8_t mask = 1U << index;
    uint8_t value = enabled ? s_gesc_overrides | mask : s_gesc_overrides & ~mask;
    if (value == s_gesc_overrides)
        return;
    s_gesc_overrides = value;
    hhkb_settings_mark_dirty();
}

uint8_t hhkb_get_scan_rate(void) {
    return s_scan_rate;
}
void hhkb_set_scan_rate(uint8_t rate) {
    if (rate > 4)
        return;
    taskENTER_CRITICAL();
    s_scan_rate = rate;
    taskEXIT_CRITICAL();
    hhkb_settings_mark_dirty();
}

bool hhkb_get_power_saving(void) {
    return s_power_saving;
}
void hhkb_set_power_saving(bool enabled) {
    if (s_power_saving == enabled)
        return;
    s_power_saving = enabled;
    hhkb_settings_mark_dirty();
}

bool hhkb_get_oversampling(void) {
    return s_oversampling_requested;
}
void hhkb_set_oversampling(bool enabled) {
    if (s_oversampling_requested == enabled)
        return;
    s_oversampling_requested = enabled;
    hhkb_settings_mark_dirty();
}

uint8_t hhkb_get_hold_tap_setting(uint8_t id) {
    switch (id) {
    case 0:
        return s_tapping_term_10ms;
    case 1:
        return s_permissive_hold;
    case 2:
        return s_tap_preferred;
    case 3:
        return s_quick_tap_10ms;
    default:
        return 0;
    }
}

void hhkb_set_hold_tap_setting(uint8_t id, uint8_t value) {
    taskENTER_CRITICAL();
    if (id == 0 && value >= 5 && value <= 50)
        s_tapping_term_10ms = value;
    else if (id == 1 && value <= 1)
        s_permissive_hold = value;
    else if (id == 2 && value <= 1)
        s_tap_preferred = value;
    else if (id == 3 && value <= 50)
        s_quick_tap_10ms = value;
    else {
        taskEXIT_CRITICAL();
        return;
    }
    taskEXIT_CRITICAL();
    hhkb_settings_mark_dirty();
}

uint16_t hold_tap_config_value(uint8_t id) {
    switch (id) {
    case 0:
        return (uint16_t)s_tapping_term_10ms * 10;
    case 1:
        return s_permissive_hold;
    case 2:
        return s_tap_preferred;
    case 3:
        return (uint16_t)s_quick_tap_10ms * 10;
    default:
        return 0;
    }
}

uint8_t hhkb_get_led_mode(uint8_t index) {
    return index < 2 ? s_led_mode[index] : 0;
}
void hhkb_set_led_mode(uint8_t index, uint8_t mode) {
    if (index < 2 && mode <= 4) {
        s_led_mode[index] = mode;
        hhkb_settings_mark_dirty();
    }
}

uint8_t hhkb_rt_get(uint8_t id) {
    switch (id) {
    case 1:
        return s_rt_cfg.act_pm / 25;
#if HHKB_RT_KEYMASK
    case 3:
        return hhkb_rt_mode_get();
#else
    case 3:
        return s_rt_cfg.rt_enabled;
#endif
    case 65:
        return s_rt_cfg.bottom_dz;
    case 4:
        return s_rt_cfg.press_pm / 25;
    case 5:
        return s_classic_release_pm / 25;
    case 11:
        return s_rt_cfg.release_pm / 25;
    case 6:
        return s_rt_cfg.reset_pm / 25;
    default:
        return 0;
    }
}

void hhkb_rt_set(uint8_t id, uint8_t value) {
#if HHKB_RT_KEYMASK
    if (id == 3) {
        if (value <= 2) {
            hhkb_rt_mode_set(value);
            hhkb_settings_mark_dirty();
        }
        return;
    }
#endif
    taskENTER_CRITICAL();
    if (id == 65 && value <= 10) {
        s_rt_cfg.bottom_dz = value;
    } else if (id == 3) {
        s_rt_cfg.rt_enabled = value != 0;
    } else if (id == 6) {
        if (value <= 6) {
            s_rt_cfg.reset_pm = value * 25;
            if (s_rt_cfg.act_pm <= s_rt_cfg.reset_pm)
                s_rt_cfg.act_pm = s_rt_cfg.reset_pm + 25;
        }
    } else if (value >= 1 && value <= 45) {
        uint16_t pm = value * 25;
        if (id == 1) {
            if (pm <= s_rt_cfg.reset_pm)
                pm = s_rt_cfg.reset_pm + 25;
            s_rt_cfg.act_pm = pm;
            s_actuation_offset_pct = (uint8_t)(pm / 10);
        }
        if (id == 4)
            s_rt_cfg.press_pm = pm;
        if (id == 5)
            s_classic_release_pm = pm;
        if (id == 11)
            s_rt_cfg.release_pm = pm;
    }
    taskEXIT_CRITICAL();
    hhkb_settings_mark_dirty();
}

void hhkb_set_actuation_point_pct(uint8_t pct) {
    if (pct < 10)
        pct = 10;
    if (pct > 90)
        pct = 90;
    taskENTER_CRITICAL();
    s_actuation_offset_pct = pct;
    uint16_t pm = (uint16_t)pct * 10;
    if (pm <= s_rt_cfg.reset_pm)
        pm = s_rt_cfg.reset_pm + 25;
    s_rt_cfg.act_pm = pm;
    taskEXIT_CRITICAL();
    hhkb_settings_mark_dirty();
}

uint8_t hhkb_get_actuation_point_pct(void) {
    return (uint8_t)(s_rt_cfg.act_pm / 10);
}

// Debug API
bool hhkb_get_debug_flag(uint8_t flag) {
    return (s_debug_flags & flag) != 0 && !keyboard_paranoid_mode();
}

void hhkb_set_debug_flag(uint8_t flag, bool enabled) {
    uint8_t previous = s_debug_flags;
    if (enabled)
        s_debug_flags |= flag;
    else
        s_debug_flags &= ~flag;
    if (previous != s_debug_flags)
        hhkb_settings_mark_dirty();
}

void hhkb_record_matrix_scan(void) {
    if (hhkb_get_debug_flag(DEBUG_FLAG_RATE))
        s_matrix_scans_total++;
}

uint32_t hhkb_get_matrix_rate_hz(void) {
    return s_matrix_rate_hz;
}

void hhkb_calc_rates(uint32_t elapsed_ms) {
    if (elapsed_ms == 0)
        return;
    uint32_t total = s_matrix_scans_total;
    uint32_t diff = total - s_matrix_scans_prev;
    s_matrix_scans_prev = total;
    // 32-bit is exact here: diff would need > 4.29M scans per interval to overflow.
    s_matrix_rate_hz = (diff * 1000U + (elapsed_ms / 2)) / elapsed_ms;
}

bool hhkb_get_debug_enabled(void) {
    return hhkb_get_debug_flag(DEBUG_FLAG_TOPRE);
}
void hhkb_set_debug_enabled(bool enabled) {
    hhkb_set_debug_flag(DEBUG_FLAG_TOPRE, enabled);
}

void hhkb_debug_feed_sample(uint8_t col, uint8_t row, uint16_t raw, uint16_t norm, bool is_pressed) {
    if (col >= MATRIX_COLS || row >= MATRIX_ROWS)
        return;

    uint16_t base = s_cal_baseline[col][row];
    bool was_pressed = is_reported_down(col, row);

    if (!hhkb_get_debug_flag(DEBUG_FLAG_TOPRE))
        return;

    bool resting = !is_pressed && norm < 50;
    if (resting) {
        uint16_t last_raw = s_last_reported_raw[col][row];
        if (!was_pressed && (last_raw == 0 || last_raw == base))
            return;
    } else if (is_pressed == was_pressed) {
        int diff = (int)raw - s_last_reported_raw[col][row];
        if (diff >= -40 && diff <= 40)
            return;
    }
    if (is_pressed != was_pressed)
        set_reported_down(col, row, is_pressed);

    s_last_reported_raw[col][row] = resting ? base : raw;
    unsigned index = col * MATRIX_ROWS + row;
    uint32_t bit = 1U << (index % 32);
    taskENTER_CRITICAL();
    if (resting) {
        s_debug_rest_pending[index / 32] |= bit;
        if (s_dbg_col == col && s_dbg_row == row)
            s_dbg_pending = false;
        taskEXIT_CRITICAL();
        return;
    }
    s_debug_rest_pending[index / 32] &= ~bit;
    s_dbg_col = col;
    s_dbg_row = row;
    s_dbg_raw = raw;
    s_dbg_norm = norm;
    s_dbg_down = is_pressed;
    s_dbg_pending = true;
    taskEXIT_CRITICAL();
}

// USB consumes the latest travel update when the console endpoint is available.
void hhkb_debug_flush_sample(void) {
    if (hhkb_get_debug_enabled()) {
        // Rest reports survive replacement of the ordinary travel sample.
        for (unsigned word = 0; word < MATRIX_MASK_WORDS; ++word) {
            taskENTER_CRITICAL();
            uint32_t pending = s_debug_rest_pending[word];
            if (pending != 0) {
                s_debug_rest_pending[word] = pending & (pending - 1);
                taskEXIT_CRITICAL();
                unsigned index = word * 32 + (unsigned)__builtin_ctz(pending);
                unsigned col = index / MATRIX_ROWS, row = index % MATRIX_ROWS;
                unsigned base = s_cal_baseline[col][row];
                debug_console_printf("[ANALOG] R%u C%u : raw=%u base=%u peak=%u travel=0%% UP\r\n", row, col, base,
                                     (unsigned)s_cal_peak[col][row]);
                return;
            }
            taskEXIT_CRITICAL();
        }
    }
    hhkb_cal_log_flush();
    if (!s_dbg_pending)
        return;
    taskENTER_CRITICAL();
    uint8_t row = s_dbg_row, col = s_dbg_col;
    uint16_t raw = s_dbg_raw, norm = s_dbg_norm;
    bool down = s_dbg_down;
    s_dbg_pending = false;
    taskEXIT_CRITICAL();
    if (hhkb_get_debug_enabled())
        debug_console_printf("[ANALOG] R%u C%u : raw=%u base=%u peak=%u travel=%u%% %s\r\n", row, col, raw,
                             s_cal_baseline[col][row], s_cal_peak[col][row], norm / 10, down ? "DN" : "UP");
}

void hhkb_get_debug_key_str(char *buf, size_t max_len) {
    dmk_snprintf(buf, max_len, "C%u R%u (%s)", s_dbg_col, s_dbg_row, s_dbg_down ? "Pressed" : "Released");
}

void hhkb_get_debug_raw_str(char *buf, size_t max_len) {
    dmk_snprintf(buf, max_len, "Raw:%u (B:%u P:%u)", s_dbg_raw, s_cal_baseline[s_dbg_col][s_dbg_row],
                 s_cal_peak[s_dbg_col][s_dbg_row]);
}

void hhkb_get_debug_travel_str(char *buf, size_t max_len) {
    if (ec_curve_lut) {
        unsigned depth_um = s_dbg_norm * 4u;
        dmk_snprintf(buf, max_len, "Travel: %u.%03u mm", depth_um / 1000, depth_um % 1000);
    } else {
        dmk_snprintf(buf, max_len, "Travel: %u.%u%%", s_dbg_norm / 10, s_dbg_norm % 10);
    }
}

void hhkb_cal_print_keys(void) {
    debug_console_printf(s_calibration_mode ? "[CAL] missing:" : "[CAL] unchanged:");
    unsigned missing = 0;
    for (uint8_t c = 0; c < MATRIX_COLS; ++c) {
        for (uint8_t r = 0; r < MATRIX_ROWS; ++r) {
            if (keyboard_get_flat_key_index(r, c) < 0)
                continue;
            unsigned index = c * MATRIX_ROWS + r;
            if (!(s_calibrated_mask[index / 32] & (1U << (index % 32)))) {
                debug_console_printf(" R%u C%u", r, c);
                ++missing;
            }
        }
    }
    debug_console_printf(missing ? "\r\n" : " none\r\n");
}

void hhkb_get_cal_status_str(char *buf, size_t max_len) {
    if (s_cal_request == CAL_REQ_START) {
        dmk_snprintf(buf, max_len, "In progress: 0/%u keys", NUM_KEYS);
        return;
    }
    if (s_calibration_mode) {
        uint8_t count = calibrated_key_count();
        dmk_snprintf(buf, max_len, "In progress: %u/%u keys", count, NUM_KEYS);
        return;
    }
    if (s_cal_unstable) {
        dmk_snprintf(buf, max_len, "Cal: unstable");
        return;
    }
    if (!s_custom_calibration) {
        dmk_snprintf(buf, max_len, "Using defaults");
        return;
    }

#ifdef HHKB_COMPACT_STORAGE
    const char *status = hhkb_compact_status();
    if (strcmp(status, "Saved (compressed)") != 0 || s_settings_dirty) {
        dmk_snprintf(buf, max_len, "%s", s_settings_dirty ? "Pending" : status);
        return;
    }
    const volatile uint16_t (*saved_base)[MATRIX_ROWS] = s_cal_baseline;
    const volatile uint16_t (*saved_peak)[MATRIX_ROWS] = s_cal_peak;
#else
    const volatile hhkb_eeprom_cal_t *cal = (const volatile hhkb_eeprom_cal_t *)USER_EEPROM_ADDR;
    if (cal->magic != USER_EEPROM_MAGIC || cal->version != USER_EEPROM_VERSION ||
        cal->crc16 !=
            compute_crc16((const uint8_t *)&cal->baseline, sizeof(*cal) - offsetof(hhkb_eeprom_cal_t, baseline))) {
        dmk_snprintf(buf, max_len, "No verified EEPROM record");
        return;
    }
    const volatile uint16_t (*saved_base)[MATRIX_ROWS] = cal->baseline;
    const volatile uint16_t (*saved_peak)[MATRIX_ROWS] = cal->peak;
#endif
    unsigned custom_count = 0;
    for (uint8_t c = 0; c < MATRIX_COLS; c++) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            if (keyboard_get_flat_key_index(r, c) < 0)
                continue;
            uint16_t base = saved_base[c][r];
            uint16_t peak = saved_peak[c][r];
            if (base <= 2000 && peak > base + RT_MIN_RANGE && peak <= 4095 &&
                (base != get_default_baseline(c, r) || peak != get_default_peak(c, r))) {
                custom_count++;
            }
        }
    }
    dmk_snprintf(buf, max_len, "%u/%u saved custom ranges", custom_count, NUM_KEYS);
}

#endif // EC_SETTINGS_MASK_HOST_TEST
rt_cfg_t hhkb_get_scan_cfg(void) {
    taskENTER_CRITICAL();
    rt_cfg_t cfg = s_rt_cfg;
    if (!cfg.rt_enabled)
        cfg.release_pm = s_classic_release_pm;
    else if (!s_custom_calibration) {
        if (cfg.press_pm < 100)
            cfg.press_pm = 100;
        if (cfg.release_pm < 100)
            cfg.release_pm = 100;
    }
    taskEXIT_CRITICAL();
    return cfg;
}

#if HHKB_RT_KEYMASK
static void rt_mask_init(void) {
    hhkb_rt_mask_default(&s_rt_mask);
    s_rt_mask_revision = 0;
    s_rt_mask_storage_event = false;
}

void hhkb_rt_mask_restore(const hhkb_rt_mask_t *mask) {
    taskENTER_CRITICAL();
    s_rt_mask = *mask;
    // Legacy per-key selections are neither the seven-key default nor the full
    // board, and the 3-way selector only reaches those two. Normalize anything
    // else to the default so a saved custom set cannot leak into mode 1.
    // Both checks are byte-exact (is_default is a memcmp, is_full requires the
    // reserved nibble clear), so partial masks, near-matches and reserved-nibble
    // garbage all count as "anything else".
    if (!hhkb_rt_mask_is_full(&s_rt_mask) && !hhkb_rt_mask_is_default(&s_rt_mask))
        hhkb_rt_mask_default(&s_rt_mask);
    taskEXIT_CRITICAL();
}

uint8_t hhkb_rt_mode_get(void) {
    taskENTER_CRITICAL();
    bool enabled = s_rt_cfg.rt_enabled;
    bool full = enabled && hhkb_rt_mask_is_full(&s_rt_mask);
    taskEXIT_CRITICAL();
    return enabled ? (full ? 2 : 1) : 0;
}

bool hhkb_rt_mode_set(uint8_t mode) {
    if (mode > 2)
        return false;
    taskENTER_CRITICAL();
    bool changed = (mode != 0) != s_rt_cfg.rt_enabled;
    s_rt_cfg.rt_enabled = mode != 0;
    hhkb_rt_mask_t target;
    if (mode == 2)
        hhkb_rt_mask_full(&target);
    else
        hhkb_rt_mask_default(&target);
    if (!hhkb_rt_mask_equal(&target, &s_rt_mask)) {
        s_rt_mask = target;
        ++s_rt_mask_revision;
        s_rt_mask_storage_event = true;
        changed = true;
    }
    taskEXIT_CRITICAL();
    return changed;
}

void hhkb_rt_mask_snapshot(hhkb_rt_mask_t *mask) {
    taskENTER_CRITICAL();
    *mask = s_rt_mask;
    taskEXIT_CRITICAL();
}

bool hhkb_rt_mask_take_storage_event(void) {
    taskENTER_CRITICAL();
    bool event = s_rt_mask_storage_event;
    s_rt_mask_storage_event = false;
    taskEXIT_CRITICAL();
    return event;
}

bool hhkb_rt_mask_storage_event_pending(void) {
    taskENTER_CRITICAL();
    bool event = s_rt_mask_storage_event;
    taskEXIT_CRITICAL();
    return event;
}

static void scan_cfgs_locked(rt_cfg_t *rt, rt_cfg_t *classic) {
    *rt = s_rt_cfg;
    *classic = s_rt_cfg;
    classic->rt_enabled = false;
    classic->release_pm = s_classic_release_pm;
    if (!rt->rt_enabled)
        rt->release_pm = s_classic_release_pm;
    else if (!s_custom_calibration) {
        if (rt->press_pm < 100)
            rt->press_pm = 100;
        if (rt->release_pm < 100)
            rt->release_pm = 100;
    }
}

void hhkb_get_scan_cfgs(rt_cfg_t *rt, rt_cfg_t *classic) {
    taskENTER_CRITICAL();
    scan_cfgs_locked(rt, classic);
    taskEXIT_CRITICAL();
}

bool hhkb_rt_key_get(unsigned index, bool *value) {
    if (index >= HHKB_RT_MASK_BITS || !value)
        return false;
    taskENTER_CRITICAL();
    *value = hhkb_rt_mask_get(&s_rt_mask, index);
    taskEXIT_CRITICAL();
    return true;
}

hhkb_rt_mask_result_t hhkb_rt_key_set(unsigned index, unsigned value) {
    if (index >= HHKB_RT_MASK_BITS || value > 1)
        return HHKB_RT_MASK_INVALID;
    taskENTER_CRITICAL();
    hhkb_rt_mask_result_t result = HHKB_RT_MASK_UNCHANGED;
    if (hhkb_rt_mask_get(&s_rt_mask, index) != (value != 0)) {
        (void)hhkb_rt_mask_set(&s_rt_mask, index, value);
        ++s_rt_mask_revision;
        s_rt_mask_storage_event = true;
        result = HHKB_RT_MASK_CHANGED;
    }
    taskEXIT_CRITICAL();
    return result;
}

void hhkb_get_scan_snapshot(hhkb_scan_snapshot_t *snapshot) {
    taskENTER_CRITICAL();
    scan_cfgs_locked(&snapshot->rt, &snapshot->classic);
    snapshot->mask = s_rt_mask;
    snapshot->revision = s_rt_mask_revision;
    taskEXIT_CRITICAL();
}
#endif

#ifndef EC_SETTINGS_MASK_HOST_TEST
uint16_t hhkb_get_cal_baseline(uint8_t col, uint8_t row) {
    return s_cal_baseline[col][row];
}
uint16_t hhkb_get_cal_peak(uint8_t col, uint8_t row) {
    return s_cal_peak[col][row];
}
void hhkb_cal_accumulate_baseline(uint8_t col, uint8_t row, uint16_t val) {
    if (s_cal_settle_scans)
        return; // settle scans are discarded, not counted
    // A resolved key keeps its window mean; later scans must not touch it.
    if (s_cal_press_start_peak[col][row] == CAL_STATE_DONE)
        return;
    s_capture_base[col][row] += val;
    if (s_cal_baseline_samples > CAL_BASELINE_SAMPLES / 2)
        s_capture_first8[col][row] += val;
    if (s_cal_baseline_samples == CAL_BASELINE_SAMPLES) {
        s_capture_min[col][row] = s_capture_max[col][row] = val;
    } else {
        if (val < s_capture_min[col][row])
            s_capture_min[col][row] = val;
        if (val > s_capture_max[col][row])
            s_capture_max[col][row] = val;
    }
}
void hhkb_cal_record_peak(uint8_t col, uint8_t row, uint16_t val) {
    // No usable baseline: the key was rejected at capture and must not count
    // as calibrated (aroum/dmk#18).
    if (s_capture_base[col][row] == CAL_BASE_REJECTED)
        return;
    if (val > s_capture_peak[col][row])
        s_capture_peak[col][row] = val;

    // Drift alone must not read as a press: the calibration press gate is a
    // quarter of the typical Topre travel, the release gate an eighth. This
    // drives the down mask and the progress log only; finish() is the data
    // guard (aroum/dmk#18). RT_MIN_RANGE keeps its role everywhere else.
    uint16_t press_thresh = s_capture_base[col][row] + TOPRE_TYPICAL_TRAVEL_COUNTS / 4;
    uint16_t release_thresh = s_capture_base[col][row] + TOPRE_TYPICAL_TRAVEL_COUNTS / 8;
    uint8_t k_idx = col * MATRIX_ROWS + row;
    bool is_down = (s_cal_down_mask[k_idx / 32] & (1U << (k_idx % 32))) != 0;

    if (!is_down && val >= press_thresh) {
        // Transition: key pressed down
        s_cal_down_mask[k_idx / 32] |= (1U << (k_idx % 32));

        s_cal_press_start_peak[col][row] = s_capture_peak[col][row];

        bool newly_calibrated = !(s_calibrated_mask[k_idx / 32] & (1U << (k_idx % 32)));
        s_calibrated_mask[k_idx / 32] |= 1U << (k_idx % 32);
        if (newly_calibrated && hhkb_get_debug_flag(DEBUG_FLAG_CAL)) {
            cal_log_push(CAL_LOG_KEY, row, col, calibrated_key_count(), s_capture_peak[col][row],
                         s_capture_base[col][row]);
        }
    } else if (is_down && val < release_thresh) {
        // Transition: key released
        s_cal_down_mask[k_idx / 32] &= ~(1U << (k_idx % 32));

        uint16_t old_peak = s_cal_press_start_peak[col][row];
        uint16_t new_peak = s_capture_peak[col][row];
        if (old_peak > press_thresh && new_peak > old_peak + 20 && hhkb_get_debug_flag(DEBUG_FLAG_CAL)) {
            cal_log_push(CAL_LOG_PEAK, row, col, 0, old_peak, new_peak);
        }
    }
}
bool hhkb_cal_is_capturing_baseline(void) {
    return s_calibration_mode && s_capture_baseline;
}

// The sampled level is a function of the scan interval, so a scan-period change
// invalidates the running window (aroum/dmk#18): discard the settle window and
// re-measure in the new regime.
void hhkb_cal_note_scan_period_change(void) {
    if (!s_capture_baseline)
        return;
    memset(s_capture_base, 0, sizeof(s_capture_base));
    memset(s_capture_first8, 0, sizeof(s_capture_first8));
    memset(s_cal_press_start_peak, 0, sizeof(s_cal_press_start_peak));
    s_cal_baseline_samples = CAL_BASELINE_SAMPLES;
    s_cal_settle_scans = CAL_SETTLE_SCANS;
    s_cal_windows = 0;
}

void hhkb_cal_decrement_samples(void) {
    if (s_cal_settle_scans) {
        --s_cal_settle_scans;
        return;
    }
    if (--s_cal_baseline_samples)
        return;

    // The window is complete: gate every key still being measured
    // (aroum/dmk#18). A stable key freezes this window's mean and stops
    // accumulating; only unstable keys are re-measured, so one noisy cell
    // cannot discard the captured data of its neighbours.
    bool retry = false;
    for (uint8_t c = 0; c < MATRIX_COLS; c++) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            if (keyboard_get_flat_key_index(r, c) < 0)
                continue;
            if (s_cal_press_start_peak[c][r] == CAL_STATE_DONE)
                continue;
            uint16_t sum = s_capture_base[c][r];
            uint16_t first = s_capture_first8[c][r];
            uint16_t first_mean = (uint16_t)(first / (CAL_BASELINE_SAMPLES / 2));
            uint16_t last_mean = (uint16_t)((sum - first) / (CAL_BASELINE_SAMPLES / 2));
            uint16_t drift = last_mean >= first_mean ? last_mean - first_mean : first_mean - last_mean;
            uint16_t allow = (uint16_t)((sum / CAL_BASELINE_SAMPLES) / CAL_DRIFT_MEAN_DIV);
            if (allow < CAL_DRIFT_ABS)
                allow = CAL_DRIFT_ABS;
            if (drift <= allow && s_capture_max[c][r] - s_capture_min[c][r] <= CAL_SPREAD_MAX) {
                uint16_t mean = (uint16_t)(sum / CAL_BASELINE_SAMPLES);
                s_capture_base[c][r] = mean;
                s_capture_peak[c][r] = mean;
                s_cal_press_start_peak[c][r] = CAL_STATE_DONE;
                continue;
            }
            uint16_t fails = (uint16_t)(s_cal_press_start_peak[c][r] + 1);
            s_cal_press_start_peak[c][r] = fails;
            if (fails >= CAL_UNSTABLE_LIMIT) {
                // Unstable in several windows: keep the saved range and reject.
                s_capture_base[c][r] = CAL_BASE_REJECTED;
                s_capture_peak[c][r] = 0;
                s_cal_press_start_peak[c][r] = CAL_STATE_DONE;
                s_cal_unstable = true;
            } else {
                // One bad window is not a verdict: re-measure just this key in
                // a fresh window.
                s_capture_base[c][r] = 0;
                s_capture_first8[c][r] = 0;
                retry = true;
            }
        }
    }
    if (retry && (unsigned)(s_cal_windows + 1) < CAL_MAX_CAPTURE_SCANS / CAL_BASELINE_SAMPLES) {
        // Retry window for the flagged keys, up to CAL_MAX_CAPTURE_SCANS
        // counted scans. No settle scans here: only start and a scan-period
        // change carry a settle transient.
        ++s_cal_windows;
        s_cal_baseline_samples = CAL_BASELINE_SAMPLES;
        return;
    }
    // No retry window left: a key still pending never produced a stable window
    // and cannot be trusted. (With CAL_UNSTABLE_LIMIT below the window budget
    // this exit is unreachable; it keeps the capture total for other tunings.)
    for (uint8_t c = 0; c < MATRIX_COLS; c++) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            if (keyboard_get_flat_key_index(r, c) < 0)
                continue;
            if (s_cal_press_start_peak[c][r] == CAL_STATE_DONE)
                continue;
            s_capture_base[c][r] = CAL_BASE_REJECTED;
            s_capture_peak[c][r] = 0;
            s_cal_press_start_peak[c][r] = CAL_STATE_DONE;
            s_cal_unstable = true;
        }
    }
    s_capture_baseline = false;
    if (hhkb_get_debug_flag(DEBUG_FLAG_CAL)) {
        cal_log_push(CAL_LOG_BASELINE, 0, 0, 0, 0, 0);
    }
}
rt_key_t *hhkb_get_rt_key(uint8_t col, uint8_t row) {
    return &s_rt_keys[col][row];
}

uint8_t hhkb_get_effective_scan_rate(void) {
    return hhkb_get_scan_rate();
}
#endif
