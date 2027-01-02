/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc_settings_menu.h"
#include "pc_settings.h"
#include "pc_settings_input.h"

#include "combo_hud.h"
#include "costume_inject.h"
#include "cpu_costume.h"
#include "d3d_frame_adapter.h"
#include "d3d_presenter.h"
#include "dsound_api_adapter.h"
#include "frame_data_doa3.h"
#include "free_camera_adapter.h"
#include "game_state.h"
#include "hud_text.h"
#include "input_host_win32.h"
#include "input_keyboard_win32.h"
#include "input_pulse_source.h"
#include "menu_settings.h"
#include "netplay_menu.h"
#include "overlay.h"
#include "quit_prompt.h"
#include "scene_freeze_adapter.h"
#include "select_memory.h"
#include "stage_select.h"
#include "widescreen.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

// Where the launchers keep it; they start the runner beside private/.
const char *const File = "private/launcher.json";
const char *const PageNames[] = {"DISPLAY", "GRAPHICS", "AUDIO", "GAMEPLAY", "HUD", "CONTROLLERS"};
const char *const PageInfo[] = {"The window, the picture's shape and the renderer.", "Smoothing, sharpening and water.",
    "The sound's volume.", "Costumes, cameras, replays and the select screens.",
    "The life bars and the readouts of a fight.", "Who plays with what."};
constexpr int Pages = static_cast<int>(RecompPcPage::Count);

using Key = RecompPcInput::Key;
constexpr std::uint16_t Start = 0x10u, Back = RecompPcInput::PadBack; // the pad's own bits
constexpr std::uint32_t White = 0xffffffffu, Gray = 0xffa8a8b0u, Yellow = 0xffffd040u;
constexpr std::uint32_t MoveSound = 0x23u, ConfirmSound = 0x24u, BackSound = 0x29u;

/* The page in the game's 720 x 480 menu space: the categories in a column on
   the left, the chosen one's settings beside them. In Options the columns are
   the game's own; elsewhere they are Sparring's menu. */
struct Layout {
    int listX, listWidth, labelX, labelWidth, valueX, valueWidth, top, step, height;
};
constexpr Layout OptionsLayout{84, 170, 266, 211, 480, 196, 0x5d, 26, 20};
constexpr Layout MenuLayout{42, 160, 214, 232, 454, 224, 100, 30, 24};
constexpr int NoteX = 42, NoteY = 402, InfoX = 174, InfoY = 437;

struct {
    RecompPcSettingsMode mode = RECOMP_PC_SETTINGS_OFF;
    void (*samplePads)() = nullptr;
    bool open = false, froze = false, sampled = false;
    bool options = false;        // opened from Options
    bool paused = false;         // opened from a menu over a fight that already waits
    unsigned sinceNative = 0u;   // presents since the game's own drawing last held the page
    std::uint32_t sound = 0u;    // for the next native frame, which runs in the game
    bool usable = true; // launcher.json could be read
    bool saveFailed = false;
    std::string message;
    RecompPcValues saved, values;
    std::vector<int> running;  // the choice each setting has in the running game
    int page = 0, row = -1;    // row -1 is the category list
    RecompPcInput input;
    bool latched[RECOMP_INPUT_PORT_COUNT] = {}, startHeld[RECOMP_INPUT_PORT_COUNT] = {}, openKeyHeld = false;
    float mouseX = -1.0f, mouseY = -1.0f;
    RecompSceneFreezeFrameHook freezeHook = nullptr;
} menu;

