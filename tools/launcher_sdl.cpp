// SPDX-License-Identifier: GPL-3.0-or-later
// Linux launcher: pick the installed version to play, resolution, anti-aliasing,
// volume, screen shape and the DOAXBV swimsuit switch (its disc: private/doaxbv-path.txt
// or an .iso there), remember them in private/launcher.json, then exit 0 so run_game.py
// starts the game. Mirrors tools/launcher.cs without SMAA (Direct3D 11 only). The Game page
// builds the game from the player's disc. Layout: a top bar, a left rail with the pages,
// Play and Join Discord, the page's rows, and a footer with the focused row's information
// (tools/launcher-background.png is the Game page's hero picture). Gamepad, keyboard, mouse
// and touch all work, so it runs from Steam Game Mode. Exits 1 when closed without Play.
#include "settings_file.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

// Everything is laid out on a 640x400 canvas and scaled by whole numbers,
// so SDL's 8x8 debug font stays sharp: 2x on the Steam Deck's 1280x800.
constexpr int kWidth = 640, kHeight = 400;
// Sidebar rail + grouped workspace layout, as in tools/launcher.cs and tools/launcher_macos.swift.
constexpr float kTopH = 26, kRailW = 136;
constexpr float kContentX = kRailW + 16, kContentRight = kWidth - 16, kContentW = kContentRight - kContentX;
constexpr float kHeaderY = kTopH + 8, kListTopY = kTopH + 46;
// The Game page's six rows fit under the hero card without a scrollbar while no task runs.
constexpr float kGameHeroH = 112, kGameListTopY = kHeaderY + kGameHeroH + 12;
constexpr float kFooterY = kHeight - 38, kFooterH = 38;
constexpr float kTaskBarH = 22, kTaskBarY = kFooterY - kTaskBarH - 6;
constexpr float kRowH = 24, kRowGap = 2, kGameRowH = 30, kSectionH = 16, kSectionGap = 8;
constexpr const char *kDiscordUrl = "https://discord.gg/dUdgUF4A";

const int kHeights[] = {480, 720, 1080, 1440, 2160};
const int kSamples[] = {1, 2, 4, 8};
const char *const kScreens[] = {"4:3", "16:9", "16:10", "Ultrawide"};
const char *const kDisplayModes[] = {"Auto", "Windowed", "Borderless", "Fullscreen"};
const int kVolumes[] = {0, 25, 50, 75, 100};

// Every item before CHOOSE_ISO is a setting; the rest are buttons, so they come last.
enum Item { RESOLUTION, MSAA, VOLUME, WIDESCREEN, HUD, DISPLAY_MODE, WATER, FREE_CAMERA, SWIMSUITS, START_FAVORITE, CHECK_UPDATES, MOVIES, VERSION,
            CHOOSE_ISO, CHOOSE_FOLDER, BUILD, UPDATE, PLAY, ITEM_COUNT };
// One row per Item, in Item order: label, number of choices (VERSION's count is the installed versions),
// whether it is a switch, the section heading above it, and the information the footer shows.
struct Row { const char *label; int count; bool is_toggle; const char *section; const char *info; };
const Row kRows[] = {
    {"Resolution", static_cast<int>(std::size(kHeights)), false, "Display", "Sets the render resolution. 480p opens in a window"},
    {"MSAA", static_cast<int>(std::size(kSamples)), false, "Image Quality", "Smooths polygon edges with multisampling"},
    {"Volume", static_cast<int>(std::size(kVolumes)), false, "Sound", "Sets the master volume"},
    {"Screen", static_cast<int>(std::size(kScreens)), false, nullptr, "Wider 3D view. The HUD row shapes the HUD and menus"},
    {"HUD", 2, false, nullptr, "On a wide screen, the HUD and menus keep 4:3 or stretch as on the Xbox"},
    {"Display Mode", static_cast<int>(std::size(kDisplayModes)), false, nullptr,
     "A window, borderless, or exclusive fullscreen. Auto keeps the window's own rule"},
    {"Water", 2, false, nullptr, "The beach and the forest stream. Original is the Xbox game's look"},
    {"Free Camera", 2, true, "Camera", "In game, F1 or a right-stick click flies the camera; P freezes"},
    {"Swimsuits", 2, true, "Costumes", "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite. Disc: an .iso in private/ or doaxbv-path.txt"},
    {"Start In Favorite", 2, true, nullptr, "Each fighter starts in her first favorite (L3 + X / B)"},
    {"Check At Start", 2, true, nullptr, "Looks for a newer release when the launcher opens"},
    {"Movies", 2, true, nullptr, "Off saves 3.4 GB; the game then skips every movie"},
    {"Version", 0, false, nullptr, "The version Start Game plays; each keeps its own saves"},
    {"Disc ISO", 1, false, nullptr, ""}, // its information is the build status
    {"Disc Folder", 1, false, nullptr, ""},
    {"Build", 1, false, nullptr, "Builds the game from your own DOA3 disc; takes 10-20 minutes"},
    {"Update", 1, false, "Release Updates", "Checks GitHub for a newer release and installs it"},
    {"Start Game", 1, false, nullptr, "Starts the game. There, F4 or Back + Start opens PC Settings"},
};
static_assert(std::size(kRows) == ITEM_COUNT, "kRows needs one row per Item");

// The header's second line fits 40 characters beside Reset Defaults.
struct Page { const char *name, *info; bool has_defaults; std::vector<int> rows; };
const Page kPages[] = {
    {"Game", "Starts the game, or builds it from your own DOA3 disc", false, {PLAY, VERSION, CHOOSE_ISO, CHOOSE_FOLDER, MOVIES, BUILD}},
    {"Video", "Resolution, display and image quality", true, {RESOLUTION, DISPLAY_MODE, WIDESCREEN, HUD, MSAA, WATER}},
    {"Audio", "Sets the master volume", true, {VOLUME}},
    {"Gameplay", "Swimsuits need your DOAXBV disc", true, {FREE_CAMERA, SWIMSUITS, START_FAVORITE}},
    {"Updates", "Checks GitHub for a newer release", true, {UPDATE, CHECK_UPDATES}},
};
constexpr int kPageCount = static_cast<int>(std::size(kPages)), kGamePage = 0, kUpdatePage = 4;
// The Game page's rows.
constexpr int kPlayRow = 0, kDiscRow = 2, kBuildRow = 5;
// tools/update.py's exit codes; the last line it prints is the message to show.
enum UpdateResult { UPDATE_CURRENT = 0, UPDATE_FAILED = 1, UPDATE_AVAILABLE = 2, UPDATE_INSTALLED = 3 };

struct Settings {
    int height = 0;
    int msaa = 1;
    int volume = 100;
    std::string screen = "4:3";
    bool stretch_hud = false; // the HUD and menus fill a wide screen
    std::string display_mode = "auto"; // the launcher's Display Mode row
    bool enhanced_water = true; // false keeps the game's own beach and stream
    bool free_camera = false;  // F1, ` or the right stick's click takes the camera
    bool swimsuits = true;   // DOAXBV swimsuits from private/doaxbv-path.txt or an .iso in private/
    bool start_favorite = false;
    bool check_updates = true; // look for a newer release when the launcher opens
    bool movies = true;        // the build installs the disc's movies (3.4 GB)
    std::string version;       // the installed version START GAME plays
};

struct Color { Uint8 r, g, b; };

int wrapIndex(int value, int count)
{
    return count <= 0 ? 0 : (value % count + count) % count;
}

// True when the first open gamepad is a PlayStation one: the footer's hints then name its buttons.
bool playstationPad()
{
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    bool playstation = false;
    for (int i = 0; ids != nullptr && i < count; ++i) {
        SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i]);
        if (pad == nullptr) continue;
        const SDL_GamepadType type = SDL_GetGamepadType(pad);
        playstation = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 ||
            type == SDL_GAMEPAD_TYPE_PS5;
        break;
    }
    SDL_free(ids);
    return playstation;
}

constexpr Color kDark{26, 19, 13}, kWhite{243, 236, 228}, kSoft{206, 196, 187};
constexpr Color kMuted{158, 147, 137}, kGold{229, 181, 123}, kGoldHover{240, 198, 145};
constexpr Color kBar{14, 12, 11}, kRail{18, 15, 14}, kReady{107, 203, 139};
constexpr Color kDanger{201, 77, 69}, kDangerHover{222, 95, 86};

// Cuts text to at most max_bytes without splitting a UTF-8 sequence.
std::string utf8Truncate(const std::string &text, size_t max_bytes)
{
    if (text.size() <= max_bytes) return text;
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    return text.substr(0, cut);
}

