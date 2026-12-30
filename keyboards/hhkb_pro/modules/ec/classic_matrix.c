#include "analog_snapshot.h"
#include "classic_matrix.h"
#ifdef DMK_ANALOG_GAMEPAD
#include "analog_gamepad.h"
#endif
#ifdef DMK_ANALOG_MIDI
#include "analog_midi_runtime.h"
#endif
#include "deep_repeat.h"
#include "ec_curve.h"
#include "ec_settings.h"
#include "layers.h"
#include "rapid_trigger.h"
#include "scan_cache.h"
#if HHKB_RT_KEYMASK
#include "scan_transition.h"
static hhkb_scan_transition_t s_scan_transition[MATRIX_COLS][MATRIX_ROWS];
#endif
#ifdef HHKB_HYBRID
#include "hybrid.h"
#endif
#include "FreeRTOS.h"
#include "stall_diag.h"
#include "stm32l0xx.h"
#include "stm32l0xx_ll_adc.h"
#include "task.h"

static inline void delay_us_nop(uint32_t us) {
    for (volatile uint32_t i = 0; i < us * 6; i++) {
        __NOP();
    }
}

static inline void scan_wait_since(uint16_t start, uint16_t us) {
    uint16_t ticks = us * HHKB_SCAN_TIMER_TICKS_PER_US;
    while ((uint16_t)(TIM2->CNT - start) < ticks) {
    }
}
static inline void scan_delay_us(uint16_t us) {
    scan_wait_since((uint16_t)TIM2->CNT, us);
}

static bool s_oversampling_applied = false;

static inline bool adc_prepare_sample(void) {
    uint32_t timeout = 5000;
    while ((ADC1->CR & ADC_CR_ADSTP) && --timeout)
        ;
    if (!timeout)
        return false;
    return true;
}

static inline bool adc_start_sample(void) {
    if (!adc_prepare_sample())
        return false;
    ADC1->ISR = ADC_ISR_EOC; // Discard completion left by a previously timed-out sample.
    ADC1->CR |= ADC_CR_ADSTART;
    return true;
}

static inline uint16_t adc_finish_sample(void) {
    uint32_t timeout = 5000;
    while (!(ADC1->ISR & ADC_ISR_EOC) && --timeout)
        ;
    if (!timeout) {
#if HHKB_STALL_DIAG
        g_stall.adc_timeouts++;
#endif
        return UINT16_MAX;
    }
    return (uint16_t)(ADC1->DR & 0x0FFF);
}

#if HHKB_SCAN_PHASE_DIAG
/* Delay sweep (dev builds only): the wired discharge window and row
 * settle become runtime-settable so one image can measure the analog
 * floor and the raw-time sensitivity without a reflash per point. VIA
 * ids 68 and 69, in microseconds. Defaults match the shipping path. */
volatile uint8_t g_dbg_discharge_us = 4;
volatile uint8_t g_dbg_settle_us = 3;
/* When set, the per-key logic is skipped inside the discharge window and
 * every cell is classified after acquisition instead: a crude two-pass
 * prototype that also lets the sweep probe a discharge SHORTER than the
 * processing time, which the one-pass loop cannot. Reuses s_cal_samples
 * as the raw buffer (idle outside calibration), so it costs no RAM. */
volatile uint8_t g_dbg_defer = 0;
#endif

static hhkb_scan_cache_t s_scan_cache;
#if HHKB_RT_KEYMASK
/* Steady-state gate: when every cache cell is rebuilt, no key is in a mode
 * transition and the mode inputs (mask revision, RT enables) are unchanged,
 * the per-key work collapses to threshold compare + lockout. Any input
 * change forces full scans until one completes with stable inputs. */