// The keyboard's own keys work whatever private/keyboard.json binds, and whichever player has the keyboard.
std::uint16_t hostKeys()
{
    std::uint16_t keys = 0u;
    const auto key = [&keys](RecompInputHostKey host, Key as) { if (recomp_input_host_key(host)) keys |= as; };
    key(RECOMP_INPUT_HOST_KEY_UP, Key::Up);
    key(RECOMP_INPUT_HOST_KEY_DOWN, Key::Down);
    key(RECOMP_INPUT_HOST_KEY_LEFT, Key::Left);
    key(RECOMP_INPUT_HOST_KEY_RIGHT, Key::Right);
    key(RECOMP_INPUT_HOST_KEY_RETURN, Key::Confirm);
    key(RECOMP_INPUT_HOST_KEY_ESCAPE, Key::Close);
    key(RECOMP_INPUT_HOST_KEY_PAGE_UP, Key::Previous);
    key(RECOMP_INPUT_HOST_KEY_PAGE_DOWN, Key::Next);
    return keys;
}

struct Row {
    int setting = -1; // index into recomp_pc_settings[], or -1 for Port 1-4
    int port = -1;    // 0..3 for Port 1-4, or -1 for a setting
};

bool portsEditable()
{
    return recomp_pc_ports_editable(menu.mode == RECOMP_PC_SETTINGS_ONLINE, menu.options, menu.paused, menu.froze);
}

int settingIndex(RecompPcApply applyKind)
{
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i)
        if (recomp_pc_settings[i].apply == applyKind) return static_cast<int>(i);
    return -1;
}

std::string portValue(int port)
{
    char name[RECOMP_CONTROLLER_NAME_MAX + 1] = {};
    const std::uint32_t p = static_cast<std::uint32_t>(port);
    if (recomp_input_host_pad_name(p, name) && name[0] != '\0') return name;
    if (recomp_input_host_pad_connected(p)) return "Controller";
    if (recomp_input_host_keyboard_port() == p) return "Keyboard";
    return "None";
}

std::vector<Row> rowsOf(int page)
{
    std::vector<Row> rows;
    if (page == static_cast<int>(RecompPcPage::Controllers)) {
        for (int port = 0; port < static_cast<int>(RECOMP_INPUT_PORT_COUNT); ++port)
            rows.push_back(Row{-1, port});
    }
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i)
        if (recomp_pc_settings[i].page == static_cast<RecompPcPage>(page) &&
            !(menu.mode == RECOMP_PC_SETTINGS_ONLINE && recomp_pc_settings[i].offline))
            rows.push_back(Row{static_cast<int>(i), -1});
    return rows;
}

// Online leaves some pages without rows; they have no tab.
std::vector<int> shownPages()
{
    std::vector<int> pages;
    for (int page = 0; page < Pages; ++page)
        if (!rowsOf(page).empty()) pages.push_back(page);
    return pages;
}

// The monitor's own shape when it is wider than 16:9 (at most the runtime's 4:1), else 21:9, as the launchers save it.
std::string ultrawideShape()
{
    int width = 0, height = 0;
#ifdef _WIN32
    width = GetSystemMetrics(SM_CXSCREEN);
    height = GetSystemMetrics(SM_CYSCREEN);
#else
    if (const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay())) {
        width = mode->w;
        height = mode->h;
    }
#endif
    return width * 9 > height * 16 ? std::to_string(std::min(width, height * 4)) + ":" + std::to_string(height) : "64:27";
}

// While the scene is frozen the game stops polling, so the page samples the pads itself.
void frozenFrame(std::uint32_t)
{
    if (!menu.sampled && menu.samplePads != nullptr) menu.samplePads();
    menu.sampled = false;
}

void takeFrozenFrames() { menu.freezeHook = recomp_scene_freeze_set_frame_hook(frozenFrame); }

/* Gives the running game a changed choice; false when it waits for the next
   start. Offline only, but for this PC's own settings. */
