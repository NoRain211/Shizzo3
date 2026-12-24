/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc_settings_menu.h"
#include "pc_settings.h"

#include "combo_hud.h"
#include "costume_inject.h"
#include "cpu_costume.h"
#include "d3d_frame_adapter.h"
#include "d3d_presenter.h"
#include "dsound_api_adapter.h"
#include "frame_data_doa3.h"
#include "free_camera_adapter.h"
#include "game_state.h"
#include "input_host_win32.h"
#include "input_pulse_source.h"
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
const char *const PageNames[] = {"VIDEO", "SOUND", "GAMEPLAY", "HUD"};
constexpr int Pages = static_cast<int>(RecompPcPage::Count);

enum Key : std::uint16_t { Up = 1u, Down = 2u, Left = 4u, Right = 8u, Confirm = 0x10u, Close = 0x20u, Previous = 0x40u, Next = 0x80u };
constexpr std::uint16_t Start = 0x10u, Back = 0x20u; // the pad's own bits
constexpr std::uint32_t White = 0xffffffffu, Gray = 0xffa8a8b0u, Dim = 0xff686870u, Red = 0xffd8283cu,
    Yellow = 0xffffd040u, Backdrop = 0xe0000000u;

// The page in the overlay's 640 x 480 space.
constexpr float Edge = 40.0f, Wide = 560.0f, TabsY = 84.0f, TabStep = 140.0f, RowsY = 122.0f, RowStep = 26.0f,
    ValueX = 330.0f, InfoY = 382.0f, FooterY = 444.0f;

struct {
    RecompPcSettingsMode mode = RECOMP_PC_SETTINGS_OFF;
    void (*samplePads)() = nullptr;
    bool open = false, froze = false, sampled = false;
    bool usable = true; // launcher.json could be read
    std::string message;
    RecompPcValues saved, values;
    std::vector<int> running;  // the choice each setting has in the running game
    int page = 0, row = 0;     // row -1 is the tabs
    std::uint16_t held[RECOMP_INPUT_PORT_COUNT] = {}, hostHeld = 0u, pressed = 0u;
    bool latched[RECOMP_INPUT_PORT_COUNT] = {}, startHeld[RECOMP_INPUT_PORT_COUNT] = {}, openKeyHeld = false;
    bool backHeld[RECOMP_INPUT_PORT_COUNT] = {};
    unsigned backWait[RECOMP_INPUT_PORT_COUNT] = {};
    unsigned repeat = 0u;
    float mouseX = -1.0f, mouseY = -1.0f;
    bool mouseHeld = false;
    RecompSceneFreezeFrameHook freezeHook = nullptr;
} menu;

std::uint16_t keysOf(const RecompInputGamepad &pad)
{
    std::uint16_t keys = pad.buttons & 0x0fu; // the d-pad bits match Up, Down, Left, Right
    if (pad.thumb_ly > 16000) keys |= Up;
    if (pad.thumb_ly < -16000) keys |= Down;
    if (pad.thumb_lx < -16000) keys |= Left;
    if (pad.thumb_lx > 16000) keys |= Right;
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_A)) keys |= Confirm;
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_B) || (pad.buttons & Back) != 0u) keys |= Close;
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_WHITE)) keys |= Previous; // the left shoulder
    if (recomp_input_analog_down(&pad, RECOMP_INPUT_ANALOG_BLACK)) keys |= Next;
    return keys;
}

// The keyboard's own keys work whatever private/keyboard.json binds, and whichever player has the keyboard.
std::uint16_t hostKeys()
{
    std::uint16_t keys = 0u;
    const auto key = [&keys](RecompInputHostKey host, Key as) { if (recomp_input_host_key(host)) keys |= as; };
    key(RECOMP_INPUT_HOST_KEY_UP, Up);
    key(RECOMP_INPUT_HOST_KEY_DOWN, Down);
    key(RECOMP_INPUT_HOST_KEY_LEFT, Left);
    key(RECOMP_INPUT_HOST_KEY_RIGHT, Right);
    key(RECOMP_INPUT_HOST_KEY_RETURN, Confirm);
    key(RECOMP_INPUT_HOST_KEY_ESCAPE, Close);
    key(RECOMP_INPUT_HOST_KEY_PAGE_UP, Previous);
    key(RECOMP_INPUT_HOST_KEY_PAGE_DOWN, Next);
    return keys;
}