static bool s_mode_dirty = true;
static uint8_t s_waiting_count;
static uint32_t s_steady_mask_rev;
static bool s_steady_rt_en, s_steady_classic_rt_en;
#endif
#ifdef HHKB_SCAN_DIAGNOSTICS
// Cache health for the [STK] diag line: cur=60 steady means the cached
// fast path serves every cell; a cursor that stays low or loops means the
// per-scan snapshot keeps invalidating and keys run the uncached path.
void hhkb_get_scan_cache_diag(uint8_t *cursor, uint8_t *flags) {
    if (cursor)
        *cursor = s_scan_cache.rebuild_cursor;
    if (flags)
        *flags = (uint8_t)((s_scan_cache.valid ? 1U : 0U) | (s_scan_cache.fast_active ? 2U : 0U));
}
// Per-phase scan time, accumulated in TIM2 ticks across scans: previous-key
// processing (overlapped with discharge), the remaining discharge wait, and
// the IRQ-masked strobe/settle/ADC window. Read-and-reset by the USB task.
static volatile uint32_t s_ph_proc, s_ph_wait, s_ph_masked, s_ph_scans;
static volatile uint32_t s_ph_pre, s_ph_upd;
void hhkb_get_scan_phase_diag(uint32_t *proc_us, uint32_t *wait_us, uint32_t *masked_us, uint32_t *scans) {
    uint32_t p = s_ph_proc, w = s_ph_wait, m = s_ph_masked, n = s_ph_scans;
    s_ph_proc = 0;
    s_ph_wait = 0;
    s_ph_masked = 0;
    s_ph_scans = 0;
    if (!n)
        n = 1;
    if (proc_us)
        *proc_us = p / (4U * n);
    if (wait_us)
        *wait_us = w / (4U * n);
    if (masked_us)
        *masked_us = m / (4U * n);
    if (scans)
        *scans = n;
}
void hhkb_get_scan_phase_detail(uint32_t *pre_us, uint32_t *upd_us, uint32_t scans) {
    uint32_t a = s_ph_pre, b = s_ph_upd;
    s_ph_pre = 0;
    s_ph_upd = 0;
    if (!scans)
        scans = 1;
    if (pre_us)
        *pre_us = a / (4U * scans);
    if (upd_us)
        *upd_us = b / (4U * scans);
}
#endif
#if HHKB_RT_DEADBAND
static rt_noise_t s_rt_noise[HHKB_RT_KEY_COUNT];
void hhkb_get_noise_diag(uint8_t slot, uint8_t *col, uint8_t *row, uint16_t *noise, uint16_t *db, uint16_t *press,
                         uint16_t *release) {
    static const uint8_t positions[HHKB_RT_KEY_COUNT][2] = {
#define RT_POSITION(c, r, s) [s] = {c, r},
        HHKB_RT_KEYS(RT_POSITION)
#undef RT_POSITION
    };
    if (slot >= HHKB_RT_KEY_COUNT)
        slot = 0;
    rt_noise_t sample = {0};
    taskENTER_CRITICAL();
    /* A single aligned halfword is atomic even if this task preempted the
       matrix task midway through the estimator update. */
    sample.n_q8 = *(volatile uint16_t *)&s_rt_noise[slot].n_q8;
    taskEXIT_CRITICAL();
    rt_cfg_t rt, classic;
    hhkb_get_scan_cfgs(&rt, &classic);
    *col = positions[slot][0];
    *row = positions[slot][1];
    *noise = sample.n_q8;
    *db = rt_noise_db_pm(&sample);
    *press = rt.press_pm;
    *release = rt.release_pm;
#if HHKB_RT_DEADBAND == 1
    if (*press < *db)
        *press = *db;
    if (*release < *db)
        *release = *db;
#endif
}
#endif
static uint16_t repeat_press, repeat_release;
static bool repeat_at_bottom;
// Reused by the single matrix task; no extra stack pressure.
static uint16_t s_cal_samples[MATRIX_COLS][MATRIX_ROWS];
#if HHKB_TWO_PASS_SCAN
/* Acquisition buffer for the two-pass scan, 120 B in SRAM. Separate from
 * s_cal_samples, which calibration owns for the whole capture window. */
static uint16_t s_scan_raw[MATRIX_COLS][MATRIX_ROWS];
#endif
typedef struct {
    uint16_t raw, travel;
    uint8_t col, row;
    bool valid, pressed;
} scan_pending_t;

// Keep repeat processing out of the SRAM acquisition loop.
static __attribute__((noinline)) void scan_repeat_depth(const scan_pending_t *pending, const rt_key_t *key,
                                                        const rt_scan_cfg_t *scan) {
    uint16_t travel =
        repeat_press && pending->pressed && pending->raw != UINT16_MAX ? rt_scan_normalize(key, pending->raw, scan) : 0;
    uint8_t depth = 0;
    if (travel) {
        bool deep = travel >= repeat_press;
        if (repeat_at_bottom) {
            // Fixed-point travel can round down at the calibrated peak.
            uint16_t peak = s_cal_peak[pending->col][pending->row];
            if (peak < key->base + RT_MIN_RANGE)
                peak = key->base + RT_DEFAULT_RANGE;
            deep = pending->raw >= peak;
        }
        depth = deep ? 2 : travel >= repeat_release;
    }
    hhkb_repeat_depth[pending->row][pending->col] = depth;
}

// Normalize once while C57 discharges, with IRQs enabled.
static inline __attribute__((always_inline)) void scan_prepare_pending(scan_pending_t *pending,
                                                                       const rt_scan_cfg_t *scan, bool debug) {
    if (pending->valid && pending->raw != UINT16_MAX && debug)
        pending->travel = rt_scan_normalize(&s_rt_keys[pending->col][pending->row], pending->raw, scan);
}

