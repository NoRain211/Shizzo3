/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc_settings.h"
#include "pc_settings_input.h"
#include "settings_file.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace {

int fails = 0;

void expect(const char *what, bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL pc settings: %s\n", what);
        ++fails;
    }
}

void write(const std::string &path, const std::string &text)
{
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string read(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

void unset(const char *name)
{
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
}

int row(const char *key)
{
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i)
        if (std::strcmp(recomp_pc_settings[i].key, key) == 0) return static_cast<int>(i);
    std::fprintf(stderr, "FAIL pc settings: no %s row\n", key);
    std::exit(1);
}

std::string saved(const std::string &path, const char *key)
{
    RecompSettingsEntries entries;
    if (!recomp_settings_parse(read(path), &entries)) return "(malformed)";
    const std::string *value = recomp_settings_find(entries, key);
    return value != nullptr ? *value : "(none)";
}

std::string env(const char *name)
{
    const char *value = std::getenv(name);
    return value != nullptr ? value : "(unset)";
}

} // namespace

int main()
{
    const auto folder = std::filesystem::temp_directory_path() / "doa3_recomp_pc_settings_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const std::string path = (folder / "launcher.json").string();
    const std::string wide = "3440:1440";
    RecompPcValues before, after;
    const auto at = [](const RecompPcValues &values, const char *key) { return values[row(key)].choice; };

    // The page's text fits its columns, and every choice can be saved and applied.
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i) {
        const RecompPcSetting &s = recomp_pc_settings[i];
        expect(s.label, std::strlen(s.label) <= 22u && std::strlen(s.info) <= 46u && s.fallback < s.count);
        for (int c = 0; c < s.count; ++c) {
            expect(s.key, s.choices[c].value != nullptr || (c == s.count - 1 && s.text));
            if (!s.launcher) expect(s.key, s.env != nullptr && s.choices[c].env != nullptr);
        }
    }

    // No file: what the game starts with. Nothing changed writes nothing.
    expect("missing file", recomp_pc_settings_load(path, &before));
    expect("defaults", at(before, "height") == 0 && at(before, "volume") == 4 && at(before, "swimsuits") == 1 &&
        at(before, "comboDamage") == 1 && at(before, "lifeBarColour") == 0);
    expect("no change", recomp_pc_settings_save(path, before, before, wide) && !std::filesystem::exists(path));

    // Every choice of every setting round trips, alone.
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i)
        for (int c = 0; c < recomp_pc_settings[i].count; ++c) {
            std::filesystem::remove(path);
            after = before;
            after[i].choice = c;
            RecompPcValues other = before;
            other[i].choice = -1;
            expect("save", recomp_pc_settings_save(path, other, after, wide));
            RecompPcValues back;
            expect("load", recomp_pc_settings_load(path, &back) && back[i].choice == c);
            RecompSettingsEntries entries;
            expect("one key", recomp_settings_parse(read(path), &entries) && entries.size() == 1u);
        }

    // A launcher's file keeps every key the player did not change, known or not.
    write(path, "{\"height\":2160,\"volume\":60,\"screen\":\"2560:1080\",\"game_source\":\"D:\\\\Games\\\\doa3.iso\","
        "\"version\":\"Japan 3.1\",\"stretch_hud\":true,\"window\":{\"x\":1,\"y\":[2,3]},\"empty\":null,"
        "\"other\":[ { } , [ ], -0.5e+3, \"\\u00e9\\n\", false ]}");
    expect("launcher file", recomp_pc_settings_load(path, &before));
    expect("read", at(before, "height") == 4 && at(before, "volume") == -1 && before[row("volume")].other == "60" &&
        at(before, "screen") == 3);
    after = before;
    after[row("comboDamage")].choice = 0;
    // The launcher wrote the file again meanwhile.
    write(path, read(path).insert(1, "\"msaa\":4,"));
    expect("save over", recomp_pc_settings_save(path, before, after, wide));
    expect("changed", saved(path, "comboDamage") == "false");
    expect("kept", saved(path, "msaa") == "4" && saved(path, "volume") == "60" && saved(path, "screen") == "\"2560:1080\"" &&
        saved(path, "game_source") == "\"D:\\\\Games\\\\doa3.iso\"" && saved(path, "version") == "\"Japan 3.1\"" &&
        saved(path, "stretch_hud") == "true" && saved(path, "window") == "{\"x\":1,\"y\":[2,3]}" && saved(path, "empty") == "null" &&
        saved(path, "other") == "[ { } , [ ], -0.5e+3, \"\\u00e9\\n\", false ]");
    expect("no temporary file", std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator()) == 1);

    // Ultrawide saves this monitor's shape; an old file's widescreen flag still reads.
    write(path, "{\"widescreen\":true}");
    recomp_pc_settings_load(path, &before);
    expect("widescreen flag", at(before, "screen") == 1);
    after = before;
    after[row("screen")].choice = 3;
    recomp_pc_settings_save(path, before, after, wide);
    expect("ultrawide", saved(path, "screen") == "\"3440:1440\"");

    // A file that is not JSON is left alone.
    for (const char *broken : {"", "{\"height\": 1080", "not json", "[1]", "{\"height\":1080,}", "{\"a\":1} {\"b\":2}",
        "{\"height\":oops}", "{\"height\":01}", "{\"height\":1.}", "{\"height\":-}", "{\"height\":1e}", "{\"a\":[1,]}",
        "{\"a\":[1}}", "{\"a\":{\"b\"}}", "{\"a\":\"\\q\"}", "{\"a\":\"\\u12g4\"}", "{\"a\":\"\n\"}"}) {
        write(path, broken);
        expect("malformed load", !recomp_pc_settings_load(path, &before) && at(before, "volume") == 4);
        after = before;
        after[row("volume")].choice = 0;
        expect("malformed save", !recomp_pc_settings_save(path, before, after, wide) && read(path) == broken);
    }

    // At start the runner passes on what the launchers do not, unless the variable is set.
    write(path, "{\"height\":1080,\"comboDamage\":false,\"rememberPicks\":\"yes\",\"sharpen\":\"low\",\"lifeBarCustom\":\"12ab34\"}");
    for (const char *name : {"RECOMP_D3D_SHARPEN", "RECOMP_LIFE_BAR_CUSTOM", "RECOMP_D3D_SCALE", "RECOMP_REMEMBER_PICKS",
        "RECOMP_KEYBOARD_PORT"}) unset(name);
    recomp_pc_settings_set_env("RECOMP_COMBO_DAMAGE", "1");
    recomp_pc_settings_export(path);
    expect("export", env("RECOMP_D3D_SHARPEN") == "0.3" && env("RECOMP_LIFE_BAR_CUSTOM") == "12ab34");
    expect("variable wins", env("RECOMP_COMBO_DAMAGE") == "1");
    recomp_pc_settings_load(path, &before);
    const auto started = [&](const char *key) { return recomp_pc_setting_started(recomp_pc_settings[row(key)], before[row(key)]); };
    expect("started with", started("comboDamage") == 1 && at(before, "comboDamage") == 0 && started("sharpen") == 1 &&
        started("height") == 2);
    expect("launchers' own, unknown and missing ones stay", env("RECOMP_D3D_SCALE") == "(unset)" &&
        env("RECOMP_REMEMBER_PICKS") == "(unset)" && env("RECOMP_KEYBOARD_PORT") == "(unset)");

    // Defaults include SOCD Neutral (0) and Stick Deadzone Off (0).
    expect("socd and deadzone defaults", at(before, "socd") == 0 && at(before, "stickDeadzone") == 0);

    // Invalid SOCD and deadzone values read back as -1 (unrecognized), keeping raw text.
    write(path, "{\"socd\":\"bogus\",\"stickDeadzone\":12}");
    expect("unknown socd and deadzone", recomp_pc_settings_load(path, &before) &&
        at(before, "socd") == -1 && before[row("socd")].other == "bogus" &&
        at(before, "stickDeadzone") == -1 && before[row("stickDeadzone")].other == "12");

    // SOCD and Stick Deadzone export to RECOMP_SOCD and RECOMP_STICK_DEADZONE when unset.
    write(path, "{\"socd\":\"last\",\"stickDeadzone\":20}");
    unset("RECOMP_SOCD");
    unset("RECOMP_STICK_DEADZONE");
    recomp_pc_settings_export(path);
    expect("socd and deadzone export", env("RECOMP_SOCD") == "last" && env("RECOMP_STICK_DEADZONE") == "20");

    // Port rows are editable in Options PC SETTINGS and offline non-paused menus,
    // and read-only in Quick Settings (Pause/Sparring), frozen-scene overlays, and online.
    expect("options pc settings allows port swaps", recomp_pc_ports_editable(false, true, true, false));
    expect("offline non-paused menu allows port swaps", recomp_pc_ports_editable(false, false, false, false));
    expect("quick settings keeps ports read-only", !recomp_pc_ports_editable(false, false, true, false));
    expect("frozen-scene overlay keeps ports read-only", !recomp_pc_ports_editable(false, false, false, true));
    expect("online session keeps ports read-only", !recomp_pc_ports_editable(true, true, false, false));
    expect("online overlay keeps ports read-only", !recomp_pc_ports_editable(true, false, false, false));

    std::filesystem::remove_all(folder);

    // PC Settings navigation input: held/stuck sticks never fire or repeat on open.
    {
        using Key = RecompPcInput::Key;
        RecompPcInput input;
        const auto run = [&](std::uint32_t port, RecompInputGamepad *pad, std::uint16_t host, int frames) {
            std::uint16_t seen = 0u;
            for (int f = 0; f < frames; ++f) {
                input.samplePad(port, pad, true);
                input.sampleHost(host);
                seen |= input.takeFrameKeys();
            }
            return seen;
        };

        RecompInputGamepad stuck{};
        stuck.thumb_lx = stuck.thumb_ly = -32768;
        input.samplePad(0u, &stuck, false);
        input.open(0u);
        std::uint16_t wobble = 0u;
        for (int f = 0; f < 60; ++f) {
            stuck.thumb_lx = static_cast<std::int16_t>(-22000 + (f % 2) * 200);
            stuck.thumb_ly = static_cast<std::int16_t>(-22000 - (f % 2) * 200);
            wobble |= run(0u, &stuck, 0u, 1);
        }
        expect("stuck diagonal stick never fires or repeats", wobble == 0u);

        // D-pad presses, repeats after 30 frames then every 5, and stops on release despite the stuck stick.
        RecompInputGamepad dpad = stuck;
        dpad.buttons = Key::Down;
        expect("dpad presses alongside stuck stick", run(0u, &dpad, 0u, 1) == Key::Down);
        expect("no repeat before 30 frames", run(0u, &dpad, 0u, 29) == 0u);
        expect("repeats at frame 30", run(0u, &dpad, 0u, 1) == Key::Down);
        int repeats = 0;
        for (int f = 0; f < 10; ++f) repeats += run(0u, &dpad, 0u, 1) == Key::Down;
        expect("repeats every 5 frames", repeats == 2);
        expect("releasing dpad stops despite stuck stick", run(0u, &stuck, 0u, 40) == 0u);

        // Reopening while a key is held resets repeat and waits for a fresh press.
        expect("host key presses", run(0u, &stuck, Key::Down, 1) == Key::Down);
        (void)run(0u, &stuck, Key::Down, 35);
        input.close();
        input.open(Key::Down);
        expect("held key across reopen never repeats", run(0u, &stuck, Key::Down, 40) == 0u);
        (void)run(0u, &stuck, 0u, 1);
        expect("fresh press after reopen fires", run(0u, &stuck, Key::Down, 1) == Key::Down);
        expect("repeat delay resets on reopen", run(0u, &stuck, Key::Down, 29) == 0u);

        // Stick deadzone, hysteresis, single-axis output, disconnect, and hotplug baseline.
        RecompInputGamepad pad{};
        input.samplePad(1u, &pad, false);
        input.open(0u);
        pad.thumb_ly = -18000;
        pad.thumb_lx = 18000;
        expect("sub-threshold drift ignored", run(1u, &pad, 0u, 1) == 0u);
        pad.thumb_ly = -26000;
        pad.thumb_lx = 22000;
        expect("diagonal stick picks dominant axis only", run(1u, &pad, 0u, 1) == Key::Down);
        pad.thumb_ly = -16000;
        pad.thumb_lx = 16000;
        expect("hysteresis holds without re-firing", run(1u, &pad, 0u, 1) == 0u);
        pad.thumb_ly = -24000;
        pad.thumb_lx = 24000;
        expect("re-entering engage while held does not double-fire", run(1u, &pad, 0u, 1) == 0u);
        pad.thumb_ly = -14000;
        pad.thumb_lx = 26000;
        expect("rolling past switch margin changes axis", run(1u, &pad, 0u, 1) == Key::Right);

        (void)run(1u, &pad, 0u, 30);
        expect("disconnect stops repeat", run(1u, nullptr, 0u, 15) == 0u);
        expect("hotplug deflected stick never fires or repeats", run(1u, &pad, 0u, 40) == 0u);

        // Start+Back opens the page and stays held; a fresh Back closes it, though the game gets that late.
        constexpr std::uint16_t Start = 0x10u, Back = RecompPcInput::PadBack;
        const auto press = [&](std::uint16_t buttons, bool record, bool combination) {
            RecompInputGamepad p{};
            p.buttons = buttons;
            input.samplePad(2u, &p, record, combination);
            return p.buttons;
        };
        (void)press(0u, false, false);
        input.open(0u);
        expect("combination hides Back from the game", press(Start | Back, false, true) == Start);
        for (int f = 0; f < 20; ++f) (void)press(Start | Back, true, false);
        expect("held combination keeps the page open", input.takeFrameKeys() == 0u);
        (void)press(0u, true, false);
        expect("a Back tap closes the page, delayed for the game",
            press(Back, true, false) == 0u && input.takeFrameKeys() == Key::Close);
    }

    if (fails == 0) std::printf("pc settings: ok\n");
    return fails == 0 ? 0 : 1;
}
