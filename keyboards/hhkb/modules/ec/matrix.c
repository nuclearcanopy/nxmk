#include "matrix.h"
#include "classic_matrix.h"
#include "keyboard.h"
#include "queue.h"
#include "task.h"
#include "task_internal.h"
#include "config.h"
#include "tusb.h"
#include "usb.h"
#include "sof_lock.h"
#include "stall_diag.h"
#ifdef HHKB_HYBRID
#include "hybrid.h"
#endif
#include "stm32l072xx.h"
#if HHKB_IDLE_SLOW_SCAN
#include "idle_scan.h"
#endif

extern QueueHandle_t matrix_queue;
#if HHKB_STALL_DIAG
stall_diag_t g_stall;
// ISR-latched wake reference (counter + tick); read once per scan to measure
// fire-to-wake latency across the TIM2 wrap.
static stall_mark_t volatile s_wake_mark;
#endif

// Acquisition runs one level above the shared task priority when a level is
// available; the task drops back between scans (see the loop in matrix_task).
#if TASK_PRIO_MATRIX + 1 < configMAX_PRIORITIES
#define MATRIX_SCAN_PRIO (TASK_PRIO_MATRIX + 1)
#else
#define MATRIX_SCAN_PRIO TASK_PRIO_MATRIX
#endif

static matrix_row_t s_matrix_state[MATRIX_ROWS] = {0};
static TaskHandle_t s_matrix_task;
#if HHKB_RT_DEADBAND || defined(HHKB_SCAN_DIAGNOSTICS)
uint32_t hhkb_matrix_stack_hwm(void) {
    return s_matrix_task ? uxTaskGetStackHighWaterMark(s_matrix_task) : 0;
}
#endif

static void matrix_usb_resume_cb(void) {
    if (s_matrix_task != NULL) xTaskNotifyGive(s_matrix_task);
}
static volatile uint16_t s_scan_period_ticks;
static volatile uint16_t s_scan_period_ms;
static volatile uint8_t s_scan_divider;
static uint8_t s_scan_phase;
static uint8_t s_scan_rate_applied;
static bool s_scan_calibrating;
static bool s_scan_capturing;
#if HHKB_IDLE_SLOW_SCAN
static idle_scan_t s_idle;
#endif

static void update_scan_period(void) {
    static const uint16_t period_us[] = {10000, 8000, 4000, 2000, 1000, 5000, 11000};
    static const uint8_t period_ms[] = {10, 8, 4, 2, 1, 5, 11};
    uint8_t rate = hhkb_get_effective_scan_rate();
    if (rate >= sizeof(period_us) / sizeof(period_us[0])) rate = 4;
    s_scan_rate_applied = rate;
    s_scan_period_ticks = period_us[rate] * HHKB_SCAN_TIMER_TICKS_PER_US;
    s_scan_period_ms = period_ms[rate];
    s_scan_calibrating = hhkb_is_calibrating();
    // Baseline capture runs at the full 1 ms regime so the settle and capture
    // windows sample the same rate the key press sees (fix/calibration-sag).
    s_scan_capturing = hhkb_cal_is_capturing_baseline();
    // Leave a complete USB service window during calibration at 1 kHz, but
    // only after baseline capture completes (deep press phase).
    s_scan_divider = rate == 0 || (rate == 4 && s_scan_calibrating && !s_scan_capturing) ? 2 : 1;
    s_scan_phase = 0;
    // Divider (scan period) change invalidates in-flight capture windows.
    hhkb_cal_note_scan_period_change();
#if HHKB_IDLE_SLOW_SCAN
    if (s_idle.slow && !s_scan_calibrating) {
        // Fixed 10 ms timer step (SOF lock keeps working); divider sets period.
        s_scan_period_ticks = IDLE_SCAN_STEP_MS * 1000U * HHKB_SCAN_TIMER_TICKS_PER_US;
        s_scan_period_ms = IDLE_SCAN_STEP_MS;
        s_scan_divider = IDLE_SCAN_DIVIDER(HHKB_IDLE_SLOW_SCAN_PERIOD_MS);
    }
#endif
}