// Process the preceding key while C57 discharges. Steady scans use the RAM
// fast path in hhkb_matrix_scan_raw; this general path runs only on mode
// transitions, cache rebuilds, debug streaming and the end-of-scan flush, so
// it lives in flash (NVM-stall exposure limited to those rare scans).
// Logging and calibration callbacks must stay outside the acquisition IRQ mask.
#if HHKB_RT_DEADBAND
static __attribute__((noinline, section(".RamFunc"), optimize("O2")))
#else
static __attribute__((noinline, optimize("O2")))
#endif
bool scan_process_pending(scan_pending_t *pending, const rt_scan_cfg_t *scan,
#if HHKB_RT_KEYMASK
                          const rt_scan_cfg_t *classic, const hhkb_rt_mask_t *mask,
#endif
                          matrix_row_t matrix[], uint8_t lock_n) {
    if (!pending->valid)
        return false;
#if HHKB_SCAN_PHASE_DIAG
    uint16_t d_in = (uint16_t)TIM2->CNT;
#endif
    rt_key_t *key = &s_rt_keys[pending->col][pending->row];
    matrix_row_t previous = matrix[pending->row];
#if HHKB_RT_KEYMASK
    bool cache_valid = hhkb_scan_cache_entry_valid(&s_scan_cache, pending->col, pending->row);
    bool member = cache_valid ? s_scan_cache.key[pending->col][pending->row].rt_member
                              : hhkb_rt_mask_member(mask, pending->col, pending->row);
    bool mode = member && scan->cfg.rt_enabled;
    hhkb_scan_transition_t *tr = &s_scan_transition[pending->col][pending->row];
    bool tr_was_waiting = tr->waiting;
    bool tr_hold =
        hhkb_scan_transition(tr, key, &s_scan_cache.key[pending->col][pending->row], scan, mode, pending->raw);
    if (tr->waiting != tr_was_waiting)
        s_waiting_count = (uint8_t)(s_waiting_count + (tr->waiting ? 1 : -1));
    if (tr_hold) {
        pending->pressed = (previous & (1U << pending->col)) != 0;
        if (!tr->waiting) {
            matrix[pending->row] &= ~(1U << pending->col);
            pending->pressed = false;
        }
        if (pending->pressed || hhkb_repeat_depth[pending->row][pending->col])
            scan_repeat_depth(pending, key, scan);
        return previous != matrix[pending->row];
    }
    scan = hhkb_rt_select_cfg(member, scan, classic);
#if HHKB_SCAN_PHASE_DIAG
    uint16_t d_mid = (uint16_t)TIM2->CNT;
    s_ph_pre += (uint16_t)(d_mid - d_in);
#endif
#if HHKB_RT_DEADBAND
    uint8_t slot = hhkb_rt_slot1_of(pending->col, pending->row);
    if (slot && member && !scan->cfg.rt_enabled && pending->raw != UINT16_MAX)
        s_rt_noise[slot - 1].hist = 0;
#endif
#endif
    if (pending->raw == UINT16_MAX) {
        hhkb_repeat_depth[pending->row][pending->col] = 0;
        // Timeout: reported bit and lockout state stay as they were.
        pending->pressed = key->down;
        return false;
    } else if (!hhkb_scan_cache_entry_valid(&s_scan_cache, pending->col, pending->row)) {
        // This cell's thresholds are not rebuilt for the current cfg yet: take
        // the uncached reference path, which the cache reproduces bit-for-bit.
        // Classic mode must keep last_raw current for the ext restore on a
        // later RT enable; the cached RT path never writes the cache, so the
        // RT fallback does not either.
        uint16_t travel;
#if HHKB_RT_DEADBAND
        if (scan->cfg.rt_enabled)
            pending->pressed =
                rt_update_scan_sample_db(key, &s_rt_noise[slot ? slot - 1 : 0], scan, pending->raw, &travel, false);
        else
#endif
            pending->pressed = rt_update_scan_sample(key, scan, pending->raw, &travel);
        if (!scan->cfg.rt_enabled)
            s_scan_cache.key[pending->col][pending->row].last_raw = pending->raw;
    } else if (scan->cfg.rt_enabled) {
#if HHKB_RT_DEADBAND
        rt_raw_cache_t *raw_cache = &s_scan_cache.key[pending->col][pending->row];
        rt_noise_t *noise = &s_rt_noise[slot ? slot - 1 : 0];
        if (pending->raw < raw_cache->release_raw) {
            noise->hist = 0;
            key->down = key->latched = false;
            key->ext = 0;
            pending->pressed = false;
        } else
            pending->pressed = rt_update_scan_sample_db(key, noise, scan, pending->raw, NULL, true);
#else
        pending->pressed =
            rt_update_scan_cached(key, &s_scan_cache.key[pending->col][pending->row], scan, pending->raw, NULL);
#endif
    } else {
        pending->pressed = rt_update_raw_cached(key, &s_scan_cache.key[pending->col][pending->row], pending->raw);
    }
    // The lockout can hide a short press from the matrix, so test the depth itself.
    if (pending->pressed || hhkb_repeat_depth[pending->row][pending->col])
        scan_repeat_depth(pending, key, scan);
    // pending->pressed stays pre-lockout for the debug feed.
#if HHKB_SCAN_PHASE_DIAG
    s_ph_upd += (uint16_t)((uint16_t)TIM2->CNT - d_mid);
#endif
    matrix_row_t bit = 1U << pending->col;
    if (rt_lockout(key, pending->pressed, (previous & bit) != 0, lock_n))
        matrix[pending->row] |= bit;
    else
        matrix[pending->row] &= ~bit;
    return previous != matrix[pending->row];
}

static inline __attribute__((always_inline)) void
scan_report_pending(const scan_pending_t *pending, bool capture, bool calibrating, bool debug, bool *capture_failed) {
    if (!pending->valid)
        return;
    if (pending->raw == UINT16_MAX) {
        if (capture)
            *capture_failed = true;
        return;
    }
    if (calibrating) {
        if (capture)
            hhkb_cal_accumulate_baseline(pending->col, pending->row, pending->raw);
        else
            hhkb_cal_record_peak(pending->col, pending->row, pending->raw);
    }
    if (__builtin_expect(debug, 0))
        hhkb_debug_feed_sample(pending->col, pending->row, pending->raw, pending->travel, pending->pressed);
}

