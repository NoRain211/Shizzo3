/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc_settings.h"
#include "input_pulse_source.h"
#include "settings_file.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <system_error>

namespace {

constexpr RecompPcChoice OffOn[] = {{"Off", "false", "0"}, {"On", "true", "1"}};
constexpr RecompPcChoice Heights[] = {{"480p", "480"}, {"720p", "720"}, {"1080p", "1080"}, {"1440p", "1440"}, {"4K", "2160"}};
constexpr RecompPcChoice Samples[] = {{"Off", "1"}, {"2x", "2"}, {"4x", "4"}, {"8x", "8"}};
constexpr RecompPcChoice Sharpness[] = {{"Off", "off", "0"}, {"Low", "low", "0.3"}, {"Medium", "medium", "0.6"}, {"High", "high", "1"}};
constexpr RecompPcChoice Screens[] = {{"4:3", "4:3"}, {"16:9", "16:9"}, {"16:10", "16:10"}, {"Ultrawide", nullptr}};
constexpr RecompPcChoice HudShapes[] = {{"4:3", "false", "0"}, {"Stretched", "true", "1"}};
constexpr RecompPcChoice Waters[] = {{"Original", "false", "0"}, {"Enhanced", "true", "1"}};
constexpr RecompPcChoice DisplayModes[] = {{"Auto", "auto"}, {"Windowed", "windowed"}, {"Borderless", "borderless"}, {"Fullscreen", "fullscreen"}};
#ifdef _WIN32
constexpr RecompPcChoice Renderers[] = {{"Direct3D 11", "false"}, {"Vulkan", "true"}};
#endif
constexpr RecompPcChoice Volumes[] = {{"0", "0", "0"}, {"25", "25", "0.25"}, {"50", "50", "0.5"}, {"75", "75", "0.75"}, {"100", "100", "1"}};
constexpr RecompPcChoice Players[] = {{"Player 1", "0", "0"}, {"Player 2", "1", "1"}, {"Player 3", "2", "2"}, {"Player 4", "3", "3"}};
#ifndef RECOMP_DOA3_EUR_BINDINGS
constexpr RecompPcChoice KoReplays[] = {{"Original", "original", "0"}, {"Dynamic", "dynamic", "dynamic"}};
#endif
#define COLOUR(name, value) {name, value, value}
constexpr RecompPcChoice LifeBars[] = {COLOUR("Default", "default"), COLOUR("Red", "red"), COLOUR("Orange", "orange"),
    COLOUR("Gold", "gold"), COLOUR("Yellow", "yellow"), COLOUR("Lime", "lime"), COLOUR("Green", "green"),
    COLOUR("Teal", "teal"), COLOUR("Cyan", "cyan"), COLOUR("Sky", "sky"), COLOUR("Blue", "blue"),
    COLOUR("Indigo", "indigo"), COLOUR("Purple", "purple"), COLOUR("Magenta", "magenta"), COLOUR("Pink", "pink"),
    COLOUR("White", "white"), COLOUR("Silver", "silver"), COLOUR("Custom", "custom")};
#undef COLOUR

} // namespace

#define CHOICES(list) list, static_cast<int>(std::size(list))
using Page = RecompPcPage;
using Apply = RecompPcApply;
/* page, label, info (46 characters fit), key, variable, choices, fallback,
   text, launcher, offline, apply. */
