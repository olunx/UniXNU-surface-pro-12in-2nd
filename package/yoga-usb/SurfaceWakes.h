// SPDX-License-Identifier: BSD-2-Clause-Patent
// The interrupts that end the wait of a sleep (2026-12-29; not run on the machine yet), with kern.surface_sleep_save of 1 and up. Part of
// SurfaceSleep.cpp, which has the pins (gPins), the power key's reads (readByte) and what a look decides (look, gReason).
//
// Until now the last core looked at the pins and the key fifty times a second and nothing told it anything in between. With this the pins of
// the cover, the touchscreen and the Surface controller, and the power key, raise the interrupts Linux takes them by: the pin controller's
// own (SPI 208) and that of the power chips' arbiter (SPI 746). They are set up for the length of the wait only: masked at the distributor
// while the system is awake, and every register is put back as it was found. The core still looks, ten times a second, for as long
// as it is not proven that nothing is missed; the log says which of the two saw the reason first.
//
// Written for the key: this side's channel to its block (only if the arbiter's table says it is this side's), and in the block the kind, edge
// and enable bits of the one key, as Linux's spmi-pmic-arb.c does. The wake-up controller between the arbiter and the distributor (PDC) is
// not touched; its setting for the line is in the log, because if it does not let the line through the look is what sees the key.
#pragma once

struct Wakes {
    static constexpr uint32_t kPinLine = 240, kKeyLine = 778;                     // SPI 208 and 746
    static constexpr uint32_t kConfig = 0x8, kStatus = 0xc;                       // of a pin: pinctrl-msm.c, pinctrl-glymur.c
    static constexpr uint32_t kFalling = 1u << 1 | 2u << 2, kRising = 1u << 1 | 1u << 2, kBoth = 1u << 1 | 3u << 2;
    static constexpr uint32_t kHere = 3u << 5, kRaw = 1u << 4, kOn = 1u, kBits = 0xff;
    static constexpr uint32_t kKeyBit = 1u << 7;
    static constexpr uint32_t kMost = 200;                                       // times one line may call in a sleep without a reason to wake

    struct Pin { uint32_t pin, was; bool on; } pins[3] = {{kCover, 0, false}, {kTouch, 0, false}, {kWakeLine, 0, false}};
    Page channel, router;
    bool tried, pinLine, keyLine;                                                // made ready
    volatile uint32_t awake;                                                     // interrupts taken while the system runs: none are expected
    bool armed, pinsLive, keyLive;                                               // in this wait
    uint32_t calls[2], idle[2], first, looks;                                    // first: 1 an interrupt gave the reason, 2 a look
    struct { uint8_t type, up, down; bool enabled, changed; uint32_t access; } key;
    int keyWhy;

    static void stray(void *self);

    // Thread context, once, before the first sleep that uses them.
    void prepare(uint32_t keyChannel)
    {
        if (tried) return;
        tried = true;
        pinLine = !armcpu_spi_share(kPinLine, stray, this);
        if (pinLine) (void)armcpu_spi_mask(kPinLine, true);
        const uint32_t n = keyChannel / 0x20;
        Page owner, wakeup;
        uint32_t setting = ~0u;
        const bool ours = keyChannel && owner.open(kArbiterOwner, 0x8000) && !(owner.read(4 * n) & 7);
        if (ours && channel.open(kArbiterWrite + 0x200ull * n, 0x200)) keyLine = !armcpu_spi_share(kKeyLine, stray, this);
        if (keyLine) (void)armcpu_spi_mask(kKeyLine, true);
        if (wakeup.open(kWakeup + 0x110, 0x40)) setting = wakeup.read(4);
        IOLog("Surface sleep: interrupts for the wait: pins %u, power key %u (its channel %u is %s), the wake-up controller's setting for it %x\n", unsigned(pinLine), unsigned(keyLine), n,
              ours ? "this side's" : "not this side's", setting);
    }

    bool writeByte(uint32_t address, uint8_t value) const
    {
        channel.write(0x10, value);
        channel.write(0, (address & 0xff) << 4);                                 // one byte, long address
        const uint64_t end = ticks() + rate() / 1000;
        for (;;) {
            const uint32_t status = channel.read(8);
            if (status & 0x7e) return false;
            if (status & 1) return true;
            if (ticks() > end) return false;
        }
    }