void hhkb_matrix_hardware_init(void) {
    // Enable GPIO clocks
    RCC->IOPENR |= RCC_IOPENR_GPIOAEN | RCC_IOPENR_GPIOBEN | RCC_IOPENR_GPIOCEN | RCC_IOPENR_GPIODEN;

    // Row drive pins (B0, B1, B2, B10) & Demux pins (B12, B13, B14, B15) as Push-Pull Output
    GPIOB->MODER &= ~((3U << (0 * 2)) | (3U << (1 * 2)) | (3U << (2 * 2)) | (3U << (10 * 2)) |
                      ((HHKB_ROW_MASK & 0x800U) ? (3U << 22) : 0U) | (3U << (12 * 2)) | (3U << (13 * 2)) |
                      (3U << (14 * 2)) | (3U << (15 * 2)));
    GPIOB->MODER |= ((1U << (0 * 2)) | (1U << (1 * 2)) | (1U << (2 * 2)) | (1U << (10 * 2)) |
                     ((HHKB_ROW_MASK & 0x800U) ? (1U << 22) : 0U) | (1U << (12 * 2)) | (1U << (13 * 2)) |
                     (1U << (14 * 2)) | (1U << (15 * 2)));
    GPIOB->OSPEEDR |= ((3U << (0 * 2)) | (3U << (1 * 2)) | (3U << (2 * 2)) | (3U << (10 * 2)) |
                       ((HHKB_ROW_MASK & 0x800U) ? (3U << 22) : 0U) | (3U << (12 * 2)) | (3U << (13 * 2)) |
                       (3U << (14 * 2)) | (3U << (15 * 2)));

    // Row drive pins idle HIGH (unselected)
    GPIOB->BSRR = HHKB_ROW_MASK;

    // Analog control: PC6, PC7, PC8 and sensor board power PC14 as Push-Pull Output
    GPIOC->MODER &= ~((3U << (6 * 2)) | (3U << (7 * 2)) | (3U << (8 * 2)) | (3U << (14 * 2)));
    GPIOC->MODER |= ((1U << (6 * 2)) | (1U << (7 * 2)) | (1U << (8 * 2)) | (1U << (14 * 2)));
    GPIOC->OSPEEDR |= ((3U << (6 * 2)) | (3U << (7 * 2)) | (3U << (8 * 2)) | (3U << (14 * 2)));
    GPIOC->BRR = (1U << 6) | (1U << 7) | (1U << 8);
    GPIOC->BSRR = (1U << 14); // Enable power for sensor board

    // ADC input: PA1 (IN1) as Analog
    GPIOA->MODER |= (3U << (1 * 2));

    // Enable ADC clock
    RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
    RCC->APB2RSTR |= RCC_APB2RSTR_ADC1RST;
    RCC->APB2RSTR &= ~RCC_APB2RSTR_ADC1RST;

    ADC1->CR |= ADC_CR_ADVREGEN;
    delay_us_nop(2000); // Restore conservative ADC regulator startup delay

    // Calibrate ADC
    ADC1->CR |= ADC_CR_ADCAL;
    uint32_t cal_timeout = 100000;
    while ((ADC1->CR & ADC_CR_ADCAL) && --cal_timeout)
        ;

    ADC1->CFGR1 = 0;
    ADC1->CFGR2 = LL_ADC_CLOCK_SYNC_PCLK_DIV2;
    ADC1->CHSELR = ADC_CHSELR_CHSEL1;
    ADC1->SMPR = 0; // 1.5 ADC clock cycles

    // Enable ADC
    ADC1->ISR = ADC_ISR_ADRDY;
    ADC1->CR |= ADC_CR_ADEN;
    uint32_t rdy_timeout = 100000;
    while (!(ADC1->ISR & ADC_ISR_ADRDY) && --rdy_timeout)
        ;

    // Initialize calibration, thresholds and rapid-trigger state before scanning.
    hhkb_calibration_load();
    ec_curve_rebuild();
}

// Keep peripheral power sequencing out of the scarce scanner SRAM section.
__attribute__((noinline)) static void scan_adc_prepare(bool adc_autoff) {
    bool requested = hhkb_get_oversampling();
    bool oversampling = requested && hhkb_get_effective_scan_rate() != 4;
    if (oversampling != s_oversampling_applied) {
        while (ADC1->CR & ADC_CR_ADSTART)
            ;
        ADC1->CR |= ADC_CR_ADDIS;
        while (ADC1->CR & ADC_CR_ADEN)
            ;
        if (oversampling)
            ADC1->CFGR2 |= ADC_CFGR2_OVSE | LL_ADC_OVS_RATIO_4 | LL_ADC_OVS_SHIFT_RIGHT_2;
        else
            ADC1->CFGR2 &= ~ADC_CFGR2_OVSE;
        if (!adc_autoff) {
            ADC1->ISR = ADC_ISR_ADRDY;
            ADC1->CR |= ADC_CR_ADEN;
            while (!(ADC1->ISR & ADC_ISR_ADRDY)) {
            }
        }
        s_oversampling_applied = oversampling;
    }

    if (!adc_autoff && !(ADC1->CR & ADC_CR_ADEN)) {
        while (ADC1->CR & ADC_CR_ADDIS) {
        }
        ADC1->ISR = ADC_ISR_ADRDY;
        ADC1->CR |= ADC_CR_ADEN;
        while (!(ADC1->ISR & ADC_ISR_ADRDY)) {
        }
    }
}

__attribute__((noinline)) static void scan_adc_idle(void) {
#ifdef HHKB_HYBRID
    if (hhkb_hybrid_on_battery()) {
        while (ADC1->CR & ADC_CR_ADSTART) {
        }
        ADC1->CR |= ADC_CR_ADDIS;
        while (ADC1->CR & ADC_CR_ADEN) {
        }
    }
#endif
}

// Pass-level config prep is not on the microsecond-critical acquisition path
// and every callee lives in flash; keep it out of the scarce scanner SRAM
// section (same rationale as scan_adc_prepare). It must stay out of line:
// inlined into hhkb_matrix_scan_raw, GCC clones the block per scan-gate path.
__attribute__((noinline)) static void scan_prepare_pass(rt_scan_cfg_t *prepared,
#if HHKB_RT_KEYMASK
                                                        rt_scan_cfg_t *classic_prepared, const rt_cfg_t *classic_cfg,
                                                        const hhkb_scan_snapshot_t *snapshot,
#endif
                                                        const rt_cfg_t *scan_cfg, const uint16_t *curve,
                                                        uint8_t *lock_rate_out, uint8_t *lock_n_out) {
    rt_prepare_scan(prepared, scan_cfg, curve);
#if HHKB_RT_KEYMASK
    rt_prepare_scan(classic_prepared, classic_cfg, curve);
    hhkb_scan_cache_prepare(&s_scan_cache, s_rt_keys, prepared, classic_prepared, &snapshot->mask, snapshot->revision,
                            rt_range_revision, ec_curve_revision);
#else
    hhkb_scan_cache_prepare(&s_scan_cache, s_rt_keys, prepared, rt_range_revision, ec_curve_revision);
#endif
    // Chatter lockout in scans, by effective scan rate (4 = 1000 Hz).
    static const uint8_t lock_scans[7] = {1, 1, 3, 5, 15, 2, 1};
    uint8_t lock_rate = hhkb_get_effective_scan_rate();
    *lock_rate_out = lock_rate;
    *lock_n_out = lock_scans[lock_rate > 6 ? 6 : lock_rate];
}