std::vector<int> rowsOf(int page)
{
    std::vector<int> rows;
    for (std::size_t i = 0u; i < recomp_pc_setting_count; ++i)
        if (recomp_pc_settings[i].page == static_cast<RecompPcPage>(page) &&
            !(menu.mode == RECOMP_PC_SETTINGS_ONLINE && recomp_pc_settings[i].offline))
            rows.push_back(static_cast<int>(i));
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
    if (setting.apply != RecompPcApply::NextStart && env != nullptr) recomp_pc_settings_set_env(setting.env, env);
    switch (setting.apply) {
    case RecompPcApply::NextStart: break;
    case RecompPcApply::Volume: return recomp_dsound_set_master_gain(std::strtof(env, nullptr));
    case RecompPcApply::DisplayMode:
        if (choice == 0) return false; // Auto is the window's rule at its start
        recomp_d3d_presenter_set_display_mode(static_cast<unsigned>(choice - 1));
        return true;
    case RecompPcApply::KeyboardPort:
        recomp_input_host_set_keyboard_port(static_cast<std::uint32_t>(choice));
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

void change(int index, int step)
{
    const RecompPcSetting &setting = recomp_pc_settings[index];
    int &choice = menu.values[index].choice;
    choice = choice < 0 ? (step > 0 ? 0 : setting.count - 1) : (choice + step + setting.count) % setting.count;
    if (apply(setting, choice)) menu.running[index] = choice;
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
}

void openPage()
{
    menu.usable = recomp_pc_settings_load(File, &menu.saved);
    menu.values = menu.saved;
    // The first visit finds what the game started with; later ones keep what it runs with.
    if (menu.running.empty())
        for (const RecompPcValue &value : menu.saved) menu.running.push_back(value.choice);
    menu.message = menu.usable ? "" : "PRIVATE/LAUNCHER.JSON IS NOT VALID. NOTHING IS SAVED.";
    menu.open = true;
    menu.pressed = 0u;
    menu.hostHeld = hostKeys();
    menu.mouseX = menu.mouseY = -1.0f;
    if (rowsOf(menu.page).empty()) menu.page = 0;
    menu.row = 0;
    menu.froze = menu.mode == RECOMP_PC_SETTINGS_OFFLINE && recomp_game_fight_shown() && !recomp_game_attract_demo();
    if (menu.froze) {
        takeFrozenFrames();
        recomp_scene_freeze_set(true);
    }
}

void closePage()
{
    menu.open = false;
    std::fill(std::begin(menu.latched), std::end(menu.latched), true);
    if (menu.froze) {
        recomp_scene_freeze_set(false);
        recomp_scene_freeze_set_frame_hook(menu.freezeHook);
        menu.froze = false;
    }
}

// Saves and closes; a save that failed keeps the page up once, to say so.
void leavePage()
{
    if (menu.usable && !save()) {
        menu.usable = false;
        menu.message = "COULD NOT SAVE PRIVATE/LAUNCHER.JSON.";
        return;
    }
    closePage();
}

/* The pointer in the overlay's space: the picture sits centered in the window
   at its own shape. The overlay's 640 units span the picture's 4:3 center, or
   its whole width with RECOMP_D3D_HUD_STRETCH. */
bool pointer(float *x, float *y, bool *down)
{
    float px, py, width, height;
    unsigned w = 4u, h = 3u;
    if (!recomp_input_host_pointer(&px, &py, &width, &height, down)) return false;
    if (!recomp_widescreen(&w, &h)) { w = 4u; h = 3u; }
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    const float shownWidth = std::min(width, height * aspect), shownHeight = shownWidth / aspect;
    *x = 320.0f + (px - width * 0.5f) * 480.0f * recomp_overlay_display_aspect() / shownWidth;
    *y = 240.0f + (py - height * 0.5f) * 480.0f / shownHeight;
    return true;
}

// Moving the pointer picks a row; a click acts on what is under it.
void mouse()
{
    float x, y;
    bool down;
    if (!pointer(&x, &y, &down)) return;
    const bool first = menu.mouseX < 0.0f, moved = std::fabs(x - menu.mouseX) + std::fabs(y - menu.mouseY) > 1.0f;
    const bool click = down && !menu.mouseHeld && !first;
    menu.mouseHeld = down;
    if (moved) { menu.mouseX = std::max(x, 0.0f); menu.mouseY = y; }
    if (first || !(moved || click) || x < Edge || x >= Edge + Wide) return;
    const std::vector<int> rows = rowsOf(menu.page), pages = shownPages();
    const int row = static_cast<int>(std::floor((y - RowsY + 7.0f) / RowStep));
    if (row >= 0 && row < static_cast<int>(rows.size())) {
        menu.row = row;
        if (click) change(rows[row], x >= ValueX && x < (ValueX + Edge + Wide) * 0.5f ? -1 : 1);
    } else if (click && y >= TabsY - 8.0f && y < TabsY + 24.0f) {
        const std::size_t tab = static_cast<std::size_t>((x - Edge) / TabStep);
        if (tab < pages.size()) { menu.page = pages[tab]; menu.row = 0; }
    } else if (click && y >= FooterY - 12.0f) {
        leavePage();
    }
}

void update()
{
    std::uint16_t down = menu.hostHeld;
    for (const std::uint16_t held : menu.held) down |= held;
    std::uint16_t keys = menu.pressed;
    menu.pressed = 0u;
    // A held direction repeats after 300 ms, then every 67 ms, as in the netplay menu.
    const std::uint16_t directions = down & (Up | Down | Left | Right);
    if (directions == 0u || (keys & directions) != 0u) menu.repeat = 0u;
    else if (++menu.repeat >= 18u && (menu.repeat - 18u) % 4u == 0u) keys |= directions;
    if (keys & Close) {
        leavePage();
        return;
    }
    if (keys & Previous) showPage(-1);
    if (keys & Next) showPage(1);
    const std::vector<int> rows = rowsOf(menu.page);
    const int lines = static_cast<int>(rows.size()) + 1; // the tabs are line 0
    if (keys & Up) menu.row = (menu.row + 1 + lines - 1) % lines - 1;
    if (keys & Down) menu.row = (menu.row + 1 + 1) % lines - 1;
    if (keys & (Left | Right | Confirm)) {
        const int step = (keys & Left) ? -1 : 1;
        if (menu.row < 0) showPage(step);
        else change(rows[menu.row], step);
    }
    mouse();
}

bool waits(int index) { return menu.values[index].choice != menu.running[index]; }

void centered(float x, float y, float scale, std::uint32_t color, const char *text)
{
    recomp_overlay_text(x - recomp_overlay_text_width(text, scale) * 0.5f, y, scale, color, text);
}

void draw()
{
    recomp_overlay_rect(-1000.0f, 0.0f, 2640.0f, 480.0f, Backdrop);
    recomp_overlay_rect(Edge, 28.0f, 6.0f, 32.0f, Red);
    recomp_overlay_text(Edge + 18.0f, 30.0f, 4.0f, White, "PC SETTINGS");

    const std::vector<int> pages = shownPages(), rows = rowsOf(menu.page);
    for (std::size_t i = 0u; i < pages.size(); ++i) {
        const float x = Edge + TabStep * static_cast<float>(i);
        const bool current = pages[i] == menu.page;
        if (current) recomp_overlay_rect(x, TabsY - 8.0f, TabStep - 4.0f, 30.0f, menu.row < 0 ? Red : Dim);
        centered(x + TabStep * 0.5f - 2.0f, TabsY, 2.0f, current ? White : Gray, PageNames[pages[i]]);
    }
    for (std::size_t i = 0u; i < rows.size(); ++i) {
        const RecompPcSetting &setting = recomp_pc_settings[rows[i]];
        const RecompPcValue &value = menu.values[rows[i]];
        const bool current = static_cast<int>(i) == menu.row;
        const float y = RowsY + RowStep * static_cast<float>(i);
        if (current) recomp_overlay_rect(Edge, y - 7.0f, Wide, RowStep, Red);
        recomp_overlay_text(Edge + 12.0f, y, 2.0f, current ? White : Gray, setting.label);
        const std::string name = value.choice >= 0 ? setting.choices[value.choice].name : value.other.substr(0u, 14u);
        centered((ValueX + Edge + Wide) * 0.5f, y, 2.0f, waits(rows[i]) ? Yellow : White, name.c_str());
        if (current) {
            recomp_overlay_text(ValueX, y, 2.0f, White, "<");
            recomp_overlay_text(Edge + Wide - 20.0f, y, 2.0f, White, ">");
        }
    }

    if (menu.row >= 0) {
        const RecompPcSetting &setting = recomp_pc_settings[rows[menu.row]];
        recomp_overlay_text(Edge, InfoY, 2.0f, White, setting.info);
        const bool later = waits(rows[menu.row]) || setting.apply == RecompPcApply::NextStart;
        recomp_overlay_text(Edge, InfoY + 22.0f, 2.0f, later ? Yellow : Gray,
            later ? "APPLIES THE NEXT TIME THE GAME STARTS." : "APPLIES AT ONCE.");
    }
    if (!menu.message.empty()) recomp_overlay_text(Edge, 66.0f, 1.5f, Yellow, menu.message.c_str());
    recomp_overlay_rect(Edge, FooterY - 14.0f, Wide, 2.0f, Dim);
    const RecompInputPromptMode prompts = recomp_input_host_prompt_mode();
    recomp_overlay_text(Edge, FooterY, 2.0f, Gray,
        prompts == RECOMP_INPUT_PROMPT_KEYBOARD ? "ARROWS CHANGE   PGUP/PGDN PAGE   ESC CLOSE"
        : prompts == RECOMP_INPUT_PROMPT_PLAYSTATION ? "D-PAD CHANGE   L1/R1 PAGE   CIRCLE CLOSE"
        : "D-PAD CHANGE   LB/RB PAGE   B CLOSE");
}

void onOverlay(const RecompD3dPresenterTarget *target)
{
    if (!menu.open) return;
    update();
    if (!menu.open) return;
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

/* The game acts on Back at once (it resets training and skips cutscenes), so
   it gets a press BackWindow samples late, and not at all when Start turns it
   into the page's combination. */
void waitBack(std::uint32_t port, RecompInputGamepad *pad, bool combination)
{
    constexpr unsigned BackWindow = 12u;
    const bool back = (pad->buttons & Back) != 0u;
    if (back && !menu.backHeld[port]) menu.backWait[port] = BackWindow;
    menu.backHeld[port] = back;
    unsigned &wait = menu.backWait[port];
    if (wait == 0u) return;
    pad->buttons &= static_cast<std::uint16_t>(~Back);
    if (combination) wait = 0u;
    else if (--wait == 0u) pad->buttons |= Back;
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
    recomp_d3d_overlay_hooks[RECOMP_D3D_OVERLAY_PC_SETTINGS] = onOverlay;
}

void recomp_pc_settings_menu_filter(std::uint32_t port, RecompInputGamepad *pad)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    menu.sampled = true;
    if (menu.mode == RECOMP_PC_SETTINGS_OFF) return;
    const std::uint16_t keys = keysOf(*pad);
    const bool start = (pad->buttons & Start) != 0u;
    // Back that closed the page does not open it again with a late Start.
    bool toggle = start && !menu.startHeld[port] && (pad->buttons & Back) != 0u && !menu.latched[port];
    menu.startHeld[port] = start;
    waitBack(port, pad, toggle);
    if (port == 0u) { // sampled every frame, whatever is plugged in
        const bool key = recomp_input_host_key(RECOMP_INPUT_HOST_KEY_F4);
        toggle = toggle || (key && !menu.openKeyHeld);
        menu.openKeyHeld = key;
        if (menu.open) {
            const std::uint16_t keys = hostKeys();
            menu.pressed |= keys & ~menu.hostHeld;
            menu.hostHeld = keys;
        }
    }
    if (menu.open) {
        if (toggle) menu.pressed |= Close;
        else menu.pressed |= keys & ~menu.held[port];
    } else if (toggle && canOpen()) {
        openPage();
    }
    menu.held[port] = keys;
    // A Back the page took, such as the one that closed it, never reaches the game late.
    if (menu.open || menu.latched[port]) menu.backWait[port] = 0u;
    if (menu.open) {
        *pad = RecompInputGamepad{};
    } else if (menu.latched[port]) {
        bool idle = keys == 0u && pad->buttons == 0u;
        for (unsigned i = 0u; i < RECOMP_INPUT_ANALOG_BUTTON_COUNT; ++i) idle = idle && !recomp_input_analog_down(pad, i);
        if (idle) menu.latched[port] = false;
        else *pad = RecompInputGamepad{};
    }
}

bool recomp_pc_settings_menu_open(void)
{
    return menu.open;
}