void TIM2_IRQHandler(void) {
    if (!(TIM2->SR & TIM_SR_CC1IF)) return;
    TIM2->SR = (uint32_t)~TIM_SR_CC1IF;

    uint16_t fired = (uint16_t)TIM2->CCR1;
    uint16_t step = s_scan_period_ticks;
#if HHKB_SOF_LOCK
    step = sof_lock_step(fired, step, s_scan_period_ms);
#elif defined(HHKB_SCAN_DIAGNOSTICS)
    sof_lock_note_fire(fired);
#endif
    uint16_t next = (uint16_t)(fired + step);
    TIM2->CCR1 = next;
    uint16_t remaining = (uint16_t)(next - (uint16_t)TIM2->CNT);
    if (remaining > step) {
        // A delayed interrupt can miss a compare. Restart from the current count.
        TIM2->CCR1 = (uint16_t)(TIM2->CNT + step);
    }

    if (++s_scan_phase < s_scan_divider) return;
    s_scan_phase = 0;

#if HHKB_STALL_DIAG
    // Latch the wake reference (counter + tick) right before the notify so the
    // task can measure fire-to-wake latency across the TIM2 wrap.
    s_wake_mark = stall_mark();
#endif
    BaseType_t higher_priority_woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_matrix_task, &higher_priority_woken);
    portYIELD_FROM_ISR(higher_priority_woken);
}
#ifdef HHKB_SCAN_DIAGNOSTICS
static volatile uint32_t s_rt_rebuild_ms;
static volatile uint32_t s_rt_rebuild_count;

void hhkb_note_rt_rebuild(uint32_t ms) {
    s_rt_rebuild_ms = ms;
    s_rt_rebuild_count++;
}

void hhkb_get_rt_rebuild(uint32_t *ms, uint32_t *count) {
    if (ms) *ms = s_rt_rebuild_ms;
    if (count) *count = s_rt_rebuild_count;
}

static volatile uint32_t s_matrix_scan_count;
static volatile uint32_t s_matrix_scan_us;
static volatile uint32_t s_matrix_scan_max_us;
static volatile uint32_t s_matrix_period_us;
static volatile uint32_t s_matrix_work_max_us;
static volatile uint32_t s_matrix_queue_full;
static volatile uint32_t s_matrix_queue_peak;
static volatile uint32_t s_matrix_scan_deadline_misses;
#endif

bool matrix_is_pressed(unsigned char row, unsigned char col) {
    if (row >= MATRIX_ROWS || col >= MATRIX_COLS) return false;
    return (s_matrix_state[row] & (1U << col)) != 0;
}


#ifdef HHKB_HYBRID
static void publish_released_matrix(matrix_row_t published_state[MATRIX_ROWS]) {
    xQueueReset(matrix_queue);
    for (uint8_t row = 0; row < MATRIX_ROWS; ++row) {
        s_matrix_state[row] = 0;
        for (uint8_t col = 0; col < MATRIX_COLS; ++col)
            hhkb_get_rt_key(col, row)->lock = 0;
        matrix_event_t event = {
            .row = MATRIX_EVENT_ROW_SNAPSHOT |
                   (row == 0 ? MATRIX_EVENT_SCAN_START : 0) | row,
            .col = 0,
            .row_state_hi = 0,
        };
        xQueueSend(matrix_queue, &event, portMAX_DELAY);
        published_state[row] = 0;
    }
}
#endif