// Reads the flat object launcher.cs, launcher_macos.swift and this file write.
bool jsonValue(const std::string &text, const char *key, std::string &value)
{
    const auto at = text.find(std::string("\"") + key + "\"");
    if (at == std::string::npos) return false;
    auto start = text.find(':', at);
    if (start == std::string::npos) return false;
    start = text.find_first_not_of(" \t\r\n", start + 1);
    if (start == std::string::npos) return false;
    value = text.substr(start, text.find_first_of(",}\r\n", start) - start);
    value.erase(value.find_last_not_of(" \t") + 1);
    return true;
}

// A quoted string's text, which jsonValue leaves its quotes on; fallback when absent.
std::string jsonText(const std::string &text, const char *key, const char *fallback)
{
    std::string value;
    if (!jsonValue(text, key, value) || value.size() < 2 || value.front() != '"') return fallback;
    return value.substr(1, value.size() - 2);
}

// The objects of the array under key, each as the text of one { } object. The
// build writes a flat list of flat objects.
std::vector<std::string> jsonObjects(const std::string &text, const char *key)
{
    std::vector<std::string> objects;
    const auto at = text.find(std::string("\"") + key + "\"");
    if (at == std::string::npos) return objects;
    const auto open = text.find('[', at);
    if (open == std::string::npos) return objects;
    for (auto object = text.find('{', open); object != std::string::npos; object = text.find('{', object)) {
        const auto end = text.find('}', object);
        if (end == std::string::npos) break;
        objects.push_back(text.substr(object, end - object + 1));
        const auto comma = text.find(',', end), close = text.find(']', end);
        if (close != std::string::npos && (comma == std::string::npos || close < comma)) break;
        object = end;
    }
    return objects;
}

