"""The steady fast path must match scan_process_pending bit for bit.

The scanner's steady-state block (every cache cell rebuilt, no mode
transition pending, mode inputs unchanged, no debug feed) replaces the
general per-key processor. This drives both over the same randomized raw
samples on two independent key/matrix states and asserts the reported
matrix, the returned change flag, the per-key lockout counters and the
pressed flag stay identical.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from .hhkb_helpers import ROOT, function


class ScanSteadyPathTest(unittest.TestCase):
    def test_matches_general_processor(self):
        source = (ROOT / 'keyboards/hhkb_pro/modules/ec/classic_matrix.c').read_text()
        fast = source[source.index('/* steady-fast-path-begin */') +
                      len('/* steady-fast-path-begin */'):
                      source.index('/* steady-fast-path-end */')]
        pending_type = source[source.index('typedef struct {'):source.index('// Normalize once')]
        processor = function(source, 'bool scan_process_pending(')
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MATRIX_COLS 15
#define MATRIX_ROWS 4
#define HHKB_RT_KEYMASK 1
#define HHKB_RT_DEADBAND 0
#define KEYS (MATRIX_COLS * MATRIX_ROWS)
#define __builtin_expect(x, y) (x)
typedef uint16_t matrix_row_t;
#include "rapid_trigger.h"
#include "rt_keymask.h"
#include "scan_cache.h"
#include "scan_transition.h"

/* Two independent states: [0] drives the fast path, [1] the general one. */
static rt_key_t keys_fast[MATRIX_COLS][MATRIX_ROWS];
static rt_key_t keys_ref[MATRIX_COLS][MATRIX_ROWS];
static hhkb_scan_cache_t cache_fast, cache_ref;
static hhkb_scan_transition_t s_scan_transition[MATRIX_COLS][MATRIX_ROWS];
static uint8_t s_waiting_count;
/* The extracted blocks name these globals. */
#define s_rt_keys keys_active
#define s_scan_cache cache_active
static rt_key_t (*keys_active_p)[MATRIX_COLS][MATRIX_ROWS];
static hhkb_scan_cache_t *cache_active_p;
#define keys_active (*keys_active_p)
#define cache_active (*cache_active_p)

/* The steady path never runs with deep repeat active (repeat_press == 0). */
static uint16_t repeat_press, repeat_release;
static bool repeat_at_bottom;
static uint16_t s_cal_peak[MATRIX_COLS][MATRIX_ROWS];
static volatile uint8_t hhkb_repeat_depth[MATRIX_ROWS][MATRIX_COLS];

PROCESSOR

static bool s_steady_rt_en, s_steady_classic_rt_en;

static bool run_fast(scan_pending_t *pending, rt_scan_cfg_t prepared,
                     rt_scan_cfg_t classic_prepared,
                     matrix_row_t *current_matrix, uint8_t lock_n) {
    bool changed = false;
    scan_pending_t p = *pending;
#define pending p
    FASTPATH
#undef pending
    *pending = p;
    return changed;
}

int main(void) {
    hhkb_rt_mask_t mask;
    hhkb_rt_mask_default(&mask);
    unsigned checked = 0;
    for (unsigned pass = 0; pass < 24; ++pass) {
        rt_cfg_t rt = {.rt_enabled = (pass / 2) % 2, .act_pm = 750,
                       .release_pm = 100, .reset_pm = 50, .press_pm = 25};
        rt_cfg_t cl = rt; cl.rt_enabled = false;
        rt_scan_cfg_t prepared, classic;
        rt_prepare_scan(&prepared, &rt, 0);
        rt_prepare_scan(&classic, &cl, 0);
        s_steady_rt_en = prepared.cfg.rt_enabled;
        s_steady_classic_rt_en = classic.cfg.rt_enabled;

        if (pass % 6 == 0) { /* reseed ranges and state on both sides */
            for (unsigned c = 0; c < MATRIX_COLS; ++c)
                for (unsigned r = 0; r < MATRIX_ROWS; ++r) {
                    rt_key_set_range(&keys_fast[c][r], 300, 2300);
                    rt_key_reset(&keys_fast[c][r]);
                    keys_ref[c][r] = keys_fast[c][r];
                }
            memset(&cache_fast, 0, sizeof(cache_fast));
            memset(&cache_ref, 0, sizeof(cache_ref));
            memset(s_scan_transition, 0, sizeof(s_scan_transition));
            s_waiting_count = 0;
        }
        /* Steady precondition: every cell rebuilt for the current cfg. */
        keys_active_p = &keys_fast; cache_active_p = &cache_fast;
        hhkb_scan_cache_prepare(&cache_fast, keys_fast, &prepared, &classic,
                                &mask, 1, 1, 1);
        cache_fast.rebuild_cursor = HHKB_SCAN_CACHE_CELLS;
        keys_active_p = &keys_ref; cache_active_p = &cache_ref;
        hhkb_scan_cache_prepare(&cache_ref, keys_ref, &prepared, &classic,
                                &mask, 1, 1, 1);
        cache_ref.rebuild_cursor = HHKB_SCAN_CACHE_CELLS;
        /* Sync transition state so the general path takes its non-hold route. */
        for (unsigned c = 0; c < MATRIX_COLS; ++c)
            for (unsigned r = 0; r < MATRIX_ROWS; ++r) {
                s_scan_transition[c][r].initialized = true;
                s_scan_transition[c][r].mode =
                    cache_ref.key[c][r].rt_member && prepared.cfg.rt_enabled;
                s_scan_transition[c][r].waiting = false;
            }

        static const uint8_t lock_model[7] = {1, 1, 3, 5, 15, 2, 1};
        uint8_t lock_n = lock_model[pass % 7];
        matrix_row_t m_fast[MATRIX_ROWS] = {0}, m_ref[MATRIX_ROWS] = {0};
        for (unsigned rep = 0; rep < 3; ++rep) {
            for (unsigned i = 0; i < KEYS; ++i) {
                uint8_t col = i / MATRIX_ROWS, row = i % MATRIX_ROWS;
                uint16_t raw = (i == (pass * 7) % KEYS && rep == 1)
                    ? UINT16_MAX  /* cover the ADC-timeout branch */
                    : (uint16_t)((i * 83 + pass * 307 + rep * 1103) % 4096);
                scan_pending_t pf = {.raw = raw, .col = col, .row = row, .valid = true};
                scan_pending_t pr = pf;

                keys_active_p = &keys_fast; cache_active_p = &cache_fast;
                bool cf = run_fast(&pf, prepared, classic, m_fast, lock_n);

                keys_active_p = &keys_ref; cache_active_p = &cache_ref;
                bool cr = scan_process_pending(&pr, &prepared, &classic, &mask,
                                               m_ref, lock_n);

                assert(cf == cr);
                assert(pf.pressed == pr.pressed);
                assert(!memcmp(m_fast, m_ref, sizeof(m_fast)));
                assert(keys_fast[col][row].down == keys_ref[col][row].down);
                assert(keys_fast[col][row].latched == keys_ref[col][row].latched);
                assert(keys_fast[col][row].ext == keys_ref[col][row].ext);
                assert(keys_fast[col][row].lock == keys_ref[col][row].lock);
                assert(cache_fast.key[col][row].last_raw ==
                       cache_ref.key[col][row].last_raw);
                ++checked;
            }
        }
    }
    printf("steady fast path matched the general processor on %u samples\n", checked);
    return 0;
}
'''
        harness = (harness.replace('PROCESSOR', pending_type + '\n' + processor)
                          .replace('    FASTPATH', fast))
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'steady.c'
            src.write_text(harness)
            exe = Path(tmp) / 'steady'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
                            '-Wno-unused-function',
                            '-fsanitize=address,undefined',
                            '-I', str(ROOT / 'modules/analog/rapid_trigger'), '-I', str(ROOT / 'keyboards/hhkb_pro/modules/ec'),
                            '-I', str(ROOT / 'dmk_core/include'),
                            str(src), str(ROOT / 'modules/analog/rapid_trigger/rapid_trigger.c'),
                            '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn('matched the general processor', out.stdout)


if __name__ == '__main__':
    unittest.main()