bool apply(const RecompPcSetting &setting, int choice)
{
    const char *env = setting.choices[choice].env;
    // Live FPS updates the presenter atomic directly; avoid mutating the process
    // environment while the render worker thread may be running.
    if (setting.apply != RecompPcApply::NextStart && setting.apply != RecompPcApply::Fps && env != nullptr) {
        recomp_pc_settings_set_env(setting.env, env);
    }
    switch (setting.apply) {
    case RecompPcApply::NextStart: break;
    case RecompPcApply::Volume: return recomp_dsound_set_master_gain(std::strtof(env, nullptr));
    case RecompPcApply::DisplayMode:
        if (choice == 0) return false; // Auto is the window's rule at its start
        recomp_d3d_presenter_set_display_mode(static_cast<unsigned>(choice - 1));
        return true;
    case RecompPcApply::Fps:
        recomp_d3d_presenter_set_fps(static_cast<uint32_t>(std::strtoul(env, nullptr, 10)));
        return true;
    case RecompPcApply::KeyboardPort:
        recomp_input_host_set_keyboard_port(static_cast<std::uint32_t>(choice));
        return true;
    case RecompPcApply::Socd:
        recomp_input_host_set_socd(static_cast<unsigned>(choice));
        return true;
    case RecompPcApply::StickDeadzone:
        recomp_input_host_set_stick_deadzone(static_cast<unsigned>(std::strtoul(env, nullptr, 10)));
        return true;
    case RecompPcApply::FreeCamera:
        recomp_free_camera_install(false);
        if (menu.froze) takeFrozenFrames();
        return true;
    case RecompPcApply::CpuCostumes: recomp_cpu_costume_install(false); return true;
    case RecompPcApply::StageSelect: recomp_stage_select_install(false); return true;
    case RecompPcApply::SelectMemory: recomp_select_memory_install("private/last-picks.json", false); return true;
    case RecompPcApply::ComboHud: recomp_combo_hud_install(false); return true;
    case RecompPcApply::FrameData: recomp_frame_data_doa3_install(false); return true;
    }
    return false;
}

const Layout &layout() { return menu.options ? OptionsLayout : MenuLayout; }

void drawNative();

/* Last among the frame's draws: the page drops what was queued before it. */
void holdNative()
{
    recomp_hud_text_remove_draw(drawNative);
    if (menu.open && menu.mode == RECOMP_PC_SETTINGS_OFFLINE) recomp_hud_text_add_draw(drawNative);
}

void change(const Row &row, int step)
{
    if (row.port >= 0) {
        if (!portsEditable()) return;
        const std::uint32_t kbPort = recomp_input_host_step_port(static_cast<std::uint32_t>(row.port), step > 0);
        const int kb = settingIndex(RecompPcApply::KeyboardPort);
        if (kb >= 0 && kbPort < static_cast<std::uint32_t>(recomp_pc_settings[kb].count)) {
            menu.values[kb].choice = static_cast<int>(kbPort);
            menu.running[kb] = static_cast<int>(kbPort);
            const char *env = recomp_pc_settings[kb].choices[kbPort].env;
            if (env != nullptr) recomp_pc_settings_set_env(recomp_pc_settings[kb].env, env);
        }
        menu.sound = MoveSound;
        return;
    }
    const int index = row.setting;
    const RecompPcSetting &setting = recomp_pc_settings[index];
    int &choice = menu.values[index].choice;
    choice = choice < 0 ? (step > 0 ? 0 : setting.count - 1) : (choice + step + setting.count) % setting.count;
    if (apply(setting, choice)) menu.running[index] = choice;
    menu.sound = MoveSound;
    holdNative(); // an applied readout may have joined the frame's draws after the page
}

bool save()
{
    if (!recomp_pc_settings_save(File, menu.saved, menu.values, ultrawideShape())) return false;
    menu.saved = menu.values;
    return true;
}

void showPage(int step)
{
    const std::vector<int> pages = shownPages();
    const int count = static_cast<int>(pages.size());
    const int at = static_cast<int>(std::find(pages.begin(), pages.end(), menu.page) - pages.begin());
    menu.page = pages[(at + step + count) % count];
    if (menu.row >= 0) menu.row = 0;
    menu.sound = MoveSound;
}

