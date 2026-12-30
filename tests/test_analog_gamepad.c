#include "analog_gamepad.h"
#include "config.h"
#include "gamepad.h"
#include "keys.h"
#include <assert.h>

TickType_t g_mock_ticks;
const uint8_t keyboard_layout[][2] = LAYOUT;

static uint32_t keymap[2][NUM_KEYS];
static uint16_t layer_state = 1;
static bool usb_ready = true;
static unsigned reports;
static gamepad_state_t report;

uint16_t layers_get_state(void) {
    return layer_state;
}

uint16_t layers_get_default(void) {
    return 1;
}

uint32_t layers_lookup_key_by_index(int16_t index) {
    return keymap[layer_state >> 1 & 1][index];
}

bool hooks_dispatch_gamepad_report(int8_t *x, int8_t *y, int8_t *z, int8_t *rz, int8_t *rx, int8_t *ry, uint8_t *dpad,
                                   uint32_t *buttons) {
    (void)x, (void)y, (void)z, (void)rz, (void)rx, (void)ry, (void)dpad, (void)buttons;
    return true;
}

bool USB_HID_SendGamepadReport(int8_t x, int8_t y, int8_t z, int8_t rz, int8_t rx, int8_t ry, uint8_t dpad,
                               uint32_t buttons) {
    if (!usb_ready)
        return false;
    report = (gamepad_state_t){.x = x, .y = y, .z = z, .rz = rz, .rx = rx, .ry = ry, .dpad = dpad, .buttons = buttons};
    ++reports;
    return true;
}

static void press(unsigned index, uint16_t depth) {
    bool found = false;
    for (uint8_t i = 0; i < analog_gamepad_count(); ++i) {
        uint8_t row, col;
        analog_gamepad_position(i, &row, &col);
        if (row == keyboard_layout[index][0] && col == keyboard_layout[index][1]) {
            analog_gamepad_sample(i, depth);
            found = true;
        }
    }
    assert(found);
}

static TickType_t tick(void) {
    g_mock_ticks += 4;
    return analog_gamepad_tick(g_mock_ticks);
}

int main(void) {
    enum { A, D, W, S, D2, OTHER };
    keymap[1][A] = GP_LX_L;
    keymap[1][D] = GP_LX_R;
    keymap[1][W] = GP_RT;
    keymap[1][S] = GP_LT;
    keymap[1][D2] = GP_LX_R;
    keymap[1][OTHER] = GP_A;

    // Without axis keys the module neither wakes the task nor sends reports.
    assert(tick() == portMAX_DELAY && analog_gamepad_count() == 0 && reports == 0);

    layer_state = 3;
    assert(tick() == 4 && analog_gamepad_count() == 5 && reports == 0);

    // Dead zone, proportional range and full deflection.
    press(W, 80);
    tick();
    assert(reports == 0);
    press(W, 515);
    tick();
    assert(reports == 1 && report.ry == 63 && report.rx == 0 && report.x == 0);
    tick();
    assert(reports == 1);
    press(W, 495); // Three counts back is jitter.
    tick();
    assert(reports == 1);
    press(W, 950);
    tick();
    assert(reports == 2 && report.ry == 127);
    for (unsigned i = 0; i < 20; ++i) { // Jitter just short of full stays quiet.
        press(W, i & 1 ? 950 : 936);
        tick();
    }
    assert(reports == 2 && report.ry == 127);
    press(W, 915); // A real release is followed, then one count at a time.
    tick();
    assert(reports == 3 && report.ry == 121);
    press(W, 908);
    tick();
    assert(reports == 4 && report.ry == 120);
    press(W, 950);
    tick();
    assert(reports == 5 && report.ry == 127);

    // A digital press of an axis key must not disturb the analog value.
    assert(gamepad_process_key(GP_LX_R, true) && reports == 5 && gamepad_get_state()->x == 0);
    // Buttons still work and carry the current axes.
    assert(gamepad_process_key(GP_A, true) && report.buttons == 1 && report.ry == 127);
    assert(gamepad_process_key(GP_A, false) && report.buttons == 0);

    // Opposite keys subtract, and the deeper duplicate wins.
    press(A, 1000);
    tick();
    assert(report.x == -127);
    press(D, 515);
    tick();
    assert(report.x == -64);
    press(D2, 1000);
    tick();
    assert(report.x == 0);
    press(A, 0);
    tick();
    assert(report.x == 127);

    // A report that USB refused is retried with the latest value.
    unsigned before = reports;
    usb_ready = false;
    press(S, 1000);
    tick();
    tick();
    assert(reports == before);
    usb_ready = true;
    tick();
    assert(reports == before + 1 && report.rx == 127);

    // Leaving the layer releases every axis, even if the first send fails.
    usb_ready = false;
    layer_state = 1;
    assert(tick() == 4 && analog_gamepad_count() == 0);
    usb_ready = true;
    assert(tick() == portMAX_DELAY);
    assert(report.x == 0 && report.rx == 0 && report.ry == 0);
    before = reports;
    tick();
    assert(reports == before);

    // Returning with keys held starts from zero until the next scan.
    layer_state = 3;
    tick();
    assert(analog_gamepad_count() == 5 && reports == before);

    // A keymap edit on the active layer is picked up without a layer change.
    press(W, 1000);
    tick();
    assert(report.ry == 127);
    keymap[1][W] = GP_LY_U;
    g_mock_ticks += 100;
    tick();
    assert(report.ry == 0);
    press(W, 1000);
    tick();
    assert(report.y == -127 && report.ry == 0);
    return 0;
}