// Calibration reporting walks every key after the pass and calls flash
// calibration storage; keep this cold tail out of the scarce scanner SRAM
// section as well.
__attribute__((noinline)) static void scan_cal_report(bool capture, bool is_calibrating, bool *capture_failed) {
    if (is_calibrating) {
        for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
            for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
                if (keyboard_get_flat_key_index(row, col) < 0)
                    continue;
                scan_pending_t sample = {.raw = s_cal_samples[col][row], .col = col, .row = row, .valid = true};
                scan_report_pending(&sample, capture, true, false, capture_failed);
            }
        }
    }
    if (capture) {
        // A missing sample must not bias the 16-frame baseline average.
        if (*capture_failed)
            hhkb_calibration_start();
        else
            hhkb_cal_decrement_samples();
    }
}

#ifdef DMK_ANALOG_MIDI
// Process depth after acquisition, with interrupts enabled.
static void publish_midi_depth(const rt_scan_cfg_t *scan) {
    uint32_t tick = xTaskGetTickCount();
    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
        for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
            int16_t index = keyboard_get_flat_key_index(row, col);
            uint16_t raw = s_cal_samples[col][row];
            if (index < 0 || raw == UINT16_MAX)
                continue;
            uint16_t depth = rt_scan_normalize(&s_rt_keys[col][row], raw, scan);
            analog_midi_sample((uint8_t)index, depth, tick);
        }
    }
    analog_midi_end_scan();
}
#endif

#ifdef DMK_ANALOG_GAMEPAD
__attribute__((noinline)) static void publish_gamepad_depth(const rt_scan_cfg_t *scan, bool is_calibrating) {
    for (uint8_t i = 0; i < analog_gamepad_count(); ++i) {
        uint8_t row, col;
        analog_gamepad_position(i, &row, &col);
        uint16_t raw = s_cal_samples[col][row];
        if (is_calibrating)
            analog_gamepad_sample(i, 0);
        else if (raw != UINT16_MAX)
            analog_gamepad_sample(i, rt_scan_normalize(&s_rt_keys[col][row], raw, scan));
    }
}
#endif

// Only a requested diagnostic snapshot uses this Flash-resident conversion pass.
__attribute__((noinline)) static void publish_scan_snapshot(const rt_scan_cfg_t *prepared) {
    for (uint8_t col = 0; col < MATRIX_COLS; ++col) {
        for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
            uint16_t raw = s_cal_samples[col][row];
            const rt_key_t *key = &s_rt_keys[col][row];
            uint16_t travel = raw == UINT16_MAX ? 0 : rt_scan_normalize(key, raw, prepared);
            analog_snapshot_data[row * MATRIX_COLS + col] = analog_snapshot_value(travel, key->down);
        }
    }
    analog_snapshot_publish();
}