/* options is Options' own row; paused, a menu over a fight that already waits. */
void openPage(bool options, bool paused)
{
    menu.usable = recomp_pc_settings_load(File, &menu.saved);
    menu.saveFailed = false;
    menu.values = menu.saved;
    // The first visit finds what the game started with; later ones keep what it runs with.
    if (menu.running.empty())
        for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i)
            menu.running.push_back(recomp_pc_setting_started(recomp_pc_settings[i], menu.saved[i]));
    menu.message = menu.usable ? "" : "PRIVATE/LAUNCHER.JSON IS NOT VALID. NOTHING IS SAVED.";
    menu.open = true;
    menu.options = options;
    menu.paused = paused;
    menu.sinceNative = 0u;
    menu.sound = 0u;
    menu.input.open(hostKeys());
    menu.mouseX = menu.mouseY = -1.0f;
    const std::vector<int> pages = shownPages();
    if (!pages.empty() && std::find(pages.begin(), pages.end(), menu.page) == pages.end())
        menu.page = pages.front();
    menu.row = -1;
    holdNative();
    menu.froze = menu.mode == RECOMP_PC_SETTINGS_OFFLINE && !options && !paused && recomp_game_fight_shown() &&
        !recomp_game_attract_demo();
    if (menu.froze) {
        takeFrozenFrames();
        recomp_scene_freeze_set(true);
    }
}

void closePage()
{
    menu.open = false;
    menu.input.close();
    holdNative();
    std::fill(std::begin(menu.latched), std::end(menu.latched), true);
    if (menu.froze) {
        recomp_scene_freeze_set(false);
        recomp_scene_freeze_set_frame_hook(menu.freezeHook);
        menu.froze = false;
    }
}

// Saves and closes; a save that failed keeps the page up once, to say so. Leaving again tries once more.
void leavePage()
{
    if (menu.usable && !save() && !menu.saveFailed) {
        menu.saveFailed = true;
        menu.message = "COULD NOT SAVE. LEAVE AGAIN TO RETRY AND CLOSE.";
        return;
    }
    closePage();
}

/* The pointer in the page's space: the picture sits centered in the window
   at its own shape. The page's 720 units span the picture's 4:3 center, or
   its whole width with RECOMP_D3D_HUD_STRETCH. A click counts where it was
   pressed; the pointer may have moved on since. */
bool pointer(float *x, float *y, bool *clicked)
{
    float px, py, width, height, clickX, clickY;
    *clicked = recomp_input_keyboard_take_click(&clickX, &clickY);
    unsigned w = 4u, h = 3u;
    if (!recomp_input_host_pointer(&px, &py, &width, &height)) return false;
    if (*clicked) { px = clickX; py = clickY; }
    if (!recomp_widescreen(&w, &h)) { w = 4u; h = 3u; }
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const float shownWidth = std::min(width, height * aspect), shownHeight = shownWidth / aspect;
    *x = 360.0f + (px - width * 0.5f) * 540.0f * recomp_overlay_display_aspect() / shownWidth;
    *y = 240.0f + (py - height * 0.5f) * 480.0f / shownHeight;
    return true;
}

// Moving the pointer picks a row; a click acts on what is under it.
void mouse()
{
    float x, y;
    bool clicked;
    if (!pointer(&x, &y, &clicked)) return;
    const bool first = menu.mouseX < 0.0f, moved = std::fabs(x - menu.mouseX) + std::fabs(y - menu.mouseY) > 1.0f;
    const bool click = clicked && !first; // one from before the page opened is not for it
    if (moved) { menu.mouseX = std::max(x, 0.0f); menu.mouseY = y; }
    if (first || !(moved || click)) return;
    const Layout &at = layout();
    const std::vector<Row> rows = rowsOf(menu.page);
    const std::vector<int> pages = shownPages();
    const int line = static_cast<int>(std::floor((y - static_cast<float>(at.top)) / static_cast<float>(at.step)));
    if (x >= at.labelX && x < at.valueX + at.valueWidth && line >= 0 && line < static_cast<int>(rows.size())) {
        menu.row = line;
        if (click) change(rows[line], x >= at.valueX && x < at.valueX + at.valueWidth / 2 ? -1 : 1);
    } else if (click && x >= at.listX && x < at.listX + at.listWidth && line >= 0 && line < static_cast<int>(pages.size())) {
        if (menu.page != pages[line]) menu.sound = MoveSound;
        menu.page = pages[line];
        menu.row = -1;
    } else if (click && y >= NoteY - 12) {
        leavePage();
    }
}