std::string upper(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// A version the build installed: its own runner folder, play folder (with the
// saves) and XBE name, from private/build.json's installed list.
struct Install { std::string name, play_disc, xbe, build_dir; };

Settings loadSettings(const std::string &path)
{
    Settings settings;
    std::ifstream file(path);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    std::string value;
    if (jsonValue(text, "height", value)) settings.height = std::atoi(value.c_str());
    if (jsonValue(text, "msaa", value)) settings.msaa = std::atoi(value.c_str());
    if (jsonValue(text, "volume", value)) settings.volume = std::atoi(value.c_str());
    // Settings saved before 16:10 hold a widescreen flag.
    if (jsonValue(text, "widescreen", value)) settings.screen = value == "true" ? "16:9" : "4:3";
    if (jsonValue(text, "screen", value) && value.size() > 2) settings.screen = value.substr(1, value.size() - 2);
    settings.display_mode = jsonText(text, "display_mode", "auto");
    // Only its four values are saved back; anything else is auto.
    if (settings.display_mode != "windowed" && settings.display_mode != "borderless" &&
        settings.display_mode != "fullscreen") settings.display_mode = "auto";
    if (jsonValue(text, "stretch_hud", value)) settings.stretch_hud = value == "true";
    if (jsonValue(text, "enhanced_water", value)) settings.enhanced_water = value != "false";
    if (jsonValue(text, "free_camera", value)) settings.free_camera = value == "true";
    if (jsonValue(text, "swimsuits", value)) settings.swimsuits = value != "false";
    if (jsonValue(text, "swimsuit_start_favorite", value)) settings.start_favorite = value == "true";
    if (jsonValue(text, "check_updates", value)) settings.check_updates = value != "false";
    if (jsonValue(text, "movies", value)) settings.movies = value != "false";
    settings.version = jsonText(text, "version", "");
    return settings;
}

RecompSettingsEntries entriesOf(const Settings &settings)
{
    RecompSettingsEntries entries;
    const auto put = [&](const char *key, const std::string &value) { recomp_settings_put(&entries, key, value); };
    const auto flag = [&](const char *key, bool on) { put(key, on ? "true" : "false"); };
    const auto quoted = [&](const char *key, const std::string &value) { put(key, '"' + value + '"'); };
    put("height", std::to_string(settings.height));
    put("msaa", std::to_string(settings.msaa));
    flag("smaa", false);
    put("volume", std::to_string(settings.volume));
    quoted("screen", settings.screen);
    flag("stretch_hud", settings.stretch_hud);
    quoted("display_mode", settings.display_mode);
    flag("enhanced_water", settings.enhanced_water);
    flag("free_camera", settings.free_camera);
    flag("swimsuits", settings.swimsuits);
    flag("swimsuit_start_favorite", settings.start_favorite);
    flag("movies", settings.movies);
    flag("check_updates", settings.check_updates);
    quoted("version", settings.version);
    return entries;
}

// Writes the rows changed since the launcher opened. The game's own PC Settings page saves this
// file too, so the other rows, and keys without one here, stay as they are.
bool saveSettings(const std::string &path, const Settings &settings, const Settings &opened)
{
    std::string text;
    RecompSettingsEntries saved;
    if (recomp_settings_read(path, &text) && !recomp_settings_parse(text, &saved)) saved.clear();
    const RecompSettingsEntries now = entriesOf(settings), before = entriesOf(opened);
    for (std::size_t i = 0; i < now.size(); ++i)
        if (now[i] != before[i] || recomp_settings_find(saved, now[i].first) == nullptr)
            recomp_settings_put(&saved, now[i].first, now[i].second);
    return recomp_settings_write(path, saved);
}

template <size_t N>
int indexOf(const int (&values)[N], int value, int fallback)
{
    const auto it = std::find(std::begin(values), std::end(values), value);
    return it == std::end(values) ? fallback : static_cast<int>(it - std::begin(values));
}

bool pointInRect(float x, float y, const SDL_FRect &r)
{
    return r.w > 0 && r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

// Word-wraps text into the footer's two lines; anything longer ends in "...".
std::vector<std::string> wrap(const std::string &value, float max_px)
{
    const size_t width = max_px > 40.0f ? static_cast<size_t>(max_px / 8.0f) : 5;
    std::vector<std::string> lines;
    size_t at = 0;
    while (lines.size() < 2) {
        at = std::min(value.find_first_not_of(' ', at), value.size());
        if (at == value.size()) break;
        if (value.size() - at <= width) { lines.push_back(value.substr(at)); at = value.size(); break; }
        size_t cut = value.rfind(' ', at + width);
        if (cut == std::string::npos || cut <= at) cut = at + width; // a word longer than a line
        lines.push_back(value.substr(at, cut - at));
        at = cut;
    }
    if (value.find_first_not_of(' ', at) != std::string::npos) {
        std::string &last = lines.back();
        last.erase(std::min(last.size(), width - 3));
        last.erase(last.find_last_not_of(' ') + 1);
        last += "...";
    }
    return lines;
}

struct Launcher {
    SDL_Renderer *renderer = nullptr;
    SDL_Texture *background = nullptr;
    SDL_Cursor *arrow_cursor = nullptr, *hand_cursor = nullptr;
    bool using_hand = false;
    int choice[ITEM_COUNT] = {};
    int defaults[ITEM_COUNT] = {}; // the choices a missing launcher.json key gives, for Reset Defaults
    // menu is the chosen page. The focus is on its row cursor while in_page, else on the rail.
    int menu = kGamePage, row = 0;
    float scroll_px = 0, max_scroll_px = 0;
    int hover_tab = -1, hover_row = -1, hover_seg = -1;
    bool hover_cancel = false, hover_play = false, hover_reset = false, hover_discord = false;
    bool in_page = true;
    bool gamepad_mode = false; // the footer's hints name the gamepad's buttons
    SDL_Window *window = nullptr;
    // Reset Defaults takes a second press within four seconds, so one stray click never wipes a page.
    int reset_armed_page = -1;
    Uint64 reset_armed_until = 0;
    // The versions built here, most recently built last, and START GAME's VERSION row indexes them.
    std::vector<Install> versions;
    // The build runs build_game.sh (build_steamdeck.sh on SteamOS) as a child that logs to private/build.log.
    // build_info is the footer's notice: a refused action or an outcome, kept until the next input.
    // progress is the task strip's text while the build runs.
    std::string game_source;   // the chosen ISO or disc folder, remembered in private/game-source.txt
    std::string build_info, progress;
    SDL_Process *build = nullptr;
    int build_pid = 0;
    bool stop_armed = false;   // the first exit request during a build asks for a second
    Uint64 build_start = 0, next_log = 0, cancel_until = 0;
    // tools/update.py runs as a child process; pending says a check found a newer release.
    enum class Work { Idle, Checking, Installing };
    std::string root;
    bool pending = false, quiet = false;
    Work work = Work::Idle;
    SDL_Process *update = nullptr;
    // Each page's information line; the update page's follows what update.py reports.
    std::vector<std::string> info = [] {
        std::vector<std::string> lines;
        for (const Page &page : kPages) lines.emplace_back(page.info);
        return lines;
    }();
    // Where the last frame drew the controls, for the mouse.
    SDL_FRect tab_rects[kPageCount] = {};
    SDL_FRect cancel_rect{0, 0, 0, 0}, play_rect{0, 0, 0, 0}, reset_rect{0, 0, 0, 0}, discord_rect{0, 0, 0, 0};
    std::vector<SDL_FRect> row_rects;
    std::vector<std::vector<SDL_FRect>> seg_rects;

    const std::vector<int> &rows() const { return kPages[menu].rows; }
    bool hasTaskBar() const { return build != nullptr || work == Work::Installing; }
    bool canCancelTask() const { return build != nullptr; }
    float listStartY() const { return menu == kGamePage ? kGameListTopY : kListTopY; }
    float listBottom() const { return hasTaskBar() ? kTaskBarY - 4 : kFooterY - 6; }
    float currentRowH() const { return menu == kGamePage ? kGameRowH : kRowH; }

    // Each row's top inside the list (below its section heading, if any) and the list's total height.
    void computeRowLayout(std::vector<float> &y_tops, float &total_h) const
    {
        const auto &r = rows();
        y_tops.resize(r.size());
        float y = 0;
        for (size_t i = 0; i < r.size(); ++i) {
            if (kRows[r[i]].section != nullptr) {
                if (i > 0) y += kSectionGap;
                y += kSectionH;
            }
            y_tops[i] = y;
            y += currentRowH() + kRowGap;
        }
        total_h = y;
    }

    // Keeps the scroll within the list, and with reveal the focused row in view.
    void clampScroll(bool reveal = true)
    {
        const auto &r = rows();
        row = std::clamp(row, 0, static_cast<int>(r.size()) - 1);
        std::vector<float> y_tops;
        float total_h = 0;
        computeRowLayout(y_tops, total_h);
        const float view_h = std::max(30.0f, listBottom() - listStartY());
        max_scroll_px = std::max(0.0f, total_h - view_h);
        if (reveal) {
            const float row_top = y_tops[row] - (kRows[r[row]].section != nullptr ? kSectionH : 0), row_bot = y_tops[row] + currentRowH();
            scroll_px = std::max(std::min(scroll_px, row_top), row_bot - view_h);
        }
        scroll_px = std::clamp(scroll_px, 0.0f, max_scroll_px);
    }

    int hitTab(float x, float y) const
    {
        for (int m = 0; m < kPageCount; ++m)
            if (pointInRect(x, y, tab_rects[m])) return m;
        return -1;
    }

    int hitRow(float x, float y) const
    {
        if (y < listStartY() || y >= listBottom()) return -1;
        for (size_t i = 0; i < row_rects.size(); ++i)
            if (pointInRect(x, y, row_rects[i])) return static_cast<int>(i);
        return -1;
    }

    int hitSeg(int row_idx, float x, float y) const
    {
        if (row_idx < 0 || row_idx >= static_cast<int>(seg_rects.size())) return -1;
        for (size_t s = 0; s < seg_rects[row_idx].size(); ++s)
            if (pointInRect(x, y, seg_rects[row_idx][s])) return static_cast<int>(s);
        return -1;
    }

    // The label of one choice of a setting.
    std::string choiceText(int item, int value) const
    {
        switch (item) {
        case RESOLUTION: return std::to_string(kHeights[value]) + "p";
        case MSAA: return kSamples[value] == 1 ? "Off" : std::to_string(kSamples[value]) + "x";
        case VOLUME: return std::to_string(kVolumes[value]) + "%";
        case WIDESCREEN: return kScreens[value];
        case HUD: return value ? "Stretched" : "4:3";
        case DISPLAY_MODE: return kDisplayModes[value];
        case WATER: return value ? "Enhanced" : "Original";
        case VERSION: return versions.empty() ? "None" : versions[value].name;
        default: return value ? "On" : "Off";
        }
    }

    std::string valueText(int item) const
    {
        switch (item) {
        case CHOOSE_ISO: return "Choose ISO";
        case CHOOSE_FOLDER: return "Choose Folder";
        case BUILD: return build != nullptr ? "Working..." : "Build";
        case UPDATE: return work != Work::Idle ? "Working..." : pending ? "Install" : "Check";
        case PLAY: return "Launch";
        default: return choiceText(item, choice[item]);
        }
    }

    // A button row's note, left of the button.
    std::string rowDetail(int item) const
    {
        if (item == CHOOSE_ISO || item == CHOOSE_FOLDER) return (item == CHOOSE_FOLDER) == sourceIsFolder() ? discDetail() : "";
        if (item == UPDATE && pending && work == Work::Idle) return "Update available";
        return "";
    }

    void change(int item, int step)
    {
        if (isButton(item) || count(item) == 0) return; // a button has no choices; no version is installed yet
        choice[item] = wrapIndex(choice[item] + step, count(item));
    }

    std::string rowInfo(int item) const
    {
        if (item == CHOOSE_ISO || item == CHOOSE_FOLDER) return buildStatus();
        if (item == UPDATE && !info[kUpdatePage].empty()) return info[kUpdatePage];
        return kRows[item].info;
    }

    // A notice lasts until the next input, and so does an armed Reset Defaults for its four seconds.
    void clearNotice()
    {
        build_info.clear();
        if (SDL_GetTicks() >= reset_armed_until) reset_armed_page = -1;
    }

    // Reset Defaults puts the page's settings back to what a missing launcher.json key gives; the second press confirms.
    void resetCurrentPage()
    {
        if (!kPages[menu].has_defaults) return;
        const Uint64 now = SDL_GetTicks();
        if (reset_armed_page == menu && now < reset_armed_until) {
            for (int item : rows()) if (!isButton(item)) choice[item] = defaults[item];
            reset_armed_page = -1;
            build_info = std::string("Defaults restored on ") + kPages[menu].name;
        } else {
            reset_armed_page = menu;
            reset_armed_until = now + 4000;
            build_info = std::string("Click Confirm Reset? again to restore defaults on ") + kPages[menu].name;
        }
    }

    // A switch or a choice steps to its next value (the first after the last); a button does its job.
    // Start Game returns 0 once the game may start.
    int activate(int item)
    {
        if (!isButton(item)) change(item, 1);
        else if (item == PLAY) return play();
        else if (item == CHOOSE_ISO) chooseDisc(false);
        else if (item == CHOOSE_FOLDER) chooseDisc(true);
        else if (item == BUILD) startBuild();
        else if (item == UPDATE) startUpdate(false);
        return -1;
    }

    // The rail's big button: Play once built, else Build with a disc chosen, else choosing one.
    int pressPrimaryCta()
    {
        if (built() || build != nullptr || work == Work::Installing) return play();
        menu = kGamePage;
        in_page = true;
        if (!game_source.empty() || extracted()) { row = kBuildRow; startBuild(); }
        else { row = kDiscRow; chooseDisc(false); }
        return -1;
    }

    static bool isButton(int item) { return item >= CHOOSE_ISO; }
    int count(int item) const { return item == VERSION ? static_cast<int>(versions.size()) : kRows[item].count; }

    bool built() const { return !versions.empty(); }

    // "INSTALLED: USA 3.0, JAPAN 3.1", or NOT BUILT.
    std::string installedText() const
    {
        if (versions.empty()) return "NOT BUILT";
        std::string names;
        for (const auto &version : versions) names += (names.empty() ? "" : ", ") + upper(version.name);
        return "INSTALLED: " + names;
    }

    // The version the VERSION row shows, or "" without one.
    std::string chosenName() const
    {
        return versions.empty() ? "" : versions[choice[VERSION]].name;
    }

    // The versions installed now, and the row's pick: the remembered one while it is
    // installed, else the one built last.
    void chooseVersion(const std::string &remembered)
    {
        choice[VERSION] = static_cast<int>(versions.size()) - 1;
        for (int i = 0; i < static_cast<int>(versions.size()); ++i)
            if (versions[i].name == remembered) choice[VERSION] = i;
        if (choice[VERSION] < 0) choice[VERSION] = 0;
    }

    // A disc extracted by an earlier build (private/imported-disc*/receipt.json) needs no source.
    bool extracted() const
    {
        return SDL_GetPathInfo((root + "/private/imported-disc/receipt.json").c_str(), nullptr)
            || SDL_GetPathInfo((root + "/private/imported-disc-jp/receipt.json").c_str(), nullptr)
            || SDL_GetPathInfo((root + "/private/imported-disc-eur/receipt.json").c_str(), nullptr)
            || SDL_GetPathInfo((root + "/private/imported-disc-pp/receipt.json").c_str(), nullptr);
    }

    // The versions the build recorded in private/build.json, most recently built last.
    // A record older than its installed list is the one version its top-level keys
    // describe, in build/recomp-program, and without the file it is USA 3.0.
    void refreshInstalled()
    {
        versions.clear();
        std::ifstream file(root + "/private/build.json");
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const bool listed = text.find("\"installed\"") != std::string::npos;
        std::vector<std::string> entries = listed ? jsonObjects(text, "installed") : std::vector<std::string>{text};
        for (const std::string &entry : entries) {
            const Install version{jsonText(entry, "version", "USA 3.0"), jsonText(entry, "play_disc", "play-disc"),
                                  jsonText(entry, "xbe", "default.xbe"), jsonText(entry, "build_dir", "build/recomp-program")};
            // A version stays installed while its runner and its play folder exist.
            if (!SDL_GetPathInfo((root + "/" + version.build_dir + "/recomp_program_runner").c_str(), nullptr)) continue;
            if (!SDL_GetPathInfo((root + "/private/" + version.play_disc).c_str(), nullptr)) continue;
            versions.push_back(version);
        }
    }

    bool sourceIsFolder() const
    {
        SDL_PathInfo path_info;
        return !game_source.empty() && SDL_GetPathInfo(game_source.c_str(), &path_info) && path_info.type == SDL_PATHTYPE_DIRECTORY;
    }

    // The chosen disc's file or folder name, or why there is none.
    std::string discDetail() const
    {
        if (game_source.empty()) return extracted() ? "Already extracted" : "No disc chosen";
        const size_t slash = game_source.find_last_of('/');
        return game_source.substr(slash == std::string::npos ? 0 : slash + 1);
    }

    std::string buildStatus() const
    {
        std::string line = game_source.empty() ? (extracted() ? "Disc: the one already extracted. " : "No disc chosen. ")
                                               : "Disc: " + discDetail() + ". ";
        line += built() ? installedText() + ". Build again after an update or for another disc"
                        : "Not built yet: choose your DOA3 disc (Japan 3.1, USA or Europe), then Build";
        return line;
    }

    // Takes an ISO, a disc folder or its default.xbe from a dialog or a drop; anything else is refused.
    void useDisc(std::string path)
    {
        if (build != nullptr) { build_info = "Wait for the build to finish"; return; }
        SDL_PathInfo path_info;
        const bool exists = SDL_GetPathInfo(path.c_str(), &path_info);
        const auto ends = [&](const char *suffix) {
            const size_t n = SDL_strlen(suffix);
            return path.size() >= n && SDL_strcasecmp(path.c_str() + path.size() - n, suffix) == 0;
        };
        if (exists && path_info.type == SDL_PATHTYPE_FILE && ends("default.xbe")) path.erase(path.find_last_of('/'));
        else if (!exists || (path_info.type == SDL_PATHTYPE_FILE ? !ends(".iso") : path_info.type != SDL_PATHTYPE_DIRECTORY)) {
            build_info = "Choose an Xbox .iso, or a disc folder with default.xbe";
            menu = kGamePage;
            in_page = true;
            row = kDiscRow;
            return;
        }
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        game_source = path;
        SDL_CreateDirectory((root + "/private").c_str());
        std::ofstream(root + "/private/game-source.txt", std::ios::trunc) << game_source << '\n';
        menu = kGamePage;
        in_page = true;
        row = kBuildRow;
        build_info = buildStatus();
    }

    // The dialog may call back from another thread, so the path goes through the event queue.
    static void SDLCALL discChosen(void *, const char *const *files, int)
    {
        if (files == nullptr || files[0] == nullptr) return;
        SDL_Event event{};
        event.type = SDL_EVENT_USER;
        event.user.data1 = SDL_strdup(files[0]);
        SDL_PushEvent(&event);
    }

    void chooseDisc(bool folder)
    {
        static const SDL_DialogFileFilter iso[] = {{"Xbox disc image", "iso"}, {"All files", "*"}};
        if (folder) SDL_ShowOpenFolderDialog(discChosen, nullptr, window, nullptr, false);
        else SDL_ShowOpenFileDialog(discChosen, nullptr, window, iso, 2, nullptr, false);
    }

    static bool onSteamOS()
    {
        std::ifstream file("/etc/os-release");
        for (std::string line; std::getline(file, line);)
            if (line == "ID=steamos") return true;
        return false;
    }

    void startBuild()
    {
        if (build != nullptr) return;
        if (work == Work::Installing) { build_info = "Wait for the update to finish"; return; }
        if (game_source.empty() && !extracted()) { build_info = "Choose your DOA3 ISO or disc folder first"; return; }
        SDL_CreateDirectory((root + "/private").c_str());
        // SteamOS has no compiler, so its script builds in a container. The child runs in its own session, so
        // stopping the build can signal the whole group; its output goes to the log, and it reads no input.
        const std::string script = root + (onSteamOS() ? "/build_steamdeck.sh" : "/build_game.sh");
        const std::string log = root + "/private/build.log";
        const char *flag = choice[MOVIES] ? "--movies" : "--no-movies";
        const char *shell = "export PYTHONUNBUFFERED=1 PYTHONIOENCODING=utf-8; log=$1; shift; "
                            "if command -v setsid >/dev/null; then exec setsid \"$@\" >\"$log\" 2>&1 </dev/null; fi; "
                            "exec \"$@\" >\"$log\" 2>&1 </dev/null";
        std::vector<const char *> args = {"/bin/sh", "-c", shell, "sh", log.c_str(), script.c_str()};
        if (!game_source.empty()) args.push_back(game_source.c_str());
        args.push_back(flag);
        args.push_back(nullptr);
        build = SDL_CreateProcess(args.data(), false);
        if (build == nullptr) { build_info = std::string("Cannot start the build: ") + SDL_GetError(); return; }
        build_pid = static_cast<int>(SDL_GetNumberProperty(SDL_GetProcessProperties(build), SDL_PROP_PROCESS_PID_NUMBER, 0));
        stop_armed = false;
        cancel_until = 0;
        build_start = SDL_GetTicks();
        progress = "Building 00:00 Starting...";
        clampScroll();
    }

    // The last non-empty line of the build log, cut to 75 characters.
    std::string logTail() const
    {
        std::ifstream file(root + "/private/build.log", std::ios::binary | std::ios::ate);
        if (!file) return "";
        const std::streamoff size = file.tellg();
        file.seekg(std::max<std::streamoff>(0, size - 4096));
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        text.erase(text.find_last_not_of(" \n") + 1);
        text.erase(0, text.rfind('\n') + 1);
        return utf8Truncate(text, 75);
    }

    // Shows the build's latest line while it runs, and its outcome once it has exited.
    void pollBuild()
    {
        if (build == nullptr) return;
        int code = 0;
        if (!SDL_WaitProcess(build, false, &code)) {
            const Uint64 now = SDL_GetTicks();
            if (now >= next_log) {
                next_log = now + 500;
                const Uint64 seconds = (now - build_start) / 1000;
                char clock[16];
                std::snprintf(clock, sizeof clock, "%02d:%02d ", static_cast<int>(seconds / 60), static_cast<int>(seconds % 60));
                progress = std::string("Building ") + clock + logTail();
            }
            return;
        }
        SDL_DestroyProcess(build);
        build = nullptr;
        progress.clear();
        const std::string chosen = chosenName();
        refreshInstalled();
        chooseVersion(chosen);
        menu = kGamePage;
        in_page = true;
        if (code == 0) {
            build_info = "Build complete. Choose Start Game to play";
            row = kPlayRow;
        } else {
            build_info = "Build failed (see private/build.log): " + logTail();
            row = kBuildRow;
        }
    }

    // Signals the build's whole process group, then collects it.
    void stopBuild()
    {
        if (build == nullptr) return;
        if (build_pid > 0) {
            // The kill program, not the shell's: dash's builtin rejects "--".
            const std::string group = "-" + std::to_string(build_pid);
            const char *kill[] = {"kill", "-s", "TERM", "--", group.c_str(), nullptr};
            if (SDL_Process *signal = SDL_CreateProcess(kill, false)) {
                SDL_WaitProcess(signal, true, nullptr);
                SDL_DestroyProcess(signal);
            }
        }
        SDL_KillProcess(build, true);
        SDL_WaitProcess(build, true, nullptr);
        SDL_DestroyProcess(build);
        build = nullptr;
        progress.clear();
        cancel_until = 0;
        build_info = "Build cancelled";
    }

    // Cancel asks first: the first press arms it for four seconds, and a second one stops the build.
    void cancelBuild()
    {
        if (build == nullptr) return;
        const Uint64 now = SDL_GetTicks();
        if (now < cancel_until) { stopBuild(); return; }
        cancel_until = now + 4000;
        build_info = "Press Cancel again to stop the build";
    }

    // Checks for a newer release, or installs the one found. A quiet check says nothing unless it finds one.
    void startUpdate(bool quietly)
    {
        if (work != Work::Idle) return;
        quiet = quietly;
        const bool install = pending;
        const std::string script = root + "/tools/update.py";
        // The interpreter run_game.sh and build_game.sh prefer, else python3 on PATH.
        std::string python = root + "/private/venv/bin/python3";
        if (!SDL_GetPathInfo(python.c_str(), nullptr)) python = "python3";
        const char *args[] = {python.c_str(), script.c_str(), install ? "install" : "check", nullptr};
        update = SDL_CreateProcess(args, true);
        if (update == nullptr) {
            if (!quiet) info[kUpdatePage] = std::string("Cannot run python3: ") + SDL_GetError();
            return;
        }
        work = install ? Work::Installing : Work::Checking;
        if (!quiet) info[kUpdatePage] = install ? "Downloading the update" : "Checking for updates";
    }

    // Collects the update process once it has exited and shows its last line.
    void pollUpdate()
    {
        int code = 0;
        if (update == nullptr || !SDL_WaitProcess(update, false, &code)) return;
        char *data = static_cast<char *>(SDL_ReadProcess(update, nullptr, nullptr));
        SDL_DestroyProcess(update);
        update = nullptr;
        work = Work::Idle;
        std::string output(data != nullptr ? data : "");
        SDL_free(data);
        output.erase(output.find_last_not_of(" \r\n") + 1);
        output.erase(0, output.rfind('\n') + 1);
        // Any other code, such as a crash, is a failure and keeps what an earlier check found.
        if (code == UPDATE_CURRENT || code == UPDATE_AVAILABLE || code == UPDATE_INSTALLED) pending = code == UPDATE_AVAILABLE;
        // The footer fits one 75-character line above the settings.
        if (!quiet || code == UPDATE_AVAILABLE)
            info[kUpdatePage] = output.empty() ? "update.py exited with " + std::to_string(code) : output.substr(0, 75);
    }

    // Play and exit wait for an install, which replaces the tools; this shows why on the update page.
    bool waitForInstall()
    {
        if (work != Work::Installing) return false;
        menu = kUpdatePage;
        in_page = false;
        info[kUpdatePage] = "Wait for the update to finish";
        return true;
    }

    // Leaving needs an install to finish, and a running build to be stopped, which takes a second request.
    int exitRequested()
    {
        if (waitForInstall()) return -1;
        if (build != nullptr && !stop_armed) {
            stop_armed = true;
            menu = kGamePage;
            in_page = false;
            build_info = "A build is running. Exit again to stop it";
            return -1;
        }
        return 1;
    }

    // Start Game from the Game page or the rail: 0 once the game is built, else -1 and the row to fix it.
    int play()
    {
        if (waitForInstall()) return -1;
        if (build != nullptr || !built()) {
            menu = kGamePage;
            in_page = true;
            row = build != nullptr || !game_source.empty() || extracted() ? kBuildRow : kDiscRow;
            clampScroll();
            build_info = build != nullptr ? "Wait for the build to finish" : "Build the game first";
            return -1;
        }
        return 0;
    }

    // A on the rail enters the page; on a row it runs the row's action.
    int accept()
    {
        if (!in_page) { in_page = true; row = 0; clampScroll(); return -1; }
        return activate(rows()[row]);
    }

    // B leaves the rows for the rail, and the rail closes the launcher (when can_close).
    int back(bool can_close)
    {
        if (in_page) { in_page = false; return -1; }
        return can_close ? exitRequested() : -1;
    }

    // On the rail, up and down change the page and right enters it. In the rows, up and down move
    // (wrapping), left and right change a value, and left on a button returns to the rail.
    void move(int dx, int dy)
    {
        if (!in_page) {
            if (dy != 0) switchPage(dy);
            else if (dx > 0) accept();
        } else if (dx != 0) {
            if (!isButton(rows()[row])) change(rows()[row], dx);
            else if (dx < 0) in_page = false;
        } else if (dy != 0) {
            row = wrapIndex(row + dy, static_cast<int>(rows().size()));
            clampScroll();
        }
    }

    // LB/RB, Q/E, Tab and Page Up/Down switch pages from anywhere; the cursor starts at the top.
    void switchPage(int step)
    {
        menu = wrapIndex(menu + step, kPageCount);
        row = 0;
        scroll_px = 0;
        hover_row = -1;
        hover_seg = -1;
        reset_armed_page = -1;
    }

    void setHandCursor(bool hand)
    {
        if (hand == using_hand) return;
        using_hand = hand;
        SDL_Cursor *target = hand ? hand_cursor : arrow_cursor;
        if (target != nullptr) SDL_SetCursor(target);
    }

    void fill(const SDL_FRect &rect, Color color, Uint8 alpha = 255)
    {
        SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, alpha);
        SDL_RenderFillRect(renderer, &rect);
    }

    void outline(const SDL_FRect &rect, Color color, Uint8 alpha = 255)
    {
        SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, alpha);
        SDL_RenderRect(renderer, &rect);
    }

    // scale 2 draws 16x16 glyphs; coordinates stay on the 640x400 canvas.
    void text(float x, float y, const std::string &value, Color color, float scale = 1)
    {
        SDL_SetRenderScale(renderer, scale, scale);
        SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, 255);
        SDL_RenderDebugText(renderer, x / scale, y / scale, value.c_str());
        SDL_SetRenderScale(renderer, 1, 1);
    }

    // Silver text over a dark drop shadow, as on the title logo.
    void chrome(float x, float y, const std::string &value, float scale)
    {
        text(x + scale, y + scale, value, kDark, scale);
        text(x, y, value, {214, 216, 217}, scale);
    }

    void draw()
    {
        SDL_SetRenderDrawColor(renderer, 16, 13, 12, 255);
        SDL_RenderClear(renderer);
        if (background != nullptr) SDL_RenderTexture(renderer, background, nullptr, nullptr);
        // Soft dark scrim across the workspace so text stays crisp over the backdrop.
        fill({kRailW, kTopH, kWidth - kRailW, kHeight - kTopH}, {16, 13, 12}, 228);

        // Left rail.
        fill({0, kTopH, kRailW, kHeight - kTopH}, kRail, 248);
        fill({kRailW, kTopH, 1, kHeight - kTopH}, kWhite, 22);

        // Slim top status bar.
        fill({0, 0, kWidth, kTopH}, kBar, 250);
        fill({0, kTopH, kWidth, 1}, kWhite, 22);
        text(12, (kTopH - 8) / 2, "DEAD OR ALIVE 3", kSoft);
        const float dot_x = 12 + 15 * 8 + 12;
        fill({dot_x, kTopH / 2 - 3, 6, 6}, pending || !built() ? kGold : kReady);
        text(dot_x + 10, (kTopH - 8) / 2, pending ? "Update available" : built() ? "Ready to play" : "Not built yet", kMuted);

        // Rail items.
        float ny = kTopH + 12;
        for (int m = 0; m < kPageCount; ++m) {
            const SDL_FRect nr{8, ny, kRailW - 16, 26};
            tab_rects[m] = nr;
            const bool active = m == menu, hovered = m == hover_tab;
            if (active) {
                fill(nr, kGold, in_page ? 30 : 58);
                outline(nr, kGold, in_page ? 90 : 230);
            } else if (hovered) {
                fill(nr, kWhite, 16);
            }
            text(nr.x + 10, nr.y + 9, kPages[m].name, active || hovered ? kWhite : kSoft);
            if (active || (m == kUpdatePage && pending))
                fill({nr.x + nr.w - 12, nr.y + nr.h / 2 - 2, 4, 4}, kGold);
            ny += 30;
        }

        // Bottom pinned Play button + quiet Discord link.
        fill({10, kHeight - 76, kRailW - 20, 1}, kWhite, 20);
        play_rect = {8, kHeight - 68, kRailW - 16, 30};
        const bool busy = build != nullptr || work == Work::Installing;
        fill(play_rect, busy ? kWhite : hover_play ? kGoldHover : kGold, busy ? (hover_play ? 28 : 16) : 255);
        if (busy) outline(play_rect, kWhite, 42);
        const std::string cta = build != nullptr ? "Building..." : busy ? "Working..."
            : built() ? (gamepad_mode ? "Play (START)" : "Play (F5)")
            : game_source.empty() && !extracted() ? "Choose Disc" : "Build";
        text(play_rect.x + (play_rect.w - cta.size() * 8.0f) / 2.0f, play_rect.y + 11, cta, busy ? kWhite : kDark);

        discord_rect = {8, kHeight - 32, kRailW - 16, 22};
        if (hover_discord) fill(discord_rect, {88, 101, 242}, 52);
        text(discord_rect.x + 10, discord_rect.y + 7, "Join Discord", hover_discord ? kWhite : kMuted);

        // Right workspace header, or the Game page's hero card.
        const Page &page = kPages[menu];
        reset_rect = {0, 0, 0, 0};
        if (menu == kGamePage) {
            const SDL_FRect hero{kContentX, kHeaderY, kContentW, kGameHeroH};
            if (background != nullptr) {
                // The sunset and the cliff: the picture's full width from just under its top edge, at the card's shape.
                float bw = 0, bh = 0;
                SDL_GetTextureSize(background, &bw, &bh);
                const SDL_FRect src{0, bh * 0.075f, bw, bw * hero.h / hero.w};
                SDL_RenderTexture(renderer, background, &src, &hero);
            }
            for (float y = hero.y; y < hero.y + hero.h; y += 2) {
                const float t = (y - hero.y) / hero.h;
                const Uint8 a = static_cast<Uint8>(t < 0.5f ? 24 + t * 120 : 84 + (t - 0.5f) * 310);
                fill({hero.x, y, hero.w, 2}, {14, 11, 10}, a);
            }
            const float logo_right = hero.x + hero.w - 14;
            chrome(logo_right - 24 - 8 - 13 * 12, hero.y + 18, "DEAD OR ALIVE", 1.5f);
            chrome(logo_right - 24, hero.y + 10, "3", 3.0f);

            const std::string separator = "  \xC2\xB7  ";
            text(hero.x + 14, hero.y + hero.h - 36, built() ? "Ready to Fight" : "Build Required", kWhite, 1.5f);
            text(hero.x + 14, hero.y + hero.h - 18,
                 built() ? chosenName() + separator + choiceText(RESOLUTION, choice[RESOLUTION]) + separator + choiceText(WIDESCREEN, choice[WIDESCREEN])
                         : utf8Truncate(discDetail(), 55), kSoft);
            outline(hero, kWhite, 34);
        } else {
            text(kContentX, kHeaderY, page.name, kWhite, 2.0f);
            text(kContentX, kHeaderY + 20, utf8Truncate(page.info, 40), kMuted);
            if (page.has_defaults) {
                const bool armed = reset_armed_page == menu && SDL_GetTicks() < reset_armed_until;
                const std::string rlabel = armed ? "Confirm Reset?" : "Reset Defaults";
                const float rw = static_cast<float>(rlabel.size() * 8 + 16);
                reset_rect = {kContentRight - rw, kHeaderY + 2, rw, 20};
                fill(reset_rect, armed ? kGold : kWhite, armed ? 56 : (hover_reset ? 26 : 14));
                outline(reset_rect, armed ? kGold : kWhite, armed ? 220 : (hover_reset ? 64 : 28));
                text(reset_rect.x + 8, reset_rect.y + 6, rlabel, armed ? kGold : (hover_reset ? kWhite : kSoft));
            }
            fill({kContentX, kListTopY - 4, kContentW, 1}, kWhite, 22);
        }

        // Scrollable grouped rows list.
        clampScroll(false);
        const auto &r = rows();
        std::vector<float> y_tops;
        float total_h = 0;
        computeRowLayout(y_tops, total_h);
        const float list_top = listStartY(), list_bot = listBottom(), rh = currentRowH();
        const bool has_scroll = max_scroll_px > 1.0f;
        const float list_right = has_scroll ? kContentRight - 10 : kContentRight;
        row_rects.assign(r.size(), {0, 0, 0, 0});
        seg_rects.assign(r.size(), {});

        const SDL_Rect list_clip{static_cast<int>(kContentX - 2), static_cast<int>(list_top),
                                 static_cast<int>(kContentW + 4), static_cast<int>(std::max(1.0f, list_bot - list_top))};
        SDL_SetRenderClipRect(renderer, &list_clip);
        for (size_t i = 0; i < r.size(); ++i) {
            const int item = r[i];
            const float ry = list_top + y_tops[i] - scroll_px;
            if (kRows[item].section != nullptr) {
                const float sy = ry - kSectionH;
                if (sy + kSectionH >= list_top && sy <= list_bot) {
                    const char *sec = kRows[item].section;
                    const float sw = static_cast<float>(SDL_strlen(sec) * 8);
                    text(kContentX + 2, sy + 4, sec, kMuted);
                    fill({kContentX + sw + 10, sy + 8, std::max(0.0f, list_right - (kContentX + sw + 10)), 1}, kWhite, 20);
                }
            }
            if (ry + rh < list_top || ry > list_bot) continue;

            const SDL_FRect rr{kContentX, ry, list_right - kContentX, rh};
            row_rects[i] = rr;
            const bool selected = in_page && static_cast<int>(i) == row;
            const bool hovered = static_cast<int>(i) == hover_row;
            if (selected) {
                fill(rr, kGold, 26);
                outline(rr, kGold, 80);
            } else if (hovered) {
                fill(rr, kWhite, 12);
            }

            text(rr.x + 8, rr.y + (rr.h - 8) / 2.0f, kRows[item].label, selected ? kWhite : kSoft);

            if (isButton(item)) {
                const std::string verb = valueText(item);
                const float bw = std::max(72.0f, static_cast<float>(verb.size() * 8 + 16));
                const SDL_FRect btn{rr.x + rr.w - bw - 6, rr.y + (rr.h - 18) / 2.0f, bw, 18};
                seg_rects[i] = {btn};
                fill(btn, hovered ? kGold : kWhite, hovered ? 44 : (selected ? 28 : 16));
                outline(btn, hovered ? kGold : kWhite, hovered ? 160 : 38);
                text(btn.x + (btn.w - verb.size() * 8.0f) / 2.0f, btn.y + 5, verb, kWhite);
                std::string detail = rowDetail(item);
                const size_t room = static_cast<size_t>(std::max(0.0f, btn.x - (rr.x + 128) - 10) / 8.0f);
                if (detail.size() > room) detail = room > 3 ? detail.substr(0, room - 3) + "..." : "";
                if (!detail.empty()) text(btn.x - detail.size() * 8.0f - 10, rr.y + (rr.h - 8) / 2.0f, detail, kMuted);
            } else if (kRows[item].is_toggle) {
                const bool on = choice[item] != 0;
                const SDL_FRect track{rr.x + rr.w - 38, rr.y + (rr.h - 14) / 2.0f, 32, 14};
                seg_rects[i] = {track};
                const char *lbl = on ? "On" : "Off";
                text(track.x - SDL_strlen(lbl) * 8 - 8, rr.y + (rr.h - 8) / 2.0f, lbl, on ? kGold : kMuted);
                fill(track, on ? kGold : kWhite, on ? 255 : 22);
                outline(track, on ? kGold : kWhite, on ? 255 : 50);
                const float kx = on ? track.x + track.w - 12 : track.x + 2;
                fill({kx, track.y + 2, 10, 10}, on ? kDark : kWhite);
            } else {
                const int n = std::max(1, count(item)); // "None" stands in for a version that is not built
                std::vector<float> sws(n);
                float total_w = 0;
                for (int s = 0; s < n; ++s) {
                    sws[s] = std::max(34.0f, static_cast<float>(choiceText(item, s).size() * 8 + 10));
                    total_w += sws[s];
                }
                const float tray_h = 18, tray_x = rr.x + rr.w - total_w - 6, tray_y = rr.y + (rr.h - tray_h) / 2.0f;
                const SDL_FRect tray{tray_x, tray_y, total_w, tray_h};
                fill(tray, kWhite, 12);
                seg_rects[i].resize(n);
                float sx = tray_x;
                for (int s = 0; s < n; ++s) {
                    const SDL_FRect sr{sx, tray_y, sws[s], tray_h};
                    seg_rects[i][s] = sr;
                    const bool active = s == choice[item];
                    const bool seg_hot = hovered && hover_seg == s;
                    if (active) fill({sr.x + 1, sr.y + 1, sr.w - 2, sr.h - 2}, selected || seg_hot ? kGoldHover : kGold);
                    else if (seg_hot) fill({sr.x + 1, sr.y + 1, sr.w - 2, sr.h - 2}, kWhite, 26);
                    const std::string label = choiceText(item, s);
                    text(sr.x + (sr.w - label.size() * 8.0f) / 2.0f, sr.y + 5, label, active ? kDark : (seg_hot ? kWhite : kSoft));
                    sx += sws[s];
                }
                outline(tray, kWhite, 28);
            }
        }
        SDL_SetRenderClipRect(renderer, nullptr);

        if (has_scroll) {
            const float track_x = kContentRight - 4;
            const float view_h = std::max(30.0f, list_bot - list_top);
            const float thumb_h = std::max(20.0f, view_h * view_h / std::max(view_h, total_h));
            const float thumb_y = list_top + (view_h - thumb_h) * (scroll_px / max_scroll_px);
            fill({track_x, list_top, 3, view_h}, kWhite, 22);
            fill({track_x, thumb_y, 3, thumb_h}, kGold, 160);
        }

        // The task strip above the footer while a build runs or an update installs.
        cancel_rect = {0, 0, 0, 0};
        if (hasTaskBar()) {
            const SDL_FRect strip{kContentX, kTaskBarY, kContentW, kTaskBarH};
            fill(strip, kGold, 30);
            outline(strip, kGold, 90);
            float text_right = strip.x + strip.w - 8;
            if (canCancelTask()) {
                cancel_rect = {strip.x + strip.w - 60, strip.y + 3, 56, strip.h - 6};
                fill(cancel_rect, hover_cancel ? kDangerHover : kDanger);
                text(cancel_rect.x + 4, cancel_rect.y + 4, "Cancel", kWhite);
                text_right = cancel_rect.x - 6;
            }
            const size_t max_bar = static_cast<size_t>((text_right - (strip.x + 8)) / 8.0f);
            text(strip.x + 8, strip.y + 7, utf8Truncate(build != nullptr ? progress : "Downloading the update...", max_bar), kGold);
        }

        // Footer: what the focused row does on the left, the keys on the right when there is room.
        fill({kRailW + 1, kFooterY, kWidth - kRailW - 1, kFooterH}, kBar, 244);
        fill({kRailW + 1, kFooterY, kWidth - kRailW - 1, 1}, kWhite, 22);
        const bool ps = gamepad_mode && playstationPad();
        const std::string hint = canCancelTask()
            ? (gamepad_mode ? (ps ? "L1/R1 Page - D-Pad - Square Cancel" : "LB/RB Page - D-Pad - X Cancel")
                            : "Q/E Page - Arrows - Ctrl+C Cancel")
            : (gamepad_mode ? (ps ? "L1/R1 Page - D-Pad - Start Play" : "LB/RB Page - D-Pad - Start Play")
                            : "Q/E Page - Arrows - F5 Play");
        const std::string message = !build_info.empty() ? build_info
            : in_page ? rowInfo(r[row])
            : menu == kUpdatePage && !info[kUpdatePage].empty() ? info[kUpdatePage] : page.info;
        const size_t beside_hint = static_cast<size_t>((kContentW - hint.size() * 8.0f - 14) / 8.0f);
        const float hint_w = message.size() > 2 * beside_hint - 6 ? 0 : static_cast<float>(hint.size() * 8);
        if (hint_w > 0) text(kContentRight - hint_w, kFooterY + 15, hint, kMuted);
        const std::vector<std::string> lines = wrap(message, kContentW - hint_w - 14);
        const float start_y = lines.size() == 1 ? kFooterY + 15 : kFooterY + 9;
        for (size_t i = 0; i < lines.size(); ++i) text(kContentX, start_y + i * 12, lines[i], !build_info.empty() ? kGold : kSoft);
        SDL_RenderPresent(renderer);
    }
};