__attribute__((section(".RamFunc"), optimize("O2"))) bool hhkb_matrix_scan_raw(matrix_row_t current_matrix[],
                                                                                 bool adc_autoff) {
#if HHKB_RT_KEYMASK
    hhkb_scan_snapshot_t snapshot;
    hhkb_get_scan_snapshot(&snapshot);
#endif
#ifdef HHKB_HYBRID
    // Stock scan wrapper reasserts sensor power and keeps PD2 LOW.
    GPIOC->BSRR = 1U << 14;
    GPIOD->BRR = 1U << 2;
#endif
    // The periodic scanner and Hybrid wake probes both start TIM2 first.
    configASSERT((RCC->APB1ENR & RCC_APB1ENR_TIM2EN) && (TIM2->CR1 & TIM_CR1_CEN));
    hhkb_record_matrix_scan();
    scan_adc_prepare(adc_autoff);

    bool changed = false;
    uint16_t row_settle_us = adc_autoff ? 25 : 3;
    // These two tables are read on every cell by a .RamFunc scanner, so they
    // must live in SRAM too: a section attribute covers code only, and
    // `static const` otherwise lands in flash .rodata, which stalls exactly
    // like flash code does while the data EEPROM is being programmed. The
    // linker's .data output collects .RamFunc* and copies it at startup.
    static const uint16_t row_pins[MATRIX_ROWS] __attribute__((section(".RamFunc.scan_tables"))) = HHKB_ROW_BITS;
    static const uint32_t col_mux_bsrr[MATRIX_COLS] __attribute__((section(".RamFunc.scan_tables"))) = {
        0x70000000, 0x60001000, 0x50002000, 0x40003000, 0x30004000, 0x20005000, 0x10006000, 0x7000,
        0x70000000, 0x60001000, 0x50002000, 0x40003000, 0x30004000, 0x20005000, 0x10006000};

    // If a calibration peak-phase scan kept the OpAmp on across the skipped
    // period, turn it off for ~130 us here so R0 C0 sees the same turn-on
    // settle as in normal 1 kHz scans.
    static bool s_opamp_kept_on = false;
    if (s_opamp_kept_on) {
        GPIOC->BRR = (1U << 7) | (1U << 8);
        scan_delay_us(130);
        s_opamp_kept_on = false;
    }

    GPIOB->BSRR = HHKB_ROW_MASK; // Deselect all rows
    GPIOC->BSRR = (1U << 7);     // Enable OpAmp

    GPIOC->BSRR = (1U << 6);
    GPIOB->BRR = (1U << 15);

    bool capture = hhkb_cal_is_capturing_baseline();
    bool capture_failed = false;
    bool is_calibrating = hhkb_is_calibrating();
    bool analog_snapshot = analog_snapshot_begin();
#ifdef DMK_ANALOG_MIDI
    bool buffer_samples = true;
#else
    bool buffer_samples = is_calibrating || analog_snapshot;
#endif
#ifdef DMK_ANALOG_GAMEPAD
    bool gamepad_active = analog_gamepad_count() != 0;
    buffer_samples |= gamepad_active;
#endif
#if HHKB_RT_KEYMASK
    rt_cfg_t scan_cfg = snapshot.rt, classic_cfg = snapshot.classic;
#else
    rt_cfg_t scan_cfg = hhkb_get_scan_cfg();
#endif
    const uint16_t *curve = ec_curve_lut;
#if HHKB_RT_DEADBAND
    static uint32_t noise_curve_revision, noise_range_revision;
    if (noise_curve_revision != ec_curve_revision || noise_range_revision != rt_range_revision) {
        noise_curve_revision = ec_curve_revision;
        noise_range_revision = rt_range_revision;
        for (unsigned i = 0; i < HHKB_RT_KEY_COUNT; ++i) {
            s_rt_noise[i] = (rt_noise_t){0};
        }
    }
#endif
    static uint32_t curve_revision;
    if (curve_revision != ec_curve_revision) {
        curve_revision = ec_curve_revision;
        for (uint8_t col = 0; col < MATRIX_COLS; ++col)
            for (uint8_t row = 0; row < MATRIX_ROWS; ++row)
                rt_key_reset(hhkb_get_rt_key(col, row));
    }
    uint16_t max_travel = curve ? curve[125] : 1000;
    uint16_t repeat = hhkb_repeat_config;
    repeat_press = 0;
    if (!is_calibrating && (repeat & HHKB_REPEAT_ENABLED)) {
        unsigned percent = ((repeat >> HHKB_REPEAT_DEPTH_SHIFT) & HHKB_REPEAT_DEPTH_MASK) + HHKB_REPEAT_MIN_DEPTH;
        repeat_at_bottom = percent == 100;
        repeat_press = (max_travel * percent + 99) / 100;
        repeat_release = (max_travel * (percent - HHKB_REPEAT_HYSTERESIS) + 99) / 100;
    }
    if (scan_cfg.act_pm > max_travel)
        scan_cfg.act_pm = max_travel;
    if (scan_cfg.press_pm > max_travel)
        scan_cfg.press_pm = max_travel;
    if (scan_cfg.release_pm > max_travel)
        scan_cfg.release_pm = max_travel;
#if HHKB_RT_KEYMASK
    if (classic_cfg.act_pm > max_travel)
        classic_cfg.act_pm = max_travel;
    if (classic_cfg.press_pm > max_travel)
        classic_cfg.press_pm = max_travel;
    if (classic_cfg.release_pm > max_travel)
        classic_cfg.release_pm = max_travel;
#endif
    static TickType_t last_debug_sample;
    bool debug_topre = hhkb_get_debug_flag(DEBUG_FLAG_TOPRE);
    TickType_t now = xTaskGetTickCount();
    if (debug_topre) {
        debug_topre = (TickType_t)(now - last_debug_sample) >= pdMS_TO_TICKS(20);
        if (debug_topre)
            last_debug_sample = now;
    }
    bool feed_travel = debug_topre;
    rt_scan_cfg_t prepared;
#if HHKB_RT_KEYMASK
    rt_scan_cfg_t classic_prepared;
#endif
    uint8_t lock_rate, lock_n;
    scan_prepare_pass(&prepared,
#if HHKB_RT_KEYMASK
                      &classic_prepared, &classic_cfg, &snapshot,
#endif
                      &scan_cfg, curve, &lock_rate, &lock_n);
    scan_pending_t pending = {0};

#if HHKB_RT_KEYMASK
    bool scan_inputs_changed = snapshot.revision != s_steady_mask_rev || prepared.cfg.rt_enabled != s_steady_rt_en ||
                               classic_prepared.cfg.rt_enabled != s_steady_classic_rt_en;
    if (scan_inputs_changed) {
        s_mode_dirty = true;
        s_steady_mask_rev = snapshot.revision;
        s_steady_rt_en = prepared.cfg.rt_enabled;
        s_steady_classic_rt_en = classic_prepared.cfg.rt_enabled;
    }
    bool steady =
        !s_mode_dirty && s_waiting_count == 0 && !feed_travel && s_scan_cache.rebuild_cursor >= HHKB_SCAN_CACHE_CELLS;
    // Deep repeat needs per-key depth, which only the general path publishes.
    // Run it once more after a disable so held keys drop their stale depth.
    static bool s_repeat_was_active;
    steady = steady && !repeat_press && !s_repeat_was_active;
    s_repeat_was_active = repeat_press != 0;
#endif

    for (uint8_t col = 0; col < MATRIX_COLS; col++) {
        if (col == 8) {
            GPIOC->BRR = (1U << 6);
            GPIOB->BSRR = (1U << 15);
        }

        GPIOB->BSRR = col_mux_bsrr[col];
        uint16_t settle_start = (uint16_t)TIM2->CNT;

        for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
            // Overlap all previous-key work with C57 discharge, not the row strobe.
            // settle_start is captured right after row release / mux selection,
            // so waiting 4 us since settle_start guarantees >=2 us of discharge.
            GPIOC->BSRR = (1U << 8);
#if HHKB_SCAN_PHASE_DIAG
            uint16_t ph_t0 = (uint16_t)TIM2->CNT;
#endif
#if HHKB_TWO_PASS_SCAN
            /* Pass A acquires only. The per-key logic used to run here,
             * inside the discharge window, and exceeded it, so it paced
             * the scan: MEASURED flat raw across a 2-8 us nominal window
             * (docs/context/scan-deadline-saturation.md). Nothing is
             * overlapped now, so the window is a real analog delay. */
            (void)feed_travel;
#else
            if (__builtin_expect(feed_travel, 0))
                scan_prepare_pending(&pending, &prepared, feed_travel);
#endif
#if HHKB_SCAN_PHASE_DIAG
            if (g_dbg_defer) {
                // Two-pass prototype: stash and classify after acquisition.
                if (pending.valid)
                    s_cal_samples[pending.col][pending.row] = pending.raw;
            } else
#endif
#if !HHKB_TWO_PASS_SCAN
#if HHKB_RT_KEYMASK
                if (__builtin_expect(steady, 1)) {
                // Steady state (gate above): every cell cached, no transition
                // pending, mode inputs unchanged. Semantically identical to
                // scan_process_pending for these preconditions; equivalence is
                // asserted by tests/hhkb_classic/test_scan_steady_path.py,
                // which extracts the block between these markers.
                /* steady-fast-path-begin */
                if (pending.valid && pending.raw != UINT16_MAX) {
                    rt_key_t *fk = &s_rt_keys[pending.col][pending.row];
                    rt_raw_cache_t *frc = &s_scan_cache.key[pending.col][pending.row];
                    matrix_row_t fprev = current_matrix[pending.row];
                    bool fpressed = (frc->rt_member ? s_steady_rt_en : s_steady_classic_rt_en)
                                        ? rt_update_scan_cached(fk, frc, frc->rt_member ? &prepared : &classic_prepared,
                                                                pending.raw, NULL)
                                        : rt_update_raw_cached(fk, frc, pending.raw);
                    pending.pressed = fpressed;
                    matrix_row_t fbit = 1U << pending.col;
                    if (rt_lockout(fk, fpressed, (fprev & fbit) != 0, lock_n))
                        current_matrix[pending.row] |= fbit;
                    else
                        current_matrix[pending.row] &= ~fbit;
                    changed |= fprev != current_matrix[pending.row];
                } else if (pending.valid) {
                    // ADC timeout: reported bit and lockout state stay as they were.
                    pending.pressed = s_rt_keys[pending.col][pending.row].down;
                }
                /* steady-fast-path-end */
            } else
#endif
                changed |= scan_process_pending(&pending, &prepared,
#if HHKB_RT_KEYMASK
                                                &classic_prepared, &snapshot.mask,
#endif
                                                current_matrix, lock_n);
            if (__builtin_expect(feed_travel, 0))
                scan_report_pending(&pending, false, false, debug_topre, &capture_failed);
#endif /* !HHKB_TWO_PASS_SCAN */
#if HHKB_SCAN_PHASE_DIAG
            uint16_t ph_t1 = (uint16_t)TIM2->CNT;
#endif
#if HHKB_SCAN_PHASE_DIAG
            scan_wait_since(settle_start, g_dbg_discharge_us);
#elif HHKB_TWO_PASS_SCAN
            scan_wait_since(settle_start, HHKB_TWO_PASS_DISCHARGE_US);
#else
            scan_wait_since(settle_start, 4);
#endif
#if HHKB_SCAN_PHASE_DIAG
            uint16_t ph_t2 = (uint16_t)TIM2->CNT;
            s_ph_proc += (uint16_t)(ph_t1 - ph_t0);
            s_ph_wait += (uint16_t)(ph_t2 - ph_t1);
#endif

            uint32_t saved_primask = __get_PRIMASK();
            __disable_irq();
            GPIOC->BRR = (1U << 8);

            // Drive row strobe active (LOW)
            GPIOB->BRR = row_pins[row];
#if HHKB_SCAN_PHASE_DIAG
            scan_delay_us(adc_autoff ? row_settle_us : g_dbg_settle_us);
#elif HHKB_TWO_PASS_SCAN
            scan_delay_us(adc_autoff ? row_settle_us : HHKB_TWO_PASS_SETTLE_US);
#else
            scan_delay_us(row_settle_us);
#endif

            bool started = adc_start_sample();
            // Preserve the existing analog IRQ policy. Battery AUTOFF already
            // allows Nordic SPI after triggering; USB stays masked until EOC.
            if (adc_autoff)
                __set_PRIMASK(saved_primask);
            uint16_t val = started ? adc_finish_sample() : UINT16_MAX;
#if HHKB_RT_OVERSAMPLE == 2
            if (val != UINT16_MAX && !adc_autoff && !is_calibrating && lock_rate == 4 && scan_cfg.rt_enabled &&
                hhkb_rt_mask_member(&snapshot.mask, col, row) && s_rt_keys[col][row].latched) {
                adc_start_sample();
                uint16_t second = adc_finish_sample();
                if (second != UINT16_MAX)
                    val = ((uint32_t)val + second + 1) >> 1;
            }
#endif
            GPIOB->BSRR = row_pins[row];
            __set_PRIMASK(saved_primask);
            settle_start = (uint16_t)TIM2->CNT;
#if HHKB_SCAN_PHASE_DIAG
            s_ph_masked += (uint16_t)(settle_start - ph_t2);
#endif

            if (buffer_samples)
                s_cal_samples[col][row] = val;
            // travel and pressed are assigned when this sample is processed.
            // Avoid aggregate zeroing here: GCC can emit a memset per key.
#if HHKB_TWO_PASS_SCAN
            s_scan_raw[col][row] = val;
#else
            pending.raw = val;
            pending.col = col;
            pending.row = row;
            pending.valid = true;
#endif
        }
    }