void update()
{
    const std::uint16_t keys = menu.input.takeFrameKeys();
    if ((keys & Key::Leave) || ((keys & Key::Close) && menu.row < 0)) {
        menu.sound = BackSound;
        leavePage();
        return;
    }
    if (keys & Key::Close) {
        menu.row = -1;
        menu.sound = BackSound;
        return;
    }
    if (keys & Key::Previous) showPage(-1);
    if (keys & Key::Next) showPage(1);
    const std::vector<Row> rows = rowsOf(menu.page);
    if (menu.row < 0) { // in the categories
        if (keys & (Key::Up | Key::Down)) showPage((keys & Key::Up) ? -1 : 1);
        else if (keys & (Key::Right | Key::Confirm)) {
            menu.row = 0;
            menu.sound = ConfirmSound;
        }
    } else {
        const int count = static_cast<int>(rows.size());
        if (keys & (Key::Up | Key::Down)) {
            menu.row = (menu.row + ((keys & Key::Up) ? count - 1 : 1)) % count;
            menu.sound = MoveSound;
        } else if (keys & (Key::Left | Key::Right | Key::Confirm)) {
            change(rows[menu.row], (keys & Key::Left) ? -1 : 1);
        }
    }
    mouse();
}

bool waits(int index) { return menu.values[index].choice != menu.running[index]; }

/* One layout, two ways to draw it: the game's plates and lettering, or the
   runner's overlay where the game draws no 2D pass (movies, loading) or its
   memory must stay the peer's (online). */
bool native;

void plate(int x, int y, int width, bool selected)
{
    if (native) recomp_menu_page_plate(x, y, width, selected);
    else recomp_overlay_rect(static_cast<float>(x) / 1.125f, static_cast<float>(y), static_cast<float>(width) / 1.125f,
        static_cast<float>(layout().height), selected ? 0xf01c5cc8u : 0x90000000u);
}

// y is the middle of the line.
void text(int x, int y, RecompHudTextAlign align, float scale, std::uint32_t color, const char *line)
{
    if (native) {
        const RecompHudTextStyle style{scale, color, static_cast<std::uint8_t>(align), RECOMP_HUD_TEXT_MIDDLE};
        recomp_hud_text_draw(line, x, y, &style);
        return;
    }
    const float size = scale * 1.75f, width = recomp_overlay_text_width(line, size);
    const float left = static_cast<float>(x) / 1.125f - width * 0.5f * static_cast<float>(align);
    recomp_overlay_text(left, static_cast<float>(y) - 3.5f * size, size, color, line);
}