    void pinOn(Pin &p, uint32_t how) const
    {
        const uint32_t at = p.pin * 0x1000;
        p.was = gPins.read(at + kConfig);
        gPins.write(at + kConfig, (p.was & ~kBits) | how | kHere | kRaw);
        gPins.write(at + kStatus, 0);
        gPins.write(at + kConfig, (p.was & ~kBits) | how | kHere | kRaw | kOn);
        p.on = true;
    }
    void pinOff(Pin &p) const
    {
        if (!p.on) return;
        const uint32_t at = p.pin * 0x1000;
        gPins.write(at + kConfig, gPins.read(at + kConfig) & ~kOn);
        gPins.write(at + kStatus, 0);
        gPins.write(at + kConfig, p.was);
        p.on = false;
    }
    // The key's interrupt: pressed, once each time. 0 on; below zero: which step did not answer.
    int keyOn()
    {
        const int type = readByte(gKeyChannel, 0x11), up = readByte(gKeyChannel, 0x12), down = readByte(gKeyChannel, 0x13), on = readByte(gKeyChannel, 0x15);
        if (type < 0 || up < 0 || down < 0 || on < 0) return -1;
        key.type = static_cast<uint8_t>(type);
        key.up = static_cast<uint8_t>(up);
        key.down = static_cast<uint8_t>(down);
        key.enabled = on & kKeyBit;
        key.access = channel.read(0x100);
        key.changed = true;
        channel.write(0x100, key.access | 1u);
        if (!writeByte(0x11, key.type | kKeyBit) || !writeByte(0x12, key.up | kKeyBit) || !writeByte(0x13, static_cast<uint8_t>(key.down & ~kKeyBit)) ||
            !writeByte(0x14, kKeyBit)) return -2;
        channel.write(0x108, kKeyBit);
        return writeByte(0x15, kKeyBit) ? 0 : -3;
    }
    void keyOff()
    {
        if (!key.changed) return;
        key.changed = false;
        if (!key.enabled) (void)writeByte(0x16, kKeyBit);
        (void)writeByte(0x14, kKeyBit);
        channel.write(0x108, kKeyBit);
        (void)writeByte(0x11, key.type);
        (void)writeByte(0x12, key.up);
        (void)writeByte(0x13, key.down);
        channel.write(0x100, key.access);
    }

    // On the last core, interrupts masked, once everything else has gone down.
    void arm(bool controllerLine)
    {
        calls[0] = calls[1] = idle[0] = idle[1] = first = looks = 0;
        keyWhy = 1;
        armed = pinsLive = keyLive = false;
        if (!tried || (!pinLine && !keyLine)) return;
        if (pinLine) {
            pinOn(pins[0], kBoth);
            pinOn(pins[1], kFalling);
            if (controllerLine) pinOn(pins[2], kRising);
            pinsLive = !armcpu_spi_mask(kPinLine, false);
        }
        if (keyLine) {
            keyWhy = keyOn();
            if (!keyWhy) keyLive = !armcpu_spi_mask(kKeyLine, false);
            else keyOff();
        }
        armed = true;
    }
    void disarm()
    {
        if (!armed) return;
        armed = false;
        if (pinLine) (void)armcpu_spi_mask(kPinLine, true);
        if (keyLine) (void)armcpu_spi_mask(kKeyLine, true);
        for (Pin &p : pins) pinOff(p);
        keyOff();
    }
    // An interrupt is pending at the distributor: whose it is, and what it says. True: it was one of these.
    bool serve(uint32_t line)
    {
        if (!armed || (line != kPinLine && line != kKeyLine)) return false;
        const unsigned which = line == kKeyLine;
        ++calls[which];
        uint32_t said = Nothing;
        if (which) {
            const uint32_t status = channel.read(0x104);
            if (status & kKeyBit) {
                channel.write(0x108, kKeyBit);
                (void)writeByte(0x14, kKeyBit);
                if (gKeyUp) said = Key;                                          // it says pressed, whether or not it still is
            }
        } else {
            for (const Pin &p : pins) {
                const uint32_t at = p.pin * 0x1000 + kStatus;
                if (!p.on || !(gPins.read(at) & 1)) continue;
                gPins.write(at, 0);
                if (p.pin == kTouch && gTouchReady && high(kCover)) said = Touch;
            }
        }
        if (!gReason && said) gReason = said;
        look();
        if (gReason) { if (!first) first = 1; }
        else if (++idle[which] >= kMost) {                                      // it calls and calls: off, the looks go on
            (void)armcpu_spi_mask(line, true);
            (which ? keyLive : pinsLive) = false;
        }
        return true;
    }
    // Looks a second: ten when the interrupts are there. Fifty when the cover's serial port has to be emptied (its keys may end the sleep), or one is not there.
    bool rare() const { return armed && pinsLive && keyLive && (!gHeld || !high(kCover)); }

    void report() const
    {
        if (!tried) return;
        IOLog("Surface sleep: interrupts in the wait: pins %u times (%u without a reason%s), power key %u times (%u without%s; set up %d), %u looks; the reason was seen by %s; strays while awake %u\n",
              calls[0], idle[0], pinsLive ? "" : ", off", calls[1], idle[1], keyLive ? "" : ", off", keyWhy, looks, first == 1 ? "an interrupt" : first ? "a look" : "nobody", awake);
    }
};