void matrix_task(void *pvParameters) {
    (void)pvParameters;

    // main creates and checks this queue before starting the scheduler.
    configASSERT(matrix_queue != NULL);

    // The platform sets APB1 to HCLK with no prescaling.
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    RCC->APB1RSTR |= RCC_APB1RSTR_TIM2RST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_TIM2RST;
    TIM2->PSC = SystemCoreClock / (1000000U * HHKB_SCAN_TIMER_TICKS_PER_US) - 1U;
    TIM2->ARR = UINT16_MAX;
    TIM2->EGR = TIM_EGR_UG;
    TIM2->CR1 = TIM_CR1_CEN;
#ifdef HHKB_SCAN_DIAGNOSTICS
    uint16_t previous_scan_start = (uint16_t)TIM2->CNT;
#endif
    s_matrix_task = xTaskGetCurrentTaskHandle();
    usb_set_keyboard_resume_cb(matrix_usb_resume_cb);
    update_scan_period();
    TIM2->CCR1 = (uint16_t)(TIM2->CNT + s_scan_period_ticks);
    TIM2->SR = 0;
    NVIC_ClearPendingIRQ(TIM2_IRQn);
    NVIC_SetPriority(TIM2_IRQn, (1U << __NVIC_PRIO_BITS) - 1U);
    NVIC_EnableIRQ(TIM2_IRQn);
    TIM2->DIER = TIM_DIER_CC1IE;
#if HHKB_SOF_LOCK
    sof_lock_init();
#endif
    matrix_row_t published_state[MATRIX_ROWS] = {0};
    bool sensor_power_down = false;
#if HHKB_IDLE_SLOW_SCAN
    idle_scan_init(&s_idle, xTaskGetTickCount() * portTICK_PERIOD_MS);
#endif
#ifdef HHKB_HYBRID
    hhkb_hybrid_init();
#endif
    for (;;) {
#if HHKB_SOF_LOCK
        if (!tud_mounted() || tud_suspended()) sof_lock_reset();
#endif
        // Also reached while sleeping/powered off/power saving.
        hhkb_calibration_apply_pending();
#ifdef HHKB_HYBRID
        hhkb_hybrid_power_poll();
        if (!hhkb_hybrid_powered()) {
            // Battery: no output path. Park the sensor and enter STOP; USB resets.
            TIM2->DIER = 0;
            TIM2->CR1 &= ~TIM_CR1_CEN;
            ulTaskNotifyTake(pdTRUE, 0);
            publish_released_matrix(published_state);
            hhkb_hybrid_off_service();
            hhkb_hybrid_enter_stop();
        }
#endif
        // Check power saving condition: host disconnected (not mounted) or USB suspended without remote wakeup
        bool remote_wake_suspend = tud_mounted() && tud_suspended() && usb_remote_wakeup_enabled();
        bool usb_power_saving = keyboard_power_saving_enabled() &&
                                (!tud_mounted() || (tud_suspended() && !remote_wake_suspend));
        if (usb_power_saving) {
            if (!sensor_power_down) {
                // Stop scan interrupts as well as the analog hardware.
                TIM2->DIER &= ~TIM_DIER_CC1IE;
                TIM2->SR = 0;
                NVIC_ClearPendingIRQ(TIM2_IRQn);
                (void)ulTaskNotifyTake(pdTRUE, 0);
                // Disable power for capacitive sensor board and OpAmp
                GPIOC->BRR = (1U << 14) | (1U << 7);
                sensor_power_down = true;
#if HHKB_STALL_DIAG
                g_stall.sensor_down = 1;
#endif
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        } else if (sensor_power_down) {
            // Restore sensor board and OpAmp power when USB host is active
            GPIOC->BSRR = (1U << 14) | (1U << 7);
            vTaskDelay(pdMS_TO_TICKS(10)); // Settle analog power
            sensor_power_down = false;
#if HHKB_STALL_DIAG
            g_stall.sensor_down = 0;
#endif
#if HHKB_IDLE_SLOW_SCAN
            idle_scan_init(&s_idle, xTaskGetTickCount() * portTICK_PERIOD_MS);
#endif
#if HHKB_SOF_LOCK
            sof_lock_reset();
#endif
            update_scan_period();
            TIM2->CCR1 = (uint16_t)(TIM2->CNT + s_scan_period_ticks);
            TIM2->SR = 0;
            NVIC_ClearPendingIRQ(TIM2_IRQn);
            NVIC_EnableIRQ(TIM2_IRQn);
            TIM2->DIER |= TIM_DIER_CC1IE;
            TIM2->CR1 |= TIM_CR1_CEN;
        }

        if (s_scan_rate_applied != hhkb_get_effective_scan_rate() ||
            s_scan_calibrating != hhkb_is_calibrating() ||
            s_scan_capturing != hhkb_cal_is_capturing_baseline()) {
            NVIC_DisableIRQ(TIM2_IRQn);
            update_scan_period();
            TIM2->CCR1 = (uint16_t)(TIM2->CNT + s_scan_period_ticks);
            TIM2->SR = 0;
            NVIC_ClearPendingIRQ(TIM2_IRQn);
            NVIC_EnableIRQ(TIM2_IRQn);
        }
        // Wait at elevated priority so the scan fire preempts same-priority
        // USB/key work immediately: at equal priority the wake waits for the
        // running peer to block, which measured up to ~0.9 ms of added
        // fire-to-wake latency and a missed deadline whenever the remainder
        // of the frame could not absorb it. The priority drops again after
        // the scan publishes, so consumers run every loop - including during
        // calibration overruns, where the task never blocks.
#if MATRIX_SCAN_PRIO != TASK_PRIO_MATRIX
        vTaskPrioritySet(NULL, MATRIX_SCAN_PRIO);
#endif
        uint32_t notifications = ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#if HHKB_SOF_LOCK
        // Latch the fire that started this scan before the next one can
        // rewrite it mid-scan; includes the fire-to-wake latency in the work.
        uint16_t sof_fire = sof_lock_last_fire();
#endif
#if HHKB_STALL_DIAG
        {
            // Wrap-safe wake latency from the ISR-latched mark. TIM2 wraps every
            // 16.384 ms, so raw 16-bit subtraction reads a 21 ms stall as ~4.6 ms
            // and the event is lost. stall_us_since falls back to the 1 ms tick
            // past 12 ms instead of mis-reporting across the wrap.
            uint32_t wake_us = stall_us_since(s_wake_mark);
            stall_max(&g_stall.wake_peak_us, wake_us);
            if (wake_us > 5000U) g_stall.wake_over5ms++;
        }
#endif
#ifdef HHKB_SCAN_DIAGNOSTICS
        if (notifications > 1) s_matrix_scan_deadline_misses += notifications - 1;
#else
        (void)notifications;
#endif
#ifdef HHKB_SCAN_DIAGNOSTICS
        uint16_t scan_start = (uint16_t)TIM2->CNT;
        if (s_matrix_scan_count != 0) {
            s_matrix_period_us = (uint16_t)(scan_start - previous_scan_start) / HHKB_SCAN_TIMER_TICKS_PER_US;
        }
        previous_scan_start = scan_start;
#endif
        hhkb_calibration_apply_pending();
#if HHKB_STALL_DIAG
        uint32_t adc_timeouts_before = g_stall.adc_timeouts;
#endif
#if HHKB_IDLE_SLOW_SCAN
        bool scan_changed =
#endif
        hhkb_matrix_scan_raw(s_matrix_state);
#if HHKB_STALL_DIAG
        if (g_stall.adc_timeouts != adc_timeouts_before) g_stall.scan_overruns++;
#endif
#ifdef HHKB_SCAN_DIAGNOSTICS
        uint32_t scan_us = (uint16_t)(TIM2->CNT - scan_start) / HHKB_SCAN_TIMER_TICKS_PER_US;
        s_matrix_scan_us = scan_us;
        if (scan_us > s_matrix_scan_max_us) s_matrix_scan_max_us = scan_us;
        s_matrix_scan_count++;
#endif

        // VIA reads s_matrix_state directly. Keep that physical state live,
        // but publish releases to the key-processing queue during calibration.
        bool calibrating = hhkb_is_calibrating();
        bool first_event = true;
        for (uint8_t row = 0; row < MATRIX_ROWS; row++) {
            matrix_row_t state = calibrating ? 0 : s_matrix_state[row];
            if (state == published_state[row]) continue;
            matrix_event_t event = {
                .row = MATRIX_EVENT_ROW_SNAPSHOT | (first_event ? MATRIX_EVENT_SCAN_START : 0) | row,
                .col = (uint8_t)state,
                .row_state_hi = (uint8_t)(state >> 8),
            };
            if (xQueueSend(matrix_queue, &event, 0) != pdPASS) {
#ifdef HHKB_SCAN_DIAGNOSTICS
                s_matrix_queue_full++;
#endif
                // Retry this row from its latest scan on the next pass.
                break;
            }
            published_state[row] = state;
            first_event = false;
        }

#if HHKB_IDLE_SLOW_SCAN
        // After publishing, so the press that ends slow mode is already queued
        // from this very scan and cannot be lost by the rate change.
        {
            bool key_activity = scan_changed;
            for (uint8_t row = 0; row < MATRIX_ROWS; row++) key_activity |= s_matrix_state[row] != 0;
            bool was_slow = s_idle.slow;
            idle_scan_update(&s_idle, xTaskGetTickCount() * portTICK_PERIOD_MS,
                             (uint32_t)HHKB_IDLE_TIMEOUT_S * 1000U, key_activity,
                             hhkb_is_calibrating());
            if (s_idle.slow != was_slow) {
                NVIC_DisableIRQ(TIM2_IRQn);
                update_scan_period();
                TIM2->CCR1 = (uint16_t)(TIM2->CNT + s_scan_period_ticks);
                TIM2->SR = 0;
                NVIC_ClearPendingIRQ(TIM2_IRQn);
                NVIC_EnableIRQ(TIM2_IRQn);
            }
        }
#endif
#ifdef HHKB_SCAN_DIAGNOSTICS
        if (!first_event) {
            UBaseType_t waiting = uxQueueMessagesWaiting(matrix_queue);
            if (waiting > s_matrix_queue_peak) s_matrix_queue_peak = waiting;
        }
        uint32_t work_us = (uint16_t)(TIM2->CNT - scan_start) / HHKB_SCAN_TIMER_TICKS_PER_US;
        if (work_us > s_matrix_work_max_us) s_matrix_work_max_us = work_us;
#endif
#ifdef HHKB_SCAN_DIAGNOSTICS
        if (!first_event) sof_lock_note_publish();
#endif
#if HHKB_SOF_LOCK
        sof_lock_note_work(sof_fire);
#endif
#if MATRIX_SCAN_PRIO != TASK_PRIO_MATRIX
        vTaskPrioritySet(NULL, TASK_PRIO_MATRIX);
#endif
        // Keep the next timer notification. Discarding it here forces a
        // nearly-1-ms scan to wait for the following tick, halving throughput.
        // HHKB shares priority with USB/key processing, so this yield gives
        // ready consumers time even when acquisition overruns its period.
        taskYIELD();
    }
}

#ifdef HHKB_SCAN_DIAGNOSTICS
void hhkb_get_scan_diagnostics(uint32_t *scan_us, uint32_t *scan_max_us, uint32_t *work_max_us, uint32_t *missed, uint32_t *q_full) {
    if (scan_us) *scan_us = s_matrix_scan_us;
    if (scan_max_us) *scan_max_us = s_matrix_scan_max_us;
    if (work_max_us) *work_max_us = s_matrix_work_max_us;
    if (missed) *missed = s_matrix_scan_deadline_misses;
    if (q_full) *q_full = s_matrix_queue_full;
}

void hhkb_reset_scan_diagnostics_peaks(void) {
    s_matrix_scan_max_us = 0;
    s_matrix_work_max_us = 0;
}
#endif