#if HHKB_SCAN_PHASE_DIAG
    s_ph_scans++;
#endif
#if HHKB_SCAN_PHASE_DIAG
    if (g_dbg_defer) {
        // Pass B: one tight loop over the acquired buffer. Deliberately
        // reuses the same steady-path arithmetic so the comparison is of
        // structure, not of classification logic.
        for (uint8_t c = 0; c < MATRIX_COLS; c++) {
            for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
                uint16_t v = s_cal_samples[c][r];
                if (v == UINT16_MAX)
                    continue;
                rt_key_t *fk = &s_rt_keys[c][r];
                rt_raw_cache_t *frc = &s_scan_cache.key[c][r];
                matrix_row_t fprev = current_matrix[r];
                bool fpressed =
                    (frc->rt_member ? s_steady_rt_en : s_steady_classic_rt_en)
                        ? rt_update_scan_cached(fk, frc, frc->rt_member ? &prepared : &classic_prepared, v, NULL)
                        : rt_update_raw_cached(fk, frc, v);
                matrix_row_t fbit = 1U << c;
                if (rt_lockout(fk, fpressed, (fprev & fbit) != 0, lock_n))
                    current_matrix[r] |= fbit;
                else
                    current_matrix[r] &= ~fbit;
                changed |= fprev != current_matrix[r];
            }
        }
        pending.valid = false; // nothing left to flush
    }