const RecompPcSetting recomp_pc_settings[] = {
    {Page::Display, "Resolution", "480p opens in a window.", "height", "RECOMP_D3D_SCALE",
        CHOICES(Heights), 0, false, true, false, Apply::NextStart},
    {Page::Display, "Screen", "Wider 3D view. The HUD row shapes the rest.", "screen", "RECOMP_D3D_WIDESCREEN",
        CHOICES(Screens), 0, true, true, false, Apply::NextStart},
    {Page::Display, "HUD", "Stretched fills a wide screen, as on the Xbox.", "stretch_hud", "RECOMP_D3D_HUD_STRETCH",
        CHOICES(HudShapes), 0, false, true, false, Apply::NextStart},
    {Page::Display, "Display Mode", "F11 switches a window and fullscreen any time.", "display_mode", "RECOMP_D3D_DISPLAY_MODE",
        CHOICES(DisplayModes), 0, true, true, false, Apply::DisplayMode},
#ifdef _WIN32
    {Page::Display, "Renderer", "Vulkan may stutter less on some GPUs.", "vulkan", nullptr,
        CHOICES(Renderers), 0, false, true, false, Apply::NextStart},
    {Page::Display, "Variable Refresh", "For VRR displays. Direct3D 11 only.", "vrr", "RECOMP_D3D_VRR",
        CHOICES(OffOn), 0, false, false, false, Apply::NextStart},
#endif
    {Page::Graphics, "MSAA", "Smooths polygon edges.", "msaa", "RECOMP_D3D_MSAA",
        CHOICES(Samples), 0, false, true, false, Apply::NextStart},
#ifdef _WIN32
    {Page::Graphics, "SMAA", "Smooths every edge. Direct3D 11 only.", "smaa", "RECOMP_D3D_SMAA",
        CHOICES(OffOn), 0, false, true, false, Apply::NextStart},
#endif
    {Page::Graphics, "Sharpening", "AMD FidelityFX CAS.", "sharpen", "RECOMP_D3D_SHARPEN",
        CHOICES(Sharpness), 0, true, false, false, Apply::NextStart},
    {Page::Graphics, "Water", "Beach and forest. Original is the Xbox look.", "enhanced_water", "RECOMP_D3D_WATER",
        CHOICES(Waters), 1, false, true, false, Apply::NextStart},
    {Page::Audio, "Volume", "The master volume.", "volume", "RECOMP_AUDIO_GAIN",
        CHOICES(Volumes), 4, false, true, false, Apply::Volume},
    {Page::Gameplay, "Free Camera", "In a fight, F1 or a right stick click.", "free_camera", "RECOMP_FREE_CAMERA",
        CHOICES(OffOn), 0, false, true, true, Apply::FreeCamera},
    {Page::Gameplay, "Swimsuits", "Needs a DOAXBV disc, chosen in the launcher.", "swimsuits", nullptr,
        CHOICES(OffOn), 1, false, true, true, Apply::NextStart},
    {Page::Gameplay, "Start In Favorite", "Each fighter starts in her first favorite.", "swimsuit_start_favorite",
        "RECOMP_COSTUME_START_FAVORITE", CHOICES(OffOn), 0, false, true, true, Apply::NextStart},
    {Page::Gameplay, "Random CPU Costumes", "Story, Time Attack and Survival opponents.", "randomCpuCostumes",
        "RECOMP_CPU_RANDOM_COSTUME", CHOICES(OffOn), 0, false, false, true, Apply::CpuCostumes},
    {Page::Gameplay, "Random Stage First", "Stage Select opens on Random.", "randomStageDefault",
        "RECOMP_RANDOM_STAGE_DEFAULT", CHOICES(OffOn), 1, false, false, true, Apply::StageSelect},
    {Page::Gameplay, "Remember Picks", "Select screens open on your last picks.", "rememberPicks",
        "RECOMP_REMEMBER_PICKS", CHOICES(OffOn), 0, false, false, true, Apply::SelectMemory},
#ifndef RECOMP_DOA3_EUR_BINDINGS
    {Page::Gameplay, "KO Replay", "Dynamic replays the KO hit from three cameras.", "koReplay", "RECOMP_KO_REPLAY",
        CHOICES(KoReplays), 0, true, false, true, Apply::NextStart},
    {Page::Gameplay, "Menu Categories", "A shorter main menu; Up and Down pick a mode.", "titleCategories",
        "RECOMP_TITLE_CATEGORIES", CHOICES(OffOn), 0, false, false, true, Apply::NextStart},
#endif
    {Page::Hud, "Combo Damage", "Under the hit counter, outside Sparring.", "comboDamage", "RECOMP_COMBO_DAMAGE",
        CHOICES(OffOn), 1, false, false, true, Apply::ComboHud},
#ifndef RECOMP_DOA3_JP_BINDINGS
    {Page::Hud, "Critical Stun", "The stun left, shown on the life bar.", "criticalStun", "RECOMP_CRITICAL_STUN",
        CHOICES(OffOn), 1, false, false, true, Apply::ComboHud},
#endif
    {Page::Hud, "Life Bar", "Custom is launcher.json's lifeBarCustom.", "lifeBarColour", "RECOMP_LIFE_BAR_COLOUR",
        CHOICES(LifeBars), 0, true, false, true, Apply::ComboHud},
#ifndef RECOMP_DOA3_JP_BINDINGS
    {Page::Hud, "Frame Data", "Sparring: the last move's frames.", "frameData", "RECOMP_FRAME_DATA",
        CHOICES(OffOn), 0, false, false, true, Apply::FrameData},
    {Page::Hud, "Frame Meter", "Sparring: a block for each frame.", "frameMeter", "RECOMP_FRAME_METER",
        CHOICES(OffOn), 0, false, false, true, Apply::FrameData},
    {Page::Hud, "Hold Feedback", "Sparring: which hold an attack needed.", "holdFeedback", "RECOMP_HOLD_FEEDBACK",
        CHOICES(OffOn), 0, false, false, true, Apply::FrameData},
    {Page::Hud, "Skill Info", "Sparring: the last move's kind and priority.", "skillInfo", "RECOMP_SKILL_INFO",
        CHOICES(OffOn), 0, false, false, true, Apply::FrameData},
#endif
    {Page::Controllers, "Keyboard Plays", "The player the keyboard controls.", "keyboardPort", "RECOMP_KEYBOARD_PORT",
        CHOICES(Players), 0, false, false, true, Apply::KeyboardPort},
};
const std::size_t recomp_pc_setting_count = std::size(recomp_pc_settings);