// Direction from every open gamepad's d-pad and left stick.
void heldDirection(int &dx, int &dy)
{
    dx = dy = 0;
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    for (int i = 0; ids != nullptr && i < count; ++i) {
        SDL_Gamepad *pad = SDL_GetGamepadFromID(ids[i]);
        if (pad == nullptr) continue;
        const int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
        const int y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -20000) dy = -1;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > 20000) dy = 1;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -20000) dx = -1;
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > 20000) dx = 1;
    }
    SDL_free(ids);
}

} // namespace

int main(int argc, char **argv)
{
    const std::string root = argc > 1 ? argv[1] : ".";
    const std::string settings_path = root + "/private/launcher.json";
    Settings settings = loadSettings(settings_path);

    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "launcher: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    const SDL_DisplayMode *primary = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
    const int primary_h = primary != nullptr ? primary->h : 720;
    if (settings.height == 0) settings.height = primary_h;

    // Steam sets these in Game Mode and on the Deck, where a window would only
    // be letterboxed by gamescope anyway.
    const bool fullscreen = SDL_getenv("SteamTenfoot") != nullptr || SDL_getenv("SteamDeck") != nullptr;
    SDL_Window *window = nullptr;
    Launcher launcher;
    launcher.root = root;
    launcher.refreshInstalled();
    {
        std::ifstream file(root + "/private/game-source.txt");
        std::getline(file, launcher.game_source);
    }
    if (!SDL_CreateWindowAndRenderer("Dead or Alive 3", kWidth * 2, kHeight * 2,
            fullscreen ? SDL_WINDOW_FULLSCREEN : SDL_WINDOW_RESIZABLE, &window, &launcher.renderer)) {
        std::fprintf(stderr, "launcher: cannot open a window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    launcher.window = window;
    launcher.arrow_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    launcher.hand_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    launcher.gamepad_mode = fullscreen;
    // The window icon, when private/launcher-icon.png is present (fan art, so it stays untracked).
    if (SDL_Surface *icon = SDL_LoadPNG((root + "/private/launcher-icon.png").c_str())) {
        SDL_SetWindowIcon(window, icon);
        SDL_DestroySurface(icon);
    }
    SDL_SetRenderLogicalPresentation(launcher.renderer, kWidth, kHeight, SDL_LOGICAL_PRESENTATION_INTEGER_SCALE);
    SDL_SetRenderVSync(launcher.renderer, 1);
    SDL_SetRenderDrawBlendMode(launcher.renderer, SDL_BLENDMODE_BLEND);
    // Without the picture the launcher still works on a plain fill.
    if (SDL_Surface *picture = SDL_LoadPNG((root + "/tools/launcher-background.png").c_str())) {
        launcher.background = SDL_CreateTextureFromSurface(launcher.renderer, picture);
        SDL_DestroySurface(picture);
    }

    const auto nearestHeight = [](int height) {
        return std::max(0, static_cast<int>(std::upper_bound(std::begin(kHeights), std::end(kHeights), height) - std::begin(kHeights)) - 1);
    };
    // Reset Defaults: the choice each setting has when launcher.json lacks its key.
    launcher.defaults[RESOLUTION] = nearestHeight(primary_h);
    launcher.defaults[VOLUME] = static_cast<int>(std::size(kVolumes)) - 1;
    launcher.defaults[WATER] = 1;
    launcher.defaults[SWIMSUITS] = 1;
    launcher.defaults[CHECK_UPDATES] = 1;

    launcher.choice[RESOLUTION] = nearestHeight(settings.height);
    launcher.choice[MSAA] = indexOf(kSamples, settings.msaa, 0);
    launcher.choice[VOLUME] = indexOf(kVolumes, settings.volume, launcher.defaults[VOLUME]);
    launcher.choice[WIDESCREEN] = 3; // a saved ultrawide "W:H"
    for (int i = 0; i < static_cast<int>(std::size(kScreens)); ++i) {
        if (settings.screen == kScreens[i]) launcher.choice[WIDESCREEN] = i;
    }
    launcher.choice[DISPLAY_MODE] = 0;
    for (int i = 0; i < static_cast<int>(std::size(kDisplayModes)); ++i) {
        if (settings.display_mode == lower(kDisplayModes[i])) launcher.choice[DISPLAY_MODE] = i;
    }
    launcher.choice[HUD] = settings.stretch_hud ? 1 : 0;
    launcher.choice[WATER] = settings.enhanced_water ? 1 : 0;
    launcher.choice[FREE_CAMERA] = settings.free_camera ? 1 : 0;
    launcher.choice[SWIMSUITS] = settings.swimsuits ? 1 : 0;
    launcher.choice[START_FAVORITE] = settings.start_favorite ? 1 : 0;
    launcher.choice[CHECK_UPDATES] = settings.check_updates ? 1 : 0;
    launcher.choice[MOVIES] = settings.movies ? 1 : 0;
    launcher.chooseVersion(settings.version);
    launcher.row = launcher.built() ? kPlayRow : kDiscRow;
    if (settings.check_updates) launcher.startUpdate(true);
    const auto shown = [&launcher](Settings settings) {
        settings.height = kHeights[launcher.choice[RESOLUTION]];
        settings.msaa = kSamples[launcher.choice[MSAA]];
        settings.volume = kVolumes[launcher.choice[VOLUME]];
        settings.screen = kScreens[launcher.choice[WIDESCREEN]];
        settings.display_mode = lower(kDisplayModes[launcher.choice[DISPLAY_MODE]]);
        if (launcher.choice[WIDESCREEN] == 3) {
            // The primary screen's own shape when it is wider than 16:9 (at most the
            // runtime's 4:1), else 21:9 (2560x1080).
            const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
            settings.screen = mode != nullptr && mode->w * 9 > mode->h * 16
                ? std::to_string(std::min(mode->w, mode->h * 4)) + ":" + std::to_string(mode->h)
                : "64:27";
        }
        settings.stretch_hud = launcher.choice[HUD] != 0;
        settings.enhanced_water = launcher.choice[WATER] != 0;
        settings.free_camera = launcher.choice[FREE_CAMERA] != 0;
        settings.swimsuits = launcher.choice[SWIMSUITS] != 0;
        settings.start_favorite = launcher.choice[START_FAVORITE] != 0;
        settings.check_updates = launcher.choice[CHECK_UPDATES] != 0;
        settings.movies = launcher.choice[MOVIES] != 0;
        // Play, and the next start, keep the version the row shows; without one the saved name stays.
        if (!launcher.versions.empty()) settings.version = launcher.chosenName();
        return settings;
    };
    // A plain exit keeps an untouched saved ultrawide; play saves what the row shows.
    const int shown_screen = launcher.choice[WIDESCREEN];
    Settings opened = shown(settings);
    if (shown_screen == 3) opened.screen = settings.screen;

    int result = -1;
    int held_dx = 0, held_dy = 0;
    Uint64 next_repeat = 0;
    while (result < 0) {
        SDL_Event event;
        while (result < 0 && SDL_PollEvent(&event)) {
            SDL_ConvertEventToRenderCoordinates(launcher.renderer, &event);
            switch (event.type) {
            case SDL_EVENT_QUIT:
                result = launcher.exitRequested();
                break;
            case SDL_EVENT_USER: // a chosen disc from the file dialog
                launcher.useDisc(static_cast<char *>(event.user.data1));
                SDL_free(event.user.data1);
                break;
            case SDL_EVENT_DROP_FILE:
                launcher.useDisc(event.drop.data);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                SDL_OpenGamepad(event.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                launcher.gamepad_mode = true;
                launcher.clearNotice();
                if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) result = launcher.accept();
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_START) result = launcher.play();
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST || event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)
                    result = launcher.back(true);
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_WEST) launcher.cancelBuild();
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) launcher.switchPage(-1);
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) launcher.switchPage(1);
                break;
            case SDL_EVENT_KEY_DOWN: {
                launcher.gamepad_mode = false;
                launcher.clearNotice();
                const SDL_Keymod mods = event.key.mod;
                const bool no_mod = (mods & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) == 0;
                if (event.key.key == SDLK_F5) { result = launcher.play(); break; }
                if (event.key.key == SDLK_C && (mods & SDL_KMOD_CTRL) != 0) { launcher.cancelBuild(); break; }
                if (event.key.key == SDLK_TAB && no_mod) { launcher.switchPage((mods & SDL_KMOD_SHIFT) != 0 ? -1 : 1); break; }
                switch (event.key.key) {
                case SDLK_UP: launcher.move(0, -1); break;
                case SDLK_W: if (no_mod) launcher.move(0, -1); break;
                case SDLK_DOWN: launcher.move(0, 1); break;
                case SDLK_S: if (no_mod) launcher.move(0, 1); break;
                case SDLK_LEFT: launcher.move(-1, 0); break;
                case SDLK_A: if (no_mod) launcher.move(-1, 0); break;
                case SDLK_RIGHT: launcher.move(1, 0); break;
                case SDLK_D: if (no_mod) launcher.move(1, 0); break;
                case SDLK_Q: if (no_mod) launcher.switchPage(-1); break;
                case SDLK_PAGEUP: launcher.switchPage(-1); break;
                case SDLK_E: if (no_mod) launcher.switchPage(1); break;
                case SDLK_PAGEDOWN: launcher.switchPage(1); break;
                case SDLK_RETURN:
                case SDLK_SPACE: result = launcher.accept(); break;
                case SDLK_ESCAPE: result = launcher.back(true); break;
                case SDLK_BACKSPACE: result = launcher.back(false); break;
                default: break;
                }
                break;
            }
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                launcher.hover_tab = launcher.hover_row = launcher.hover_seg = -1;
                launcher.hover_cancel = launcher.hover_play = launcher.hover_reset = launcher.hover_discord = false;
                launcher.setHandCursor(false);
                break;
            case SDL_EVENT_MOUSE_MOTION: {
                // Hovering a row focuses it.
                const float mx = event.motion.x, my = event.motion.y;
                const int i = launcher.hitRow(mx, my);
                launcher.hover_tab = launcher.hitTab(mx, my);
                launcher.hover_row = i;
                launcher.hover_seg = launcher.hitSeg(i, mx, my);
                launcher.hover_cancel = pointInRect(mx, my, launcher.cancel_rect);
                launcher.hover_play = pointInRect(mx, my, launcher.play_rect);
                launcher.hover_reset = pointInRect(mx, my, launcher.reset_rect);
                launcher.hover_discord = pointInRect(mx, my, launcher.discord_rect);
                if (i >= 0) { launcher.in_page = true; launcher.row = i; }
                launcher.setHandCursor(launcher.hover_tab >= 0 || i >= 0 || launcher.hover_cancel || launcher.hover_play ||
                                       launcher.hover_reset || launcher.hover_discord);
                break;
            }
            case SDL_EVENT_MOUSE_WHEEL:
                if (launcher.max_scroll_px > 0.5f)
                    launcher.scroll_px = std::clamp(launcher.scroll_px + (event.wheel.y > 0 ? -36.0f : 36.0f), 0.0f, launcher.max_scroll_px);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                // Touch arrives as mouse input. A tap on a button row runs it, on a switch flips it, and
                // on a choice picks the segment tapped (a tap beside the segments steps to the next).
                if (event.button.button != SDL_BUTTON_LEFT) break; // right-click never closes the launcher
                launcher.gamepad_mode = false;
                launcher.clearNotice();
                const float x = event.button.x, y = event.button.y;
                if (pointInRect(x, y, launcher.discord_rect)) { SDL_OpenURL(kDiscordUrl); break; }
                if (pointInRect(x, y, launcher.play_rect)) { result = launcher.pressPrimaryCta(); break; }
                if (pointInRect(x, y, launcher.reset_rect)) { launcher.resetCurrentPage(); break; }
                if (pointInRect(x, y, launcher.cancel_rect)) { launcher.cancelBuild(); break; }
                const int m = launcher.hitTab(x, y);
                if (m >= 0) {
                    if (m != launcher.menu) {
                        launcher.menu = m;
                        launcher.row = 0;
                        launcher.scroll_px = 0;
                        launcher.hover_row = launcher.hover_seg = -1;
                        launcher.reset_armed_page = -1;
                    }
                    launcher.in_page = true;
                    break;
                }
                const int i = launcher.hitRow(x, y);
                if (i < 0) break;
                launcher.in_page = true;
                launcher.row = i;
                const int item = launcher.rows()[i];
                const int seg = launcher.hitSeg(i, x, y);
                if (Launcher::isButton(item) || kRows[item].is_toggle || seg < 0 || seg >= launcher.count(item)) result = launcher.activate(item);
                else launcher.choice[item] = seg;
                break;
            }
            default:
                break;
            }
        }

        // D-pad and stick: one step on press, then repeat while held.
        int dx, dy;
        heldDirection(dx, dy);
        if (dx != 0) dy = 0; // a diagonal changes a value without also moving the row
        const Uint64 now = SDL_GetTicks();
        if (dx != held_dx || dy != held_dy) {
            held_dx = dx;
            held_dy = dy;
            next_repeat = now + 350;
            if (dx || dy) {
                launcher.gamepad_mode = true;
                launcher.clearNotice();
                launcher.move(dx, dy);
            }
        } else if ((dx || dy) && now >= next_repeat) {
            next_repeat = now + 120;
            launcher.gamepad_mode = true;
            launcher.move(dx, dy);
        }
        launcher.pollUpdate();
        launcher.pollBuild();
        if (result < 0) launcher.draw();
    }

    // Settings hold after a plain exit too, so the game plays with them later.
    {
        settings = shown(settings);
        if (result != 0 && launcher.choice[WIDESCREEN] == shown_screen) settings.screen = opened.screen;
        if (!saveSettings(settings_path, settings, opened)) {
            std::fprintf(stderr, "launcher: cannot write %s\n", settings_path.c_str());
            if (result == 0) result = 1;
        }
    }
    SDL_DestroyTexture(launcher.background);
    if (launcher.arrow_cursor != nullptr) SDL_DestroyCursor(launcher.arrow_cursor);
    if (launcher.hand_cursor != nullptr) SDL_DestroyCursor(launcher.hand_cursor);
    launcher.stopBuild(); // a second exit request while a build ran
    // Every quit path waits for an install, so only a check can still be running here; stop it rather than leave it behind.
    if (launcher.update != nullptr) {
        SDL_KillProcess(launcher.update, true);
        SDL_WaitProcess(launcher.update, true, nullptr);
        SDL_DestroyProcess(launcher.update);
    }
    SDL_DestroyRenderer(launcher.renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