void draw()
{
    const Layout &at = layout();
    const std::vector<int> pages = shownPages();
    const std::vector<Row> rows = rowsOf(menu.page);
    const int middle = at.height / 2 + 2; // the lettering's own rows sit high
    const bool inList = menu.row < 0;
    const bool editablePorts = portsEditable();
    if (!menu.options) text(360, 63, RECOMP_HUD_TEXT_CENTRE, 1.3f, White, "PC SETTINGS");
    for (std::size_t i = 0u; i < pages.size(); ++i) {
        const int y = at.top + at.step * static_cast<int>(i);
        const bool current = pages[i] == menu.page;
        plate(at.listX, y, at.listWidth, current && inList);
        text(at.listX + at.listWidth - 8, y + middle, RECOMP_HUD_TEXT_RIGHT, 0.85f, current ? White : Gray,
            PageNames[pages[i]]);
    }
    for (std::size_t i = 0u; i < rows.size(); ++i) {
        const Row &row = rows[i];
        const bool current = static_cast<int>(i) == menu.row;
        const int y = at.top + at.step * static_cast<int>(i);
        plate(at.labelX, y, at.labelWidth, current);
        plate(at.valueX, y, at.valueWidth, current);
        if (row.port >= 0) {
            const std::string label = "Port " + std::to_string(row.port + 1);
            const std::string name = portValue(row.port);
            text(at.labelX + at.labelWidth - 8, y + middle, RECOMP_HUD_TEXT_RIGHT, 0.85f, current ? White : Gray,
                label.c_str());
            text(at.valueX + at.valueWidth / 2, y + middle, RECOMP_HUD_TEXT_CENTRE, 0.85f,
                current ? White : Gray, name.c_str());
            if (current && editablePorts) {
                text(at.valueX + 8, y + middle, RECOMP_HUD_TEXT_LEFT, 0.85f, White, "<");
                text(at.valueX + at.valueWidth - 8, y + middle, RECOMP_HUD_TEXT_RIGHT, 0.85f, White, ">");
            }
            continue;
        }
        const RecompPcSetting &setting = recomp_pc_settings[row.setting];
        const RecompPcValue &value = menu.values[row.setting];
        const std::string name = value.choice >= 0 ? setting.choices[value.choice].name : value.other.substr(0u, 14u);
        text(at.labelX + at.labelWidth - 8, y + middle, RECOMP_HUD_TEXT_RIGHT, 0.85f, current ? White : Gray, setting.label);
        text(at.valueX + at.valueWidth / 2, y + middle, RECOMP_HUD_TEXT_CENTRE, 0.85f,
            waits(row.setting) ? Yellow : current ? White : Gray, name.c_str());
        if (current) {
            text(at.valueX + 8, y + middle, RECOMP_HUD_TEXT_LEFT, 0.85f, White, "<");
            text(at.valueX + at.valueWidth - 8, y + middle, RECOMP_HUD_TEXT_RIGHT, 0.85f, White, ">");
        }
    }

    const Row *const activeRow = inList ? nullptr : &rows[menu.row];
    const bool isPort = activeRow != nullptr && activeRow->port >= 0;
    const RecompPcSetting *const setting = activeRow == nullptr || isPort ? nullptr : &recomp_pc_settings[activeRow->setting];
    const char *const info = isPort
        ? (editablePorts ? "Left/Right swaps the device on this port."
                         : "Read-only here. Change in Options PC SETTINGS.")
        : setting != nullptr ? setting->info : PageInfo[menu.page];
    text(InfoX, InfoY, RECOMP_HUD_TEXT_LEFT, 0.9f, White, info);
    const bool later = setting != nullptr && (waits(activeRow->setting) || setting->apply == RecompPcApply::NextStart);
    if (!menu.message.empty()) text(NoteX, NoteY, RECOMP_HUD_TEXT_LEFT, 0.8f, Yellow, menu.message.c_str());
    else if (later) text(NoteX, NoteY, RECOMP_HUD_TEXT_LEFT, 0.8f, Yellow, "Applies the next time the game starts");
    if (menu.options && native) return; // Options draws its own prompts
    const RecompInputPromptMode prompts = recomp_input_host_prompt_mode();
    text(678, NoteY, RECOMP_HUD_TEXT_RIGHT, 0.8f, Gray,
        prompts == RECOMP_INPUT_PROMPT_KEYBOARD ? "Enter: Select   Esc: Back"
        : prompts == RECOMP_INPUT_PROMPT_PLAYSTATION ? "Cross: Select   Circle: Back"
        : "A: Select   B: Back");
}

// Runs in the game, at the end of its frame's 2D drawing.
void drawNative()
{
    if (!menu.open || !recomp_hud_text_ready() || !recomp_menu_page_begin(menu.options)) return;
    native = true;
    draw();
    native = false;
    recomp_menu_page_end();
    menu.sinceNative = 0u;
    if (menu.sound != 0u) recomp_menu_page_sound(menu.sound);
    menu.sound = 0u;
}