namespace {

// A missing file reads as an empty one; false for one that is there but unreadable.
bool readEntries(const std::string &path, RecompSettingsEntries *entries)
{
    std::error_code error;
    if (!std::filesystem::exists(path, error)) return !error;
    std::string content;
    return recomp_settings_read(path, &content) && recomp_settings_parse(content, entries);
}

RecompPcValue valueOf(const RecompPcSetting &setting, const RecompSettingsEntries &entries)
{
    RecompPcValue value;
    value.choice = setting.fallback;
    const std::string *found = recomp_settings_find(entries, setting.key);
    if (found == nullptr) {
        // Settings saved before 16:10 hold a widescreen flag.
        const std::string *wide = recomp_settings_find(entries, "widescreen");
        if (std::string(setting.key) == "screen" && wide != nullptr && *wide == "true") value.choice = 1;
        return value;
    }
    std::string text = *found;
    const bool isText = recomp_settings_string(*found, &text);
    for (int i = 0; i < setting.count; ++i) {
        const char *choice = setting.choices[i].value;
        if (choice == nullptr ? isText : isText == setting.text && text == choice) {
            value.choice = i;
            return value;
        }
    }
    value.choice = -1;
    value.other = text;
    return value;
}

} // namespace

bool recomp_pc_settings_load(const std::string &path, RecompPcValues *values)
{
    RecompSettingsEntries entries;
    const bool usable = readEntries(path, &entries);
    if (!usable) entries.clear();
    values->clear();
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i) values->push_back(valueOf(recomp_pc_settings[i], entries));
    return usable;
}

bool recomp_pc_settings_save(const std::string &path, const RecompPcValues &saved, const RecompPcValues &values,
    const std::string &ultrawide)
{
    RecompSettingsEntries entries;
    if (!readEntries(path, &entries)) return false; // never overwrite what we cannot read
    bool changed = false;
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i) {
        const int choice = values[i].choice;
        if (choice < 0 || choice == saved[i].choice) continue;
        const char *text = recomp_pc_settings[i].choices[choice].value;
        const std::string value = text != nullptr ? text : ultrawide;
        recomp_settings_put(&entries, recomp_pc_settings[i].key, recomp_pc_settings[i].text ? "\"" + value + "\"" : value);
        changed = true;
    }
    return !changed || recomp_settings_write(path, entries);
}

void recomp_pc_settings_set_env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

int recomp_pc_setting_started(const RecompPcSetting &setting, const RecompPcValue &saved)
{
    const char *value = setting.env != nullptr ? std::getenv(setting.env) : nullptr;
    for (int i = 0; value != nullptr && i < setting.count; ++i)
        if (setting.choices[i].env != nullptr && std::string(value) == setting.choices[i].env) return i;
    return saved.choice;
}

void recomp_pc_settings_export(const std::string &path)
{
    RecompSettingsEntries entries;
    if (!readEntries(path, &entries)) return;
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i) {
        const RecompPcSetting &setting = recomp_pc_settings[i];
        if (setting.launcher || recomp_settings_find(entries, setting.key) == nullptr ||
            std::getenv(setting.env) != nullptr) continue;
        const int choice = valueOf(setting, entries).choice;
        if (choice >= 0) recomp_pc_settings_set_env(setting.env, setting.choices[choice].env);
    }
    const std::string *custom = recomp_settings_find(entries, "lifeBarCustom");
    std::string colour;
    if (custom != nullptr && recomp_settings_string(*custom, &colour) && std::getenv("RECOMP_LIFE_BAR_CUSTOM") == nullptr)
        recomp_pc_settings_set_env("RECOMP_LIFE_BAR_CUSTOM", colour.c_str());
}

namespace {

constexpr std::uint16_t PadBackBit = 0x20u;
constexpr std::uint16_t DirectionMask = RECOMP_PC_KEY_UP | RECOMP_PC_KEY_DOWN | RECOMP_PC_KEY_LEFT | RECOMP_PC_KEY_RIGHT;

std::uint16_t buttonKeysOf(const RecompInputGamepad &pad)
{
    std::uint16_t keys = static_cast<std::uint16_t>(pad.buttons & 0x0fu);
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_A)) keys |= RECOMP_PC_KEY_CONFIRM;
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_B) || (pad.buttons & PadBackBit) != 0u) keys |= RECOMP_PC_KEY_CLOSE;
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_WHITE)) keys |= RECOMP_PC_KEY_PREVIOUS;
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_BLACK)) keys |= RECOMP_PC_KEY_NEXT;
    return keys;
}

