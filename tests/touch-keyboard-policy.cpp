// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 yzddMr6 and contributors. From yzddmr6/onepluspad-2pro-macos, userland/osk/tests (eb92e70), with the Surface's cases.
// c++ -std=c++20 -Ipackage/touch-keyboard tests/touch-keyboard-policy.cpp
// Host tests for the choice of the on-screen keyboard and HID keyboard classification.
#include "OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>

static void testDeviceClassification() {
    // Non-keyboard HID devices and boundary usages are ignored.
    assert(!erhai_osk_is_external_keyboard(false, false, 0x046d, 0xc52b, "USB", 1u, 2u, true));
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 0u, 0u, true));
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 0u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 1u, 0u, true));
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 1u, 7u, true));   // Keypad (not Keyboard)
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 2u, 6u, true));   // Non-Generic-Desktop page
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 6u, 1u, true));   // Swapped page/usage

    // The tablet's own HID services (cover, buttons, USB debug HID, touch screen, stylus) publish Built-In.
    assert(!erhai_osk_is_external_keyboard(false, true, 0x22d9, 0x3869, "Serial", 1u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(false, true, 0x1af4, 0x5055, "USB", 1u, 6u, true));
    assert(!erhai_osk_is_external_keyboard(false, true, 0x1234, 0x5678, "SPI", 1u, 6u, true));
    // Built-In wins over transport and vendor.
    assert(!erhai_osk_is_external_keyboard(false, true, 0x05ac, 0x029c, "Bluetooth", 1u, 6u, true));
    // Software/virtual keyboards never suppress OSK.
    assert(!erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "Virtual", 1u, 6u, true));

    // Non-keyboard PrimaryUsage values (e.g. BLE styluses, mice, pointers, gamepads,
    // consumer remotes, and digitizers) are rejected by the primary-usage gate.
    assert(!erhai_osk_is_external_keyboard(false, false, 0x22d9, 0x386a, "Bluetooth Low Energy", 1u, 2u, true));  // OnePlus Pencil Pro
    assert(!erhai_osk_is_external_keyboard(false, false, 0x046d, 0xb034, "Bluetooth Low Energy", 1u, 2u, true));  // BLE Mouse
    assert(!erhai_osk_is_external_keyboard(false, false, 0x046d, 0xb034, "Bluetooth Low Energy", 1u, 1u, true));  // Pointer
    assert(!erhai_osk_is_external_keyboard(false, false, 0x054c, 0x0ce6, "Bluetooth", 1u, 5u, true));             // Gamepad
    assert(!erhai_osk_is_external_keyboard(false, false, 0x0000, 0x0000, "Bluetooth Low Energy", 12u, 1u, true)); // Consumer Control
    assert(!erhai_osk_is_external_keyboard(false, false, 0x056a, 0x037a, "USB", 13u, 2u, true));                  // Digitizer / Pen

    // Real external USB and Bluetooth keyboards with primary usage (1, 6) count, whatever their vendor.
    assert(erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x024f, "USB", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(false, false, 0x3434, 0x0404, "Bluetooth Low Energy", 1u, 6u, true));   // BLE keyboard
    assert(erhai_osk_is_external_keyboard(false, false, 0x046d, 0xb35b, "BluetoothLowEnergy", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(false, false, 0x1af4, 0x0001, "USB", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(false, false, 0x05ac, 0x029c, "Bluetooth", 1u, 6u, true));
    // Surface: this port's own devices say Built-In and count when they type letters (the cover's, a USB keyboard), not when they do
    // not (the volume buttons, the touch screen, a mouse).
    assert(erhai_osk_is_external_keyboard(true, true, 0x045e, 0x0000, "USB", 1u, 6u, true));
    assert(erhai_osk_is_external_keyboard(true, true, 0x045e, 0x0000, "USB", 0u, 0u, true));
    assert(!erhai_osk_is_external_keyboard(true, true, 0x045e, 0x7002, "USB", 12u, 1u, false));
    // The first OnePlus Pencil calls itself a keyboard.
    assert(!erhai_osk_is_external_keyboard(false, false, 0x330a, 0x0001, "Bluetooth Low Energy", 1u, 6u, false));
}

static void testLetters() {
    const auto types = [](std::initializer_list<uint8_t> d) { return erhai_osk_types_letters(d.begin(), d.size()); };
    // The first OnePlus Pencil: five slots for F21 alone (#669).
    assert(!types({0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x95, 5, 0x75, 8, 0x15, 0, 0x25, 0x70, 0x05, 7, 0x19, 0x70, 0x29, 0x70, 0x81, 0, 0xc0}));
    // The boot keyboard of HID 1.11, appendix E.6: modifiers, LEDs, then six slots for the keys 0 to 101.
    assert(types({0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
                  0x95, 5, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2, 0x95, 6, 0x75, 8, 0x25, 0x65, 0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0}));
    assert(types({0x05, 7, 0x19, 4, 0x2a, 0xff, 0, 0x81, 2}));     // a bit for each key, two-byte maximum
    assert(types({0x05, 7, 0x09, 4, 0x81, 2}));
    assert(!types({0x05, 7, 0x19, 0, 0x29, 0x65, 0x91, 0}));       // an output is not a key
    assert(!types({0x05, 9, 0x19, 1, 0x29, 5, 0x81, 2}));          // mouse buttons 1 to 5
    assert(!types({0x05, 7, 0x19, 0, 0x2a, 0xff}));                // cut short
    assert(!types({}));
    // Logitech's M585 mouse (#831): keys 0 to 164 and no light. With lights it is a keyboard that has a touchpad.
    std::vector<uint8_t> m585 = {
        5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1,
        0x95, 8, 0x81, 2, 0x95, 6, 0x75, 8, 0x15, 0, 0x26, 0xa4, 0, 5, 7, 0x19, 0, 0x2a, 0xa4, 0,
        0x81, 0, 0xc0, 5, 1, 9, 2, 0xa1, 1, 0x85, 2, 9, 1, 0xa1, 0, 0x95, 0x10, 0x75, 1, 0x15,
        0, 0x25, 1, 5, 9, 0x19, 1, 0x29, 0x10, 0x81, 2, 5, 1, 0x16, 1, 0xf8, 0x26, 0xff, 7, 0x75,
        0x0c, 0x95, 2, 9, 0x30, 9, 0x31, 0x81, 6, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 9, 0x38, 0x81,
        6, 0x95, 1, 5, 0x0c, 0x0a, 0x38, 2, 0x81, 6, 0xc0, 0xc0, 6, 0x43, 0xff, 0x0a, 2, 2, 0xa1, 1,
        0x85, 0x11, 0x75, 8, 0x95, 0x13, 0x15, 0, 0x26, 0xff, 0, 9, 2, 0x81, 0, 9, 2, 0x91, 0, 0xc0};
    assert(!erhai_osk_types_letters(m585.data(), m585.size()));
    for (const uint8_t b : {0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2}) m585.push_back(b);
    assert(erhai_osk_types_letters(m585.data(), m585.size()));
}

static void testRules() {
    // Every row of the rules, with each of the facts a row does not look at both ways.
    for (unsigned bits = 0; bits < 32; ++bits) {
        const bool switchControl = bits & 1, keyboard = bits & 2, settled = bits & 4, loginOrLocked = bits & 8, wished = bits & 16;
        const ErhaiOskState want = switchControl ? ERHAI_OSK_LEAVE
            : !loginOrLocked ? (wished ? ERHAI_OSK_ON : ERHAI_OSK_OFF)
            : keyboard ? ERHAI_OSK_OFF : settled ? ERHAI_OSK_ON : ERHAI_OSK_LEAVE;
        assert(erhai_osk_target({switchControl, keyboard, settled, loginOrLocked, wished}) == want);
    }
}

// A day without the cover (the owner's words, build 8d4626a: it came by itself and could not be closed): after the login it is closed and stays
// closed; opened in the status app; closed with its own button, which ends the wish; the lock screen has it and the desktop does not after it.
static void testDay() {
    ErhaiOskState last = ERHAI_OSK_LEAVE;
    ErhaiOskFacts now = {false, false, true, false, false};
    bool there = true;                                       // still on from the login window
    const auto look = [&] { const auto t = erhai_osk_target(now); if (erhai_osk_switches(&last, t, there, there)) there = t == ERHAI_OSK_ON; return there; };
    assert(!look() && !look());
    now.wished = true; assert(look() && look());
    there = now.wished = false; last = ERHAI_OSK_OFF; assert(!look() && !look());
    now.loginOrLocked = true; assert(look()); there = false; assert(look());
    now.loginOrLocked = false; assert(!look());
    now.loginOrLocked = now.keyboard = true; assert(!look());
    now.loginOrLocked = false; now.wished = true; assert(look());                     // with the cover there too, if it is asked for
}

// The system's keyboard through SEQUENCE: what is wanted, whether the preference is on, whether Assistive Control is
// running, and whether UAVirtualKeyboardSetEnabled has to be called.
struct Step {
    ErhaiOskState wanted;
    bool enabled, running, switches;
};

static void testSystemKeyboard() {
    const Step sequence[] = {
        {ERHAI_OSK_OFF, true, true, true},     // at startup with a keyboard attached, still on from the last session
        {ERHAI_OSK_OFF, true, true, false},    // the user opened it
        {ERHAI_OSK_OFF, false, false, false},  // and closed it
        {ERHAI_OSK_ON, false, false, true},    // the only way to type: neither preference nor process is on
        {ERHAI_OSK_ON, true, true, false},     // both preference and Assistive Control are now on
        {ERHAI_OSK_ON, true, false, true},     // virtualKeyboardOnOff is true (seeded or process exited), Assistive Control not running
        {ERHAI_OSK_ON, false, true, true},     // preference cleared while process still lingers
        {ERHAI_OSK_ON, false, false, true},    // the user closed it: it comes back
        {ERHAI_OSK_OFF, true, false, true},    // touch or physical keyboard arrives while preference is true and process not running
        {ERHAI_OSK_ON, true, true, false},     // back to system keyboard already running
        {ERHAI_OSK_OFF, false, true, true},    // touch or physical keyboard arrives while process lingers with preference already false
        {ERHAI_OSK_LEAVE, false, false, false},// Switch Control is on
        {ERHAI_OSK_LEAVE, true, false, false},
        {ERHAI_OSK_LEAVE, false, true, false},
        {ERHAI_OSK_LEAVE, true, true, false},
        {ERHAI_OSK_ON, false, false, true},
    };
    ErhaiOskState last = ERHAI_OSK_LEAVE;
    for (const Step &step : sequence)
        assert(erhai_osk_switches(&last, step.wanted, step.enabled, step.running) == step.switches);

    // Exhaustive truth table across all 3 x 3 x 2 x 2 = 36 (prev, wanted, enabled, running) combinations.
    for (const auto prev : {ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF}) {
        for (const auto wanted : {ERHAI_OSK_LEAVE, ERHAI_OSK_ON, ERHAI_OSK_OFF}) {
            for (const bool enabled : {false, true}) {
                for (const bool running : {false, true}) {
                    ErhaiOskState st = prev;
                    const bool wantSwitch = wanted == ERHAI_OSK_ON
                                                ? !(enabled && running)
                                                : (wanted == ERHAI_OSK_OFF && prev != ERHAI_OSK_OFF && (enabled || running));
                    assert(erhai_osk_switches(&st, wanted, enabled, running) == wantSwitch);
                    assert(st == wanted);
                }
            }
        }
    }
}

int main() {
    testDeviceClassification();
    testLetters();
    testRules();
    testDay();
    testSystemKeyboard();
    std::puts("osk policy PASS");
    return 0;
}