void onOverlay(const RecompD3dPresenterTarget *target)
{
    if (!menu.open) return;
    update();
    if (!menu.open || ++menu.sinceNative <= 3u) return;
    menu.sound = 0u;
    recomp_overlay_rect(-1000.0f, 0.0f, 2640.0f, 480.0f, 0xe0000000u);
    draw();
    recomp_overlay_submit(target, recomp_overlay_display_aspect());
}

/* Other host screens that own the pads, and a camera or scene the player
   already holds, come first. */
bool canOpen()
{
    return !recomp_quit_prompt_open() && !recomp_netplay_menu_open() &&
        !recomp_costume_inject_menu_open() && !recomp_free_camera_flying() && !recomp_scene_freeze_active();
}

// A confirm on the runner's row in one of the game's menus.
void openFromMenu(bool options)
{
    if (!menu.open && canOpen()) openPage(options, true);
}

} // namespace

void recomp_pc_settings_menu_install(RecompPcSettingsMode mode, void (*sample_pads)(void))
{
    static bool registered;
    if (!registered) {
        registered = true;
        // A window closed with the page up keeps its changes.
        std::atexit([] { if (menu.open && menu.usable) (void)save(); });
    }
    if (menu.open) { // a session's start or end took the game away
        if (menu.usable) (void)save();
        closePage();
    }
    menu.mode = mode;
    menu.samplePads = sample_pads;
    menu.input = RecompPcInput{};
    std::fill(std::begin(menu.latched), std::end(menu.latched), false);
    std::fill(std::begin(menu.startHeld), std::end(menu.startHeld), false);
    menu.openKeyHeld = false;
    recomp_menu_settings_install(mode == RECOMP_PC_SETTINGS_OFFLINE, openFromMenu);
    recomp_d3d_overlay_hooks[RECOMP_D3D_OVERLAY_PC_SETTINGS] = onOverlay;
}

void recomp_pc_settings_menu_filter(std::uint32_t port, RecompInputGamepad *pad)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    if (pad != nullptr) menu.sampled = true;
    if (menu.mode == RECOMP_PC_SETTINGS_OFF) return;
    bool toggle = false;
    if (pad != nullptr) {
        const bool start = (pad->buttons & Start) != 0u;
        // Back that closed the page does not open it again with a late Start.
        toggle = start && !menu.startHeld[port] && (pad->buttons & Back) != 0u && !menu.latched[port];
        menu.startHeld[port] = start;
    } else {
        menu.latched[port] = menu.startHeld[port] = false;
    }
    const bool combination = toggle;
    if (port == 0u) { // sampled every frame, whatever is plugged in
        const bool key = recomp_input_host_key(RECOMP_INPUT_HOST_KEY_F4);
        toggle = toggle || (key && !menu.openKeyHeld);
        menu.openKeyHeld = key;
    }
    const bool wasOpen = menu.open;
    if (wasOpen && toggle) menu.input.pressed |= Key::Leave;
    else if (!wasOpen && toggle && canOpen()) openPage(false, false);
    if (port == 0u && wasOpen && !toggle) menu.input.sampleHost(hostKeys());
    menu.input.samplePad(port, pad, wasOpen && !toggle, combination);
    if (pad == nullptr) return;
    // A Back the page took, such as the one that closed it, never reaches the game late.
    if (menu.open || menu.latched[port]) menu.input.backWait[port] = 0u;
    if (menu.open) {
        *pad = RecompInputGamepad{};
    } else if (menu.latched[port]) {
        bool idle = pad->buttons == 0u;
        for (unsigned i = 0u; i < RECOMP_INPUT_ANALOG_BUTTON_COUNT; ++i) idle = idle && !recomp_input_analog_down(pad, i);
        if (idle) menu.latched[port] = false;
        else *pad = RecompInputGamepad{};
    }
}

bool recomp_pc_settings_menu_open(void)
{
    return menu.open;
}