/* Single dominant stick direction with hysteresis around DOA3's 0x5000 stick
   threshold so drifting or diagonal sticks never chatter or fire two axes. */
std::uint16_t stickDirection(std::int16_t lx, std::int16_t ly, std::uint16_t previous)
{
    constexpr int Engage = 20480;
    constexpr int Release = 12288;
    constexpr int SwitchMargin = 4096;
    const int ax = std::abs(static_cast<int>(lx));
    const int ay = std::abs(static_cast<int>(ly));
    const bool keep = (previous == RECOMP_PC_KEY_UP && ly > Release) ||
        (previous == RECOMP_PC_KEY_DOWN && ly < -Release) ||
        (previous == RECOMP_PC_KEY_LEFT && lx < -Release) ||
        (previous == RECOMP_PC_KEY_RIGHT && lx > Release);
    if (keep) {
        if ((previous == RECOMP_PC_KEY_UP || previous == RECOMP_PC_KEY_DOWN) &&
            ax > Engage && ax > ay + SwitchMargin)
            return lx < 0 ? RECOMP_PC_KEY_LEFT : RECOMP_PC_KEY_RIGHT;
        if ((previous == RECOMP_PC_KEY_LEFT || previous == RECOMP_PC_KEY_RIGHT) &&
            ay > Engage && ay > ax + SwitchMargin)
            return ly > 0 ? RECOMP_PC_KEY_UP : RECOMP_PC_KEY_DOWN;
        return previous;
    }
    if (ay >= ax && ay > Engage) return ly > 0 ? RECOMP_PC_KEY_UP : RECOMP_PC_KEY_DOWN;
    if (ax > ay && ax > Engage) return lx < 0 ? RECOMP_PC_KEY_LEFT : RECOMP_PC_KEY_RIGHT;
    return 0u;
}

} // namespace

void RecompPcInput::open(std::uint16_t hostKeysNow)
{
    pressed = 0u;
    repeat = 0u;
    hostHeld = hostKeysNow;
    hostActive = 0u;
    std::fill(std::begin(buttonsActive), std::end(buttonsActive), 0u);
    std::fill(std::begin(stickActive), std::end(stickActive), 0u);
}

void RecompPcInput::close()
{
    pressed = 0u;
    repeat = 0u;
    hostActive = 0u;
    std::fill(std::begin(buttonsActive), std::end(buttonsActive), 0u);
    std::fill(std::begin(stickActive), std::end(stickActive), 0u);
}

void RecompPcInput::samplePad(std::uint32_t port, const RecompInputGamepad *pad, bool isOpen, bool leave)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    if (pad == nullptr) {
        present[port] = false;
        buttonsHeld[port] = buttonsActive[port] = 0u;
        stickHeld[port] = stickActive[port] = 0u;
        return;
    }
    const std::uint16_t buttons = buttonKeysOf(*pad);
    const std::uint16_t stick = stickDirection(pad->thumb_lx, pad->thumb_ly, stickHeld[port]);
    if (isOpen) {
        if (leave) {
            pressed |= RECOMP_PC_KEY_LEAVE;
        } else if (present[port]) {
            const std::uint16_t bEdges = static_cast<std::uint16_t>(buttons & ~buttonsHeld[port]);
            const std::uint16_t sEdges = static_cast<std::uint16_t>(stick & ~stickHeld[port]);
            pressed |= static_cast<std::uint16_t>(bEdges | sEdges);
            buttonsActive[port] = static_cast<std::uint16_t>((buttonsActive[port] | bEdges) & buttons);
            stickActive[port] = static_cast<std::uint16_t>((stickActive[port] | sEdges) & stick);
        }
    }
    present[port] = true;
    buttonsHeld[port] = buttons;
    stickHeld[port] = stick;
}

void RecompPcInput::sampleHost(std::uint16_t hostKeysNow)
{
    const std::uint16_t edges = static_cast<std::uint16_t>(hostKeysNow & ~hostHeld);
    pressed |= edges;
    hostActive = static_cast<std::uint16_t>((hostActive | edges) & hostKeysNow);
    hostHeld = hostKeysNow;
}

std::uint16_t RecompPcInput::takeFrameKeys()
{
    std::uint16_t down = hostActive;
    for (unsigned i = 0u; i < RECOMP_INPUT_PORT_COUNT; ++i)
        down |= static_cast<std::uint16_t>(buttonsActive[i] | stickActive[i]);
    std::uint16_t keys = pressed;
    pressed = 0u;
    // A held direction repeats as in the game's menus: after 30 frames, then every 5.
    const std::uint16_t directions = static_cast<std::uint16_t>(down & DirectionMask);
    if (directions == 0u || (keys & directions) != 0u) repeat = 0u;
    else if (++repeat >= 30u && repeat % 5u == 0u) keys |= directions;
    return keys;
}
