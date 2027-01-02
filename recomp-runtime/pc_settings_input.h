/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA3_RECOMP_PC_SETTINGS_INPUT_H
#define DOA3_RECOMP_PC_SETTINGS_INPUT_H

#include "input_model.h"
#include "input_pulse_source.h"

#include <cstdint>
#include <cstdlib>

/* Navigation input for PC Settings (pc_settings_menu.cpp). Each source
   (pad buttons, pad stick, host keyboard) tracks its own held/active bits so
   a direction held before the page opened, or a drifting/stuck analog stick,
   never fires, never repeats, and never blocks or keeps alive another source. */

/* Whether PC Settings' Port 1-4 rows accept swaps in the current view.
   Quick Settings (Pause/Sparring), frozen-scene overlays and online sessions
   keep them read-only so a swap cannot steal the paused player's pad. */
inline bool recomp_pc_ports_editable(bool online, bool fromOptions, bool paused, bool froze)
{
    return !online && (fromOptions || (!paused && !froze));
}

struct RecompPcInput {
    enum Key : std::uint16_t {
        Up = 1u, Down = 2u, Left = 4u, Right = 8u,
        Confirm = 0x10u, Close = 0x20u, Previous = 0x40u, Next = 0x80u, Leave = 0x100u,
        Directions = Up | Down | Left | Right,
    };

    struct Channel {
        std::uint16_t held = 0u, active = 0u;
        std::uint16_t step(std::uint16_t now, bool record)
        {
            const std::uint16_t edges = record ? static_cast<std::uint16_t>(now & ~held) : 0u;
            held = now;
            active = record ? static_cast<std::uint16_t>((active | edges) & now) : 0u;
            return edges;
        }
        void clear() { held = active = 0u; }
    };

    // 0..3: pad buttons, 4..7: pad left stick, 8: host keyboard.
    static constexpr unsigned HostChannel = 2u * RECOMP_INPUT_PORT_COUNT;
    Channel channels[HostChannel + 1u] = {};
    static constexpr std::uint16_t PadBack = 0x20u; // the pad's own bit
    bool present[RECOMP_INPUT_PORT_COUNT] = {}, backHeld[RECOMP_INPUT_PORT_COUNT] = {};
    unsigned backWait[RECOMP_INPUT_PORT_COUNT] = {};
    std::uint16_t pressed = 0u;
    unsigned repeat = 0u;

    void close()
    {
        pressed = 0u;
        repeat = 0u;
        for (Channel &c : channels) c.active = 0u;
    }

    void open(std::uint16_t hostKeysNow)
    {
        close();
        channels[HostChannel].held = hostKeysNow;
    }

    void sampleHost(std::uint16_t hostKeysNow)
    {
        pressed |= channels[HostChannel].step(hostKeysNow, true);
    }

    /* Reads the page's keys, then delays Back in the pad the game gets:
       delayed first, a held Start and Back would close the page it opened. */
    void samplePad(std::uint32_t port, RecompInputGamepad *pad, bool record, bool combination = false)
    {
        if (port >= RECOMP_INPUT_PORT_COUNT) return;
        Channel &buttons = channels[port];
        Channel &stick = channels[RECOMP_INPUT_PORT_COUNT + port];
        if (pad == nullptr) {
            present[port] = backHeld[port] = false;
            backWait[port] = 0u;
            buttons.clear();
            stick.clear();
            return;
        }
        const bool fire = record && present[port]; // first sample of a pad establishes baseline only
        pressed |= buttons.step(buttonKeysOf(*pad), fire);
        pressed |= stick.step(stickDirection(pad->thumb_lx, pad->thumb_ly, stick.held), fire);
        present[port] = true;
        waitBack(port, pad, combination);
    }

    std::uint16_t takeFrameKeys()
    {
        std::uint16_t down = 0u;
        for (const Channel &c : channels) down |= c.active;
        std::uint16_t keys = pressed;
        pressed = 0u;
        // A held direction repeats as in the game's menus: after 30 frames, then every 5.
        const std::uint16_t directions = static_cast<std::uint16_t>(down & Directions);
        if (directions == 0u || (keys & directions) != 0u) repeat = 0u;
        else if (++repeat >= 30u && repeat % 5u == 0u) keys |= directions;
        return keys;
    }

private:
    /* The game acts on Back at once (it resets training and skips cutscenes), so
       it gets a press BackWindow samples late, or at the next press, and not at
       all when Start turns it into the page's combination. */
    void waitBack(std::uint32_t port, RecompInputGamepad *pad, bool combination)
    {
        constexpr unsigned BackWindow = 12u;
        const bool back = (pad->buttons & PadBack) != 0u;
        unsigned &wait = backWait[port];
        const bool newPress = back && !backHeld[port], earlier = newPress && wait != 0u;
        if (newPress) wait = BackWindow;
        backHeld[port] = back;
        if (wait == 0u) return;
        pad->buttons &= static_cast<std::uint16_t>(~PadBack);
        if (combination) wait = 0u;
        else if (--wait == 0u || earlier) pad->buttons |= PadBack;
    }

    static std::uint16_t buttonKeysOf(const RecompInputGamepad &pad)
    {
        std::uint16_t keys = static_cast<std::uint16_t>(pad.buttons & 0x0fu);
        if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_A)) keys |= Confirm;
        if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_B) || (pad.buttons & PadBack) != 0u) keys |= Close;
        if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_WHITE)) keys |= Previous;
        if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_BLACK)) keys |= Next;
        return keys;
    }

    /* Single dominant stick direction with hysteresis around DOA3's 0x5000
       stick threshold so drifting or diagonal sticks never chatter or fire two axes. */
    static std::uint16_t stickDirection(std::int16_t lx, std::int16_t ly, std::uint16_t previous)
    {
        constexpr int Engage = 20480, Release = 12288, SwitchMargin = 4096;
        const int ax = std::abs(static_cast<int>(lx)), ay = std::abs(static_cast<int>(ly));
        const std::uint16_t horiz = lx < 0 ? Left : Right, vert = ly > 0 ? Up : Down;
        const bool keep = (previous == Up && ly > Release) || (previous == Down && ly < -Release) ||
            (previous == Left && lx < -Release) || (previous == Right && lx > Release);
        if (keep) {
            if ((previous & (Up | Down)) != 0u && ax > Engage && ax > ay + SwitchMargin) return horiz;
            if ((previous & (Left | Right)) != 0u && ay > Engage && ay > ax + SwitchMargin) return vert;
            return previous;
        }
        if (ay >= ax && ay > Engage) return vert;
        if (ax > ay && ax > Engage) return horiz;
        return 0u;
    }
};

#endif