#endif
#if HHKB_TWO_PASS_SCAN
    /* Pass B: classify the acquired frame with interrupts enabled. This
     * deliberately calls the SAME per-key code the one-pass loop calls,
     * in the same physical order, so the only difference is when it runs.
     * tests/hhkb_classic/test_scan_pipeline.py builds both variants
     * against one reference model and requires identical results. */
    for (uint8_t c = 0; c < MATRIX_COLS; c++) {
        for (uint8_t r = 0; r < MATRIX_ROWS; r++) {
            /* Field-by-field, not an aggregate initialiser: GCC emits a
             * memset per key for the latter, which is why the one-pass
             * loop assigns these individually too. Measured: the lean
             * form is worth about 300 us per scan here. */
            scan_pending_t cell;
            cell.raw = s_scan_raw[c][r];
            cell.col = c;
            cell.row = r;
            cell.valid = true;
            if (__builtin_expect(feed_travel, 0))
                scan_prepare_pending(&cell, &prepared, feed_travel);
#if HHKB_RT_KEYMASK
            if (__builtin_expect(steady, 1)) {
                if (cell.raw != UINT16_MAX) {
                    rt_key_t *fk = &s_rt_keys[c][r];
                    rt_raw_cache_t *frc = &s_scan_cache.key[c][r];
                    matrix_row_t fprev = current_matrix[r];
                    bool fpressed = (frc->rt_member ? s_steady_rt_en : s_steady_classic_rt_en)
                                        ? rt_update_scan_cached(fk, frc, frc->rt_member ? &prepared : &classic_prepared,
                                                                cell.raw, NULL)
                                        : rt_update_raw_cached(fk, frc, cell.raw);
                    cell.pressed = fpressed;
                    matrix_row_t fbit = 1U << c;
                    if (rt_lockout(fk, fpressed, (fprev & fbit) != 0, lock_n))
                        current_matrix[r] |= fbit;
                    else
                        current_matrix[r] &= ~fbit;
                    changed |= fprev != current_matrix[r];
                } else {
                    // ADC timeout: reported bit and lockout state stand.
                    cell.pressed = s_rt_keys[c][r].down;
                }
            } else
#endif
                changed |= scan_process_pending(&cell, &prepared,
#if HHKB_RT_KEYMASK
                                                &classic_prepared, &snapshot.mask,
#endif
                                                current_matrix, lock_n);
            /* capture/calibrating stay false here, exactly as the one-pass
             * in-loop call does: calibration bookkeeping is deferred to
             * scan_cal_report() after the op-amp is off, and passing the
             * real flags here would double-count it. Guarded like the
             * one-pass call so an idle scan pays nothing. */
            if (__builtin_expect(feed_travel, 0))
                scan_report_pending(&cell, false, false, debug_topre, &capture_failed);
        }
    }
    pending.valid = false; // nothing is carried across scans any more
#endif
    // Flush the last key in this pass; no sample is deferred to the next scan.
    scan_prepare_pending(&pending, &prepared, feed_travel);
    changed |= scan_process_pending(&pending, &prepared,
#if HHKB_RT_KEYMASK
                                    &classic_prepared, &snapshot.mask,
#endif
                                    current_matrix, lock_n);
    scan_report_pending(&pending, false, false, debug_topre, &capture_failed);

#if HHKB_RT_KEYMASK
    // A completed full scan with stable mode inputs and nothing waiting has
    // synced every key's transition state: steady scans may resume.
    if (!steady && !scan_inputs_changed && s_waiting_count == 0)
        s_mode_dirty = false;
#endif

    // During USB calibration peak phase, keep OpAmp on with C57 discharged
    // across the skipped period to avoid shifting R0 C0.
    if (is_calibrating && !capture && !adc_autoff) {
        GPIOC->BSRR = (1U << 8);
        s_opamp_kept_on = true;
    } else {
        GPIOC->BRR = (1U << 7);
    }
    scan_adc_idle();
    if (analog_snapshot)
        publish_scan_snapshot(&prepared);
#ifdef DMK_ANALOG_MIDI
    publish_midi_depth(&prepared);
#endif
#ifdef DMK_ANALOG_GAMEPAD
    if (gamepad_active)
        publish_gamepad_depth(&prepared, is_calibrating);
#endif
    // Calibration bookkeeping must not change the interval between key samples.
    if (capture || is_calibrating)
        scan_cal_report(capture, is_calibrating, &capture_failed);

    return changed;
}
