// SPDX-License-Identifier: GPL-3.0-or-later
// Linux launcher: pick the installed version to play, resolution, display mode,
// screen shape, HUD stretch, anti-aliasing, water, volume, free camera and the
// DOAXBV swimsuit switch (with its DOAXBV disc), remember them in
// private/launcher.json, then exit 0 so run_game.py starts the game.
// Mirrors tools/launcher.cs (same 960x540 layout, typography, colors and text),
// omitting Windows-only Direct3D 11 options (Renderer, SMAA). The Game page
// builds the game from the player's disc. Gamepad, keyboard, mouse and touch
// all work, so it runs from desktop Linux and Steam Game Mode. Exits 1 when
// closed without Play.
#include "settings_file.h"

#include "imgui.h"
#include "imgui_impl_sdlrenderer3.h"

#include <SDL3/SDL.h>

#include <dlfcn.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

// Exact 960x540 scene layout of tools/launcher.cs, rendered at native window pixels.
constexpr float kW = 960.0f, kH = 540.0f, kTopH = 38.0f, kRailW = 208.0f;
constexpr float kContentX = kRailW + 28.0f, kContentRight = kW - 28.0f, kContentW = kContentRight - kContentX;
constexpr float kHeaderY = kTopH + 14.0f, kListTopY = kTopH + 62.0f;
constexpr float kGameHeroH = 188.0f, kGameListTopY = kHeaderY + kGameHeroH + 16.0f;
constexpr float kFooterY = kH - 52.0f, kFooterH = 52.0f;
constexpr float kTaskBarH = 30.0f, kTaskBarY = kFooterY - kTaskBarH - 8.0f;
constexpr float kRowH = 32.0f, kRowGap = 2.0f, kGameRowH = 42.0f, kSectionH = 22.0f, kSectionGap = 8.0f;
constexpr const char *kDiscordUrl = "https://discord.gg/dUdgUF4A";

// The Discord mark in a 24-unit box: 16 chained cubic Bezier segments (49 points), matching tools/launcher.cs.
constexpr float kDiscordOutline[] = {
    20.32f, 4.37f, 18.8f, 3.66f, 17.15f, 3.14f, 15.43f, 2.85f, 15.2f, 3.2f, 14.97f, 3.7f, 14.74f, 4.14f,
    12.9f, 3.86f, 11.06f, 3.86f, 9.25f, 4.14f, 9.08f, 3.75f, 8.84f, 3.27f, 8.63f, 2.89f,
    6.9f, 3.18f, 5.26f, 3.7f, 3.67f, 4.4f, 0.53f, 9.05f, -0.32f, 13.58f, 0.1f, 18.06f,
    2.18f, 19.62f, 4.17f, 20.53f, 6.12f, 21.14f, 6.6f, 20.5f, 7.05f, 19.83f, 7.43f, 19.12f,
    6.78f, 18.87f, 6.15f, 18.57f, 5.55f, 18.23f, 5.68f, 18.1f, 5.82f, 17.9f, 5.95f, 17.7f,
    9.88f, 19.5f, 14.13f, 19.5f, 18.01f, 17.7f, 18.13f, 17.9f, 18.26f, 18.1f, 18.45f, 18.23f,
    17.85f, 18.57f, 17.22f, 18.87f, 16.58f, 19.12f, 16.94f, 19.82f, 17.35f, 20.48f, 17.8f, 21.12f,
    19.76f, 20.51f, 21.75f, 19.6f, 23.8f, 18.09f, 24.3f, 12.9f, 22.96f, 8.4f, 20.32f, 4.37f};

const int kHeights[] = {480, 720, 1080, 1440, 2160};
const int kSamples[] = {1, 2, 4, 8};
const char *const kScreens[] = {"4:3", "16:9", "16:10", "Ultrawide"};
const char *const kDisplayModes[] = {"Auto", "Windowed", "Borderless", "Fullscreen"};
const int kFrameRates[] = {60, 120, 180, 240};
const int kVolumes[] = {0, 25, 50, 75, 100};

// Every item before CHOOSE_DISC is a setting; the rest are action buttons.
enum Item {
    RESOLUTION, MSAA, VOLUME, WIDESCREEN, HUD, DISPLAY_MODE, FPS, VRR, WATER,
    FREE_CAMERA, SWIMSUITS, START_FAVORITE, CHECK_UPDATES, MOVIES, VERSION,
    CHOOSE_DISC, CHOOSE_DOAXBV, BUILD, UPDATE, PLAY,
    ITEM_COUNT
};

struct RowDef {
    const char *label;
    int count;
    bool is_toggle;
    const char *section;
    const char *info;
};

const RowDef kRows[] = {
    {"Resolution", static_cast<int>(std::size(kHeights)), false, "Display",
     "Sets the render resolution. 480p opens in a window"},
    {"MSAA", static_cast<int>(std::size(kSamples)), false, "Image Quality",
     "Smooths polygon edges with multisampling"},
    {"Volume", static_cast<int>(std::size(kVolumes)), false, "Sound",
     "Sets the master volume"},
    {"Screen", static_cast<int>(std::size(kScreens)), false, nullptr,
     "Wider 3D view. The HUD row shapes the HUD and menus"},
    {"HUD", 2, false, nullptr,
     "On a wide screen, the HUD and menus keep 4:3 or stretch as on the Xbox"},
    {"Display Mode", static_cast<int>(std::size(kDisplayModes)), false, nullptr,
     "A window, borderless, or exclusive fullscreen. Auto keeps the window's own rule"},
    {"Frame Rate", static_cast<int>(std::size(kFrameRates)), false, nullptr,
     "Interpolates display frames past 60 Hz while game logic stays at 60 Hz"},
    {"Variable Refresh", 2, true, nullptr,
     "For G-SYNC and FreeSync displays"},
    {"Water", 2, false, nullptr,
     "The beach, the forest stream and wet floors. Original is the Xbox look"},
    {"Free Camera", 2, true, "Camera",
     "In game, F1 or a right-stick click flies the camera"},
    {"Swimsuits", 2, true, "Costumes",
     "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite, Y favorites only"},
    {"Start In Favorite", 2, true, nullptr,
     "Each fighter starts in her first favorite (L3 + X / B)"},
    {"Check At Start", 2, true, nullptr,
     "Looks for a newer release when the launcher opens"},
    {"Movies", 2, true, nullptr,
     "Off saves 3.4 GB; the game then skips every movie"},
    {"Version", 0, false, nullptr,
     "The version Start Game plays; each keeps its own saves"},
    {"DOA3 Disc", 1, false, nullptr,
     "Choose or drop your DOA3 disc: an .iso, its extracted folder, or default.xbe"},
    {"DOAXBV Disc", 1, false, nullptr, ""},
    {"Build", 1, false, nullptr,
     "Lifts and compiles the game; takes 10-20 minutes"},
    {"Update", 1, false, "Release Updates", ""},
    {"Start Game", 1, false, nullptr, ""},
};
static_assert(std::size(kRows) == ITEM_COUNT, "kRows needs one row per Item");

struct PageDef {
    const char *name;
    const char *info;
    bool has_defaults;
    std::vector<int> rows;
};

const PageDef kPages[] = {
    {"Game", "", false, {PLAY, VERSION, CHOOSE_DISC, MOVIES, BUILD}},
    {"Video", "Resolution, display mode, frame rate, screen shape and anti-aliasing", true,
     {RESOLUTION, DISPLAY_MODE, FPS, VRR, WIDESCREEN, HUD, MSAA, WATER}},
    {"Audio", "The master volume", true, {VOLUME}},
    {"Gameplay", "In game, F4 (pad: hold Back, press Start) opens PC Settings", true,
     {FREE_CAMERA, SWIMSUITS, START_FAVORITE, CHOOSE_DOAXBV}},
    {"Updates", "", true, {UPDATE, CHECK_UPDATES}},
};
constexpr int kPageCount = static_cast<int>(std::size(kPages));
constexpr int kGamePage = 0, kUpdatePage = 4;
constexpr int kPlayRow = 0, kDiscRow = 2, kBuildRow = 4;

// tools/update.py's exit codes; the last line it prints is the message to show.
enum UpdateResult { UPDATE_CURRENT = 0, UPDATE_FAILED = 1, UPDATE_AVAILABLE = 2, UPDATE_INSTALLED = 3 };
// User event codes for the SDL file dialogs.
constexpr Sint32 kEventDoa3Disc = 1, kEventDoaxbvDisc = 2;

struct Settings {
    int height = 0;
    int msaa = 1;
    int volume = 100;
    std::string screen = "4:3";
    bool stretch_hud = false;
    std::string display_mode = "auto";
    int fps = 60;
    bool vrr = false;
    bool enhanced_water = true;
    bool free_camera = false;
    bool swimsuits = true;
    bool start_favorite = false;
    bool check_updates = true;
    bool movies = true;
    std::string version;
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool empty() const { return w <= 0.0f || h <= 0.0f; }
    bool contains(float px, float py) const {
        return w > 0.0f && h > 0.0f && px >= x && px < x + w && py >= y && py < y + h;
    }
    float right() const { return x + w; }
    float bottom() const { return y + h; }
};

constexpr ImU32 rgba(int r, int g, int b, int a = 255) { return IM_COL32(r, g, b, a); }

ImU32 lerpColor(ImU32 a, ImU32 b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    const auto ch = [t](int shift, ImU32 x, ImU32 y) -> int {
        const float va = static_cast<float>((x >> shift) & 255);
        const float vb = static_cast<float>((y >> shift) & 255);
        return static_cast<int>(std::lround(va + (vb - va) * t));
    };
    return rgba(ch(IM_COL32_R_SHIFT, a, b), ch(IM_COL32_G_SHIFT, a, b),
                ch(IM_COL32_B_SHIFT, a, b), ch(IM_COL32_A_SHIFT, a, b));
}

int wrapIndex(int value, int count)
{
    return count <= 0 ? 0 : (value % count + count) % count;
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool endsWithIgnoreCase(const std::string &text, const char *suffix)
{
    const size_t n = std::strlen(suffix);
    return text.size() >= n && SDL_strcasecmp(text.c_str() + text.size() - n, suffix) == 0;
}

std::string baseName(std::string path)
{
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string dirName(std::string path)
{
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    return slash == 0 ? "/" : path.substr(0, slash);
}

std::string firstLine(const std::string &path)
{
    std::ifstream file(path);
    std::string line;
    if (!std::getline(file, line)) return "";
    if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 239 &&
        static_cast<unsigned char>(line[1]) == 187 && static_cast<unsigned char>(line[2]) == 191) {
        line.erase(0, 3);
    }
    while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
    size_t start = 0;
    while (start < line.size() && std::isspace(static_cast<unsigned char>(line[start]))) ++start;
    return line.substr(start);
}

bool isDirectory(const std::string &path)
{
    SDL_PathInfo info{};
    return !path.empty() && SDL_GetPathInfo(path.c_str(), &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

bool isFile(const std::string &path)
{
    SDL_PathInfo info{};
    return !path.empty() && SDL_GetPathInfo(path.c_str(), &info) && info.type == SDL_PATHTYPE_FILE;
}

bool isDoaxbvImage(const std::string &path)
{
    const std::string name = lower(baseName(path));
    return endsWithIgnoreCase(name, ".iso") &&
        (name.find("xtreme") != std::string::npos || name.find("doax") != std::string::npos ||
         name.find("beach") != std::string::npos);
}

// Matches tools/launcher.cs DoaxbvPath: datahdd.afs, a folder holding it, or a DOAXBV-named .iso.
std::string detectDoaxbvPath(const std::string &path)
{
    if (endsWithIgnoreCase(path, ".afs") && isFile(path)) return dirName(path);
    if (isDirectory(path) && isFile(path + "/datahdd.afs")) return path;
    if (isFile(path) && isDoaxbvImage(path)) return path;
    return "";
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

std::string jsonText(const std::string &text, const char *key, const char *fallback)
{
    std::string value;
    if (!jsonValue(text, key, value) || value.size() < 2 || value.front() != '"') return fallback;
    return value.substr(1, value.size() - 2);
}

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

struct Install {
    std::string name, play_disc, xbe, build_dir;
};

Settings loadSettings(const std::string &path)
{
    Settings settings;
    std::ifstream file(path);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    std::string value;
    if (jsonValue(text, "height", value)) settings.height = std::atoi(value.c_str());
    if (jsonValue(text, "msaa", value)) settings.msaa = std::atoi(value.c_str());
    if (jsonValue(text, "volume", value)) settings.volume = std::atoi(value.c_str());
    if (jsonValue(text, "widescreen", value)) settings.screen = value == "true" ? "16:9" : "4:3";
    if (jsonValue(text, "screen", value) && value.size() > 2) settings.screen = value.substr(1, value.size() - 2);
    settings.display_mode = jsonText(text, "display_mode", "auto");
    if (settings.display_mode != "windowed" && settings.display_mode != "borderless" &&
        settings.display_mode != "fullscreen") settings.display_mode = "auto";
    if (jsonValue(text, "stretch_hud", value)) settings.stretch_hud = value == "true";
    if (jsonValue(text, "fps", value))
        for (int fps : kFrameRates)
            if (value == std::to_string(fps)) settings.fps = fps;
    if (jsonValue(text, "vrr", value)) settings.vrr = value == "true";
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
    put("fps", std::to_string(settings.fps));
    flag("vrr", settings.vrr);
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

// Resolves clean sans-serif system TTF/OTF fonts via optional dlopen("libfontconfig.so.1"),
// falling back to standard Linux font paths so the binary needs no extra runtime shared library.
struct FontPaths {
    std::string regular;
    std::string bold;
    std::string logo;
    bool logo_heavy = false;
    bool logo_italic = false;
};

struct FontConfigLoader {
    void *lib = nullptr;
    void *config = nullptr;
    void *(*init_load)() = nullptr;
    void *(*name_parse)(const unsigned char *) = nullptr;
    int (*config_sub)(void *, void *, int) = nullptr;
    void (*default_sub)(void *) = nullptr;
    void *(*font_match)(void *, void *, int *) = nullptr;
    int (*get_string)(const void *, const char *, int, unsigned char **) = nullptr;
    void (*pattern_destroy)(void *) = nullptr;
    void (*config_destroy)(void *) = nullptr;

    FontConfigLoader()
    {
        lib = dlopen("libfontconfig.so.1", RTLD_LAZY);
        if (lib == nullptr) return;
        init_load = reinterpret_cast<void *(*)()>(dlsym(lib, "FcInitLoadConfigAndFonts"));
        name_parse = reinterpret_cast<void *(*)(const unsigned char *)>(dlsym(lib, "FcNameParse"));
        config_sub = reinterpret_cast<int (*)(void *, void *, int)>(dlsym(lib, "FcConfigSubstitute"));
        default_sub = reinterpret_cast<void (*)(void *)>(dlsym(lib, "FcDefaultSubstitute"));
        font_match = reinterpret_cast<void *(*)(void *, void *, int *)>(dlsym(lib, "FcFontMatch"));
        get_string = reinterpret_cast<int (*)(const void *, const char *, int, unsigned char **)>(dlsym(lib, "FcPatternGetString"));
        pattern_destroy = reinterpret_cast<void (*)(void *)>(dlsym(lib, "FcPatternDestroy"));
        config_destroy = reinterpret_cast<void (*)(void *)>(dlsym(lib, "FcConfigDestroy"));
        if (init_load && name_parse && config_sub && default_sub && font_match && get_string &&
            pattern_destroy && config_destroy) {
            config = init_load();
        }
    }

    ~FontConfigLoader()
    {
        if (config != nullptr && config_destroy != nullptr) config_destroy(config);
        if (lib != nullptr) dlclose(lib);
    }

    bool match(const char *query, const char *want_family, std::string &path_out, std::string *style_out = nullptr) const
    {
        if (config == nullptr) return false;
        void *pat = name_parse(reinterpret_cast<const unsigned char *>(query));
        if (pat == nullptr) return false;
        config_sub(config, pat, 0); // FcMatchPattern
        default_sub(pat);
        int result = 0;
        void *matched = font_match(config, pat, &result);
        pattern_destroy(pat);
        if (matched == nullptr) return false;
        unsigned char *file = nullptr, *family = nullptr, *style = nullptr;
        bool ok = false;
        if (get_string(matched, "file", 0, &file) == 0 && file != nullptr) {
            const std::string p(reinterpret_cast<const char *>(file));
            const bool usable = (endsWithIgnoreCase(p, ".ttf") || endsWithIgnoreCase(p, ".otf")) && isFile(p);
            const std::string fam = (get_string(matched, "family", 0, &family) == 0 && family != nullptr)
                ? lower(reinterpret_cast<const char *>(family)) : "";
            const bool family_ok = want_family == nullptr || fam.find(lower(want_family)) != std::string::npos;
            if (usable && family_ok) {
                path_out = p;
                if (style_out != nullptr) {
                    *style_out = (get_string(matched, "style", 0, &style) == 0 && style != nullptr)
                        ? lower(reinterpret_cast<const char *>(style)) : "";
                }
                ok = true;
            }
        }
        pattern_destroy(matched);
        return ok;
    }
};

std::string firstExistingPath(std::initializer_list<const char *> paths)
{
    for (const char *p : paths)
        if (isFile(p)) return p;
    return "";
}

FontPaths discoverFonts()
{
    FontPaths fp;
    FontConfigLoader fc;
    const auto pick = [&](const std::vector<std::pair<const char *, const char *>> &queries,
                          std::initializer_list<const char *> fallbacks, std::string *style_out = nullptr) -> std::string {
        std::string found;
        for (const auto &q : queries)
            if (fc.match(q.first, q.second, found, style_out)) return found;
        if (style_out != nullptr) style_out->clear();
        return firstExistingPath(fallbacks);
    };

    fp.regular = pick(
        {{"Noto Sans:style=Regular", "Noto"}, {"Inter:style=Regular", "Inter"},
         {"Liberation Sans:style=Regular", "Liberation"}, {"Ubuntu:style=Regular", "Ubuntu"},
         {"Cantarell:style=Regular", "Cantarell"}, {"DejaVu Sans:style=Book", "DejaVu"},
         {"sans-serif:style=Regular", nullptr}},
        {"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
         "/usr/share/fonts/noto/NotoSans-Regular.ttf",
         "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
         "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
         "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
         "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
         "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
         "/usr/share/fonts/TTF/DejaVuSans.ttf",
         "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
         "/usr/share/fonts/truetype/freefont/FreeSans.ttf"});

    fp.bold = pick(
        {{"Noto Sans:style=Bold", "Noto"}, {"Inter:style=Bold", "Inter"},
         {"Liberation Sans:style=Bold", "Liberation"}, {"Ubuntu:style=Bold", "Ubuntu"},
         {"Cantarell:style=Bold", "Cantarell"}, {"DejaVu Sans:style=Bold", "DejaVu"},
         {"sans-serif:style=Bold", nullptr}},
        {"/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
         "/usr/share/fonts/noto/NotoSans-Bold.ttf",
         "/usr/share/fonts/google-noto/NotoSans-Bold.ttf",
         "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
         "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
         "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
         "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
         "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
         "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
         "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf"});

    std::string logo_style;
    fp.logo = pick(
        {{"Noto Sans:style=Black Italic", "Noto"}, {"Inter:style=Black Italic", "Inter"},
         {"Noto Sans:style=ExtraBold Italic", "Noto"}, {"Noto Sans:style=Bold Italic", "Noto"},
         {"Liberation Sans:style=Bold Italic", "Liberation"}, {"DejaVu Sans:style=Bold Oblique", "DejaVu"},
         {"sans-serif:weight=black:slant=italic", nullptr}, {"sans-serif:weight=bold:slant=italic", nullptr}},
        {"/usr/share/fonts/truetype/noto/NotoSans-BlackItalic.ttf",
         "/usr/share/fonts/noto/NotoSans-BlackItalic.ttf",
         "/usr/share/fonts/truetype/noto/NotoSans-BoldItalic.ttf",
         "/usr/share/fonts/noto/NotoSans-BoldItalic.ttf",
         "/usr/share/fonts/truetype/liberation/LiberationSans-BoldItalic.ttf",
         "/usr/share/fonts/liberation/LiberationSans-BoldItalic.ttf",
         "/usr/share/fonts/truetype/dejavu/DejaVuSans-BoldOblique.ttf",
         "/usr/share/fonts/TTF/DejaVuSans-BoldOblique.ttf",
         "/usr/share/fonts/truetype/freefont/FreeSansBoldOblique.ttf"},
        &logo_style);
    if (fp.bold.empty()) fp.bold = fp.regular;
    if (fp.logo.empty()) fp.logo = fp.bold;
    const std::string lname = lower(fp.logo) + " " + logo_style;
    fp.logo_heavy = lname.find("black") != std::string::npos || lname.find("heavy") != std::string::npos ||
        lname.find("extrabold") != std::string::npos;
    fp.logo_italic = lname.find("italic") != std::string::npos || lname.find("oblique") != std::string::npos;
    return fp;
}

// Mirrors the 10 fonts in tools/launcher.cs, rebuilt cleanly when the window scale changes.
struct FontSet {
    FontPaths paths;
    float built_scale = 0.0f;
    ImFont *title = nullptr;
    ImFont *section = nullptr;
    ImFont *row = nullptr;
    ImFont *row_bold = nullptr;
    ImFont *ctrl = nullptr;
    ImFont *meta = nullptr;
    ImFont *cta = nullptr;
    ImFont *small = nullptr;
    ImFont *logo = nullptr;
    ImFont *big = nullptr;

    void rebuild(float scale)
    {
        // Quantize scale to 0.05 steps so resizing does not rebuild on tiny jitter.
        const float q = std::clamp(std::round(scale * 20.0f) / 20.0f, 0.5f, 4.0f);
        if (std::fabs(q - built_scale) < 0.01f && title != nullptr) return;
        built_scale = q;

        ImGuiIO &io = ImGui::GetIO();
        io.Fonts->Clear();
        static const ImWchar kRanges[] = {0x0020, 0x00FF, 0};

        // GDI+ GraphicsUnit.Pixel sizes Segoe UI by em-square (~1.26x stb_truetype's ascent-descent height).
        constexpr float kUi = 1.26f;
        constexpr float kLogo = 1.24f;
        const auto add = [&](const std::string &path, float px) -> ImFont * {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 2;
            cfg.PixelSnapH = true;
            const float size = std::max(8.0f, std::round(px * q));
            if (!path.empty()) {
                if (ImFont *f = io.Fonts->AddFontFromFileTTF(path.c_str(), size, &cfg, kRanges)) return f;
            }
            cfg.SizePixels = size;
            return io.Fonts->AddFontDefault(&cfg);
        };

        title = add(paths.bold, 20.0f * kUi);
        section = add(paths.bold, 11.5f * kUi);
        row = add(paths.regular, 13.5f * kUi);
        row_bold = add(paths.bold, 13.5f * kUi);
        ctrl = add(paths.bold, 12.0f * kUi);
        meta = add(paths.regular, 12.0f * kUi);
        cta = add(paths.bold, 14.0f * kUi);
        small = add(paths.bold, 11.0f * kUi);
        logo = add(paths.logo, 26.0f * kLogo);
        big = add(paths.logo, 48.0f * kLogo);

        ImGui_ImplSDLRenderer3_DestroyFontsTexture();
    }
};

struct Launcher {
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    SDL_Texture *background = nullptr;
    SDL_Cursor *arrow_cursor = nullptr, *hand_cursor = nullptr;
    bool using_hand = false;
    FontSet fonts;

    // Last rendered framebuffer mapping (960x540 -> physical pixels) and window-space mapping for mouse hit tests.
    float fb_scale = 1.0f, fb_off_x = 0.0f, fb_off_y = 0.0f;
    float win_scale = 1.0f, win_off_x = 0.0f, win_off_y = 0.0f;
    bool fullscreen = false;
    bool steam_mode = false;

    int choice[ITEM_COUNT] = {};
    int defaults[ITEM_COUNT] = {};
    int menu = kGamePage, row = 0;
    float scroll_px = 0.0f, max_scroll_px = 0.0f;
    int hover_cap = -1, hover_tab = -1, hover_row = -1, hover_seg = -1;
    bool hover_cancel = false, hover_play = false, hover_reset = false, hover_discord = false;
    bool in_page = true;
    bool gamepad_mode = false;

    int reset_armed_page = -1;
    Uint64 reset_armed_until = 0;

    std::vector<Install> versions;
    std::string root;
    std::string game_source;
    std::string doaxbv_source;
    std::string notice;     // replaces footer info until the next input
    std::string progress;   // task strip text while building

    SDL_Process *build = nullptr;
    int build_pid = 0;
    bool stop_armed = false;
    Uint64 build_start = 0, next_log = 0, cancel_until = 0;

    enum class Work { Idle, Checking, Installing };
    bool updater_available = false;
    bool pending = false, quiet = false;
    Work work = Work::Idle;
    SDL_Process *update = nullptr;
    std::string update_message;

    // Hit-test rectangles in 960x540 logical coordinates from the last frame.
    Rect cap_rects[3] = {};
    Rect tab_rects[kPageCount] = {};
    Rect cancel_rect{}, play_rect{}, reset_rect{}, discord_rect{};
    std::vector<Rect> row_rects;
    std::vector<std::vector<Rect>> seg_rects;

    const std::vector<int> &rows() const { return kPages[menu].rows; }
    bool built() const { return !versions.empty(); }
    bool busy() const { return build != nullptr || work == Work::Installing; }
    bool canCancelTask() const { return build != nullptr; }
    bool hasSource() const { return !game_source.empty() || extracted(); }
    float listStartY() const { return menu == kGamePage ? kGameListTopY : kListTopY; }
    float listBottom() const { return busy() ? kTaskBarY - 6.0f : kFooterY - 8.0f; }
    float currentRowH() const { return menu == kGamePage ? kGameRowH : kRowH; }

    static bool isButton(int item) { return item >= CHOOSE_DISC; }
    int count(int item) const { return item == VERSION ? static_cast<int>(versions.size()) : kRows[item].count; }

    void updateWindowTransform()
    {
        int ww = 960, wh = 540;
        SDL_GetWindowSize(window, &ww, &wh);
        win_scale = std::max(0.25f, std::min(static_cast<float>(ww) / kW, static_cast<float>(wh) / kH));
        win_off_x = (static_cast<float>(ww) - kW * win_scale) * 0.5f;
        win_off_y = (static_cast<float>(wh) - kH * win_scale) * 0.5f;
        fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    }

    void toScene(float wx, float wy, float &sx, float &sy) const
    {
        sx = (wx - win_off_x) / win_scale;
        sy = (wy - win_off_y) / win_scale;
    }

    float px(float x) const { return fb_off_x + x * fb_scale; }
    float py(float y) const { return fb_off_y + y * fb_scale; }
    float ps(float v) const { return v * fb_scale; }
    ImVec2 pt(float x, float y) const { return ImVec2(px(x), py(y)); }

    float fontPx(ImFont *font) const
    {
        return font->FontSize * (fb_scale / std::max(0.25f, fonts.built_scale));
    }

    float measureText(ImFont *font, const std::string &text) const
    {
        if (text.empty()) return 0.0f;
        return font->CalcTextSizeA(fontPx(font), 100000.0f, 0.0f, text.c_str(), text.c_str() + text.size()).x / fb_scale;
    }

    std::string truncateEllipsis(ImFont *font, const std::string &text, float max_w) const
    {
        if (max_w <= 4.0f || text.empty()) return "";
        if (measureText(font, text) <= max_w) return text;
        const float dots_w = measureText(font, "...");
        if (dots_w >= max_w) return "...";
        // ImGui stops at the first character that does not fit, so a long build line is measured once.
        const char *end = text.c_str();
        font->CalcTextSizeA(fontPx(font), (max_w - dots_w) * fb_scale, 0.0f, text.c_str(), text.c_str() + text.size(), &end);
        size_t cut = static_cast<size_t>(end - text.c_str());
        while (cut > 0 && text[cut - 1] == ' ') --cut;
        return text.substr(0, cut) + "...";
    }

    enum class Align { Near, Center, Far };

    void drawText(ImDrawList *dl, ImFont *font, const std::string &text, const Rect &r, ImU32 col,
                  Align align = Align::Near, bool clip_ellipsis = true) const
    {
        if (text.empty() || r.w <= 1.0f) return;
        const std::string drawn = clip_ellipsis ? truncateEllipsis(font, text, r.w) : text;
        const float fsize = fontPx(font);
        const ImVec2 sz = font->CalcTextSizeA(fsize, 100000.0f, 0.0f, drawn.c_str(), drawn.c_str() + drawn.size());
        float x = px(r.x);
        if (align == Align::Center) x = px(r.x) + (ps(r.w) - sz.x) * 0.5f;
        else if (align == Align::Far) x = px(r.right()) - sz.x;
        // Center visually using glyph ascent/descent balance.
        const float y = py(r.y) + (ps(r.h) - sz.y) * 0.5f;
        dl->AddText(font, fsize, ImVec2(std::floor(x + 0.5f), std::floor(y + 0.5f)), col,
                    drawn.c_str(), drawn.c_str() + drawn.size());
    }

    void drawTextWrapped(ImDrawList *dl, ImFont *font, const std::string &text, const Rect &r, ImU32 col) const
    {
        if (text.empty() || r.w <= 10.0f) return;
        const float fsize = fontPx(font);
        const float line_h = fsize / fb_scale;
        const int max_lines = std::max(1, static_cast<int>(std::floor(r.h / std::max(1.0f, line_h))));
        std::vector<std::string> lines;
        size_t pos = 0;
        while (pos < text.size() && static_cast<int>(lines.size()) < max_lines) {
            while (pos < text.size() && text[pos] == ' ') ++pos;
            if (pos >= text.size()) break;
            if (static_cast<int>(lines.size()) + 1 == max_lines) {
                lines.push_back(truncateEllipsis(font, text.substr(pos), r.w));
                break;
            }
            std::string rem = text.substr(pos);
            if (measureText(font, rem) <= r.w) {
                lines.push_back(rem);
                break;
            }
            size_t best = 0;
            size_t i = pos;
            while (i < text.size()) {
                size_t next = text.find(' ', i);
                if (next == std::string::npos) next = text.size();
                if (measureText(font, text.substr(pos, next - pos)) <= r.w) {
                    best = next;
                    i = next + 1;
                } else {
                    break;
                }
            }
            if (best <= pos) {
                // Single word wider than the line: break at a UTF-8 boundary.
                size_t cut = pos + 1;
                while (cut < text.size()) {
                    size_t next = cut + 1;
                    while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xC0) == 0x80) ++next;
                    if (measureText(font, text.substr(pos, next - pos)) > r.w) break;
                    cut = next;
                }
                lines.push_back(text.substr(pos, cut - pos));
                pos = cut;
            } else {
                lines.push_back(text.substr(pos, best - pos));
                pos = best;
            }
        }
        const float step = line_h + 1.5f;
        const float total_h = static_cast<float>(lines.size()) * line_h +
            std::max(0, static_cast<int>(lines.size()) - 1) * 1.5f;
        float y = r.y + (r.h - total_h) * 0.5f;
        for (const std::string &line : lines) {
            dl->AddText(font, fsize, ImVec2(std::floor(px(r.x) + 0.5f), std::floor(py(y) + 0.5f)), col,
                        line.c_str(), line.c_str() + line.size());
            y += step;
        }
    }

    // Draws brushed-silver 5-stop metallic chrome logo text over a dark drop shadow, matching tools/launcher.cs.
    void drawChromeText(ImDrawList *dl, ImFont *font, const std::string &text, const Rect &r,
                        float grad_y, float grad_h, float shadow_d) const
    {
        if (text.empty()) return;
        const float fsize = fontPx(font);
        const ImVec2 sz = font->CalcTextSizeA(fsize, 100000.0f, 0.0f, text.c_str(), text.c_str() + text.size());
        const float x = px(r.right()) - sz.x;
        const float y = py(r.y) + (ps(r.h) - sz.y) * 0.5f;
        const float shear = fonts.paths.logo_italic ? 0.0f : 0.22f;
        const float base_y = y + sz.y;
        const float bold_dx = fonts.paths.logo_heavy ? 0.0f : (font == fonts.big ? ps(2.0f) : ps(1.3f));

        auto shearRange = [&](int v0, int v1) {
            if (shear <= 0.0f) return;
            for (int vi = v0; vi < v1; ++vi) {
                ImDrawVert &v = dl->VtxBuffer[vi];
                v.pos.x += shear * (base_y - v.pos.y);
            }
        };

        // Dark drop shadow (+2, +2).
        const ImU32 shadow_col = rgba(20, 14, 10, 230);
        const int sv0 = dl->VtxBuffer.Size;
        dl->AddText(font, fsize, ImVec2(x + ps(shadow_d), y + ps(shadow_d)), shadow_col,
                    text.c_str(), text.c_str() + text.size());
        if (bold_dx > 0.0f) {
            dl->AddText(font, fsize, ImVec2(x + ps(shadow_d) + bold_dx * 0.5f, y + ps(shadow_d)), shadow_col,
                        text.c_str(), text.c_str() + text.size());
            dl->AddText(font, fsize, ImVec2(x + ps(shadow_d) + bold_dx, y + ps(shadow_d)), shadow_col,
                        text.c_str(), text.c_str() + text.size());
        }
        shearRange(sv0, dl->VtxBuffer.Size);

        // 5-stop vertical brushed-silver gradient, matching tools/launcher.cs Chrome().
        struct Band { float t0, t1; ImU32 c0, c1; };
        const Band bands[] = {
            {0.00f, 0.38f, rgba(251, 251, 249), rgba(212, 215, 216)},
            {0.38f, 0.52f, rgba(212, 215, 216), rgba(138, 143, 146)},
            {0.52f, 0.70f, rgba(138, 143, 146), rgba(201, 204, 204)},
            {0.70f, 1.00f, rgba(201, 204, 204), rgba(240, 240, 238)},
        };
        const float gy = py(grad_y), gh = ps(grad_h);
        auto emitBand = [&](float draw_x) {
            for (const Band &b : bands) {
                const float by0 = gy + b.t0 * gh;
                const float by1 = gy + b.t1 * gh;
                const int v0 = dl->VtxBuffer.Size;
                dl->AddText(font, fsize, ImVec2(draw_x, y), IM_COL32_WHITE,
                            text.c_str(), text.c_str() + text.size());
                const int v1 = dl->VtxBuffer.Size;
                // Clip each 4-vertex glyph quad vertically to [by0, by1] with exact interpolated UVs and colors.
                for (int vi = v0; vi + 3 < v1; vi += 4) {
                    ImDrawVert &tl = dl->VtxBuffer[vi + 0];
                    ImDrawVert &tr = dl->VtxBuffer[vi + 1];
                    ImDrawVert &br = dl->VtxBuffer[vi + 2];
                    ImDrawVert &bl = dl->VtxBuffer[vi + 3];
                    const float qy0 = tl.pos.y, qy1 = bl.pos.y;
                    if (qy1 <= by0 || qy0 >= by1 || qy1 <= qy0) {
                        tl.pos = tr.pos = br.pos = bl.pos = ImVec2(0, 0);
                        continue;
                    }
                    const float ny0 = std::max(qy0, by0), ny1 = std::min(qy1, by1);
                    const float u0 = (ny0 - qy0) / (qy1 - qy0);
                    const float u1 = (ny1 - qy0) / (qy1 - qy0);
                    const float uv_y0 = tl.uv.y + (bl.uv.y - tl.uv.y) * u0;
                    const float uv_y1 = tl.uv.y + (bl.uv.y - tl.uv.y) * u1;
                    const ImU32 col_top = lerpColor(b.c0, b.c1, (ny0 - by0) / std::max(1.0f, by1 - by0));
                    const ImU32 col_bot = lerpColor(b.c0, b.c1, (ny1 - by0) / std::max(1.0f, by1 - by0));
                    tl.pos.y = tr.pos.y = ny0;
                    bl.pos.y = br.pos.y = ny1;
                    tl.uv.y = tr.uv.y = uv_y0;
                    bl.uv.y = br.uv.y = uv_y1;
                    tl.col = tr.col = col_top;
                    bl.col = br.col = col_bot;
                }
                shearRange(v0, v1);
            }
        };
        emitBand(x);
        if (bold_dx > 0.0f) {
            emitBand(x + bold_dx * 0.5f);
            emitBand(x + bold_dx);
        }
    }

    // Draws the Discord mark (Bezier outline + two eye cutouts) matching tools/launcher.cs DiscordLogo().
    void drawDiscordLogo(ImDrawList *dl, float x, float y, float size, ImU32 fill_col, ImU32 eye_col) const
    {
        const float k = size / 24.0f;
        const auto map = [&](float lx, float ly) -> ImVec2 {
            return pt(x + lx * k, y + ly * k);
        };
        dl->PathClear();
        dl->PathLineTo(map(kDiscordOutline[0], kDiscordOutline[1]));
        constexpr int kPoints = static_cast<int>(std::size(kDiscordOutline) / 2);
        for (int i = 1; i + 2 < kPoints; i += 3) {
            dl->PathBezierCubicCurveTo(
                map(kDiscordOutline[2 * i], kDiscordOutline[2 * i + 1]),
                map(kDiscordOutline[2 * (i + 1)], kDiscordOutline[2 * (i + 1) + 1]),
                map(kDiscordOutline[2 * (i + 2)], kDiscordOutline[2 * (i + 2) + 1]), 8);
        }
        // Drop the closing vertex duplicate before concave triangulation.
        if (dl->_Path.Size > 2) dl->_Path.pop_back();
        dl->PathFillConcave(fill_col);

        auto drawEye = [&](float ex, float ey, float ew, float eh) {
            const float cx = x + (ex + ew * 0.5f) * k, cy = y + (ey + eh * 0.5f) * k;
            const float rx = (ew * 0.5f) * k, ry = (eh * 0.5f) * k;
            constexpr int kSegs = 16;
            ImVec2 poly[kSegs];
            for (int i = 0; i < kSegs; ++i) {
                const float a = static_cast<float>(i) * (6.2831853f / kSegs);
                poly[i] = pt(cx + std::cos(a) * rx, cy + std::sin(a) * ry);
            }
            dl->AddConvexPolyFilled(poly, kSegs, eye_col);
        };
        drawEye(5.86f, 10.49f, 4.32f, 4.84f);
        drawEye(13.83f, 10.49f, 4.32f, 4.84f);
    }

    // Each row's top inside the list (below its section heading, if any) and the list's total height.
    void computeRowLayout(std::vector<float> &y_tops, float &total_h) const
    {
        const auto &r = rows();
        y_tops.resize(r.size());
        float y = 0.0f;
        for (size_t i = 0; i < r.size(); ++i) {
            if (kRows[r[i]].section != nullptr) {
                if (i > 0) y += kSectionGap;
                y += kSectionH;
            }
            y_tops[i] = y;
            y += currentRowH() + kRowGap;
        }
        total_h = r.empty() ? 0.0f : y - kRowGap;
    }

    void clampScroll(bool reveal = true)
    {
        const auto &r = rows();
        row = std::clamp(row, 0, static_cast<int>(r.size()) - 1);
        std::vector<float> y_tops;
        float total_h = 0.0f;
        computeRowLayout(y_tops, total_h);
        const float view_h = std::max(40.0f, listBottom() - listStartY());
        max_scroll_px = std::max(0.0f, total_h - view_h);
        if (reveal) {
            const float row_top = y_tops[row] - (kRows[r[row]].section != nullptr ? kSectionH : 0.0f);
            const float row_bot = y_tops[row] + currentRowH();
            scroll_px = std::max(std::min(scroll_px, row_top), row_bot - view_h);
        }
        scroll_px = std::clamp(scroll_px, 0.0f, max_scroll_px);
    }

    int hitCap(float x, float y) const
    {
        for (int c = 0; c < 3; ++c)
            if (cap_rects[c].contains(x, y)) return c;
        return -1;
    }

    int hitTab(float x, float y) const
    {
        for (int m = 0; m < kPageCount; ++m)
            if (tab_rects[m].contains(x, y)) return m;
        return -1;
    }

    int hitRow(float x, float y) const
    {
        if (y < listStartY() || y >= listBottom()) return -1;
        for (size_t i = 0; i < row_rects.size(); ++i)
            if (row_rects[i].contains(x, y)) return static_cast<int>(i);
        return -1;
    }

    int hitSeg(int row_idx, float x, float y) const
    {
        if (row_idx < 0 || row_idx >= static_cast<int>(seg_rects.size())) return -1;
        for (size_t s = 0; s < seg_rects[row_idx].size(); ++s)
            if (seg_rects[row_idx][s].contains(x, y)) return static_cast<int>(s);
        return -1;
    }

    std::string choiceText(int item, int value) const
    {
        switch (item) {
        case RESOLUTION: return std::to_string(kHeights[value]) + "p";
        case MSAA: return kSamples[value] == 1 ? "Off" : std::to_string(kSamples[value]) + "x";
        case VOLUME: return std::to_string(kVolumes[value]) + "%";
        case WIDESCREEN: return kScreens[value];
        case HUD: return value ? "Stretched" : "4:3";
        case DISPLAY_MODE: return kDisplayModes[value];
        case FPS: return std::to_string(kFrameRates[value]) + " fps";
        case WATER: return value ? "Enhanced" : "Original";
        case VERSION: return versions.empty() ? "None" : versions[value].name;
        default: return value ? "On" : "Off";
        }
    }

    std::string verb(int item) const
    {
        switch (item) {
        case PLAY: return "Launch";
        case BUILD: return "Build";
        case UPDATE: return work != Work::Idle ? "Working..." : pending ? "Install" : "Check";
        default: return "Choose Disc";
        }
    }

    std::string versionNames() const
    {
        std::string names;
        for (const auto &v : versions) names += (names.empty() ? "" : ", ") + v.name;
        return names;
    }

    std::string chosenName() const
    {
        return versions.empty() ? "" : versions[choice[VERSION]].name;
    }

    std::string discDetail() const
    {
        if (!game_source.empty()) return baseName(game_source);
        return extracted() ? "Already extracted" : "No disc chosen";
    }

    std::string doaxbvInfo() const
    {
        return !doaxbv_source.empty()
            ? "Disc: " + baseName(doaxbv_source)
            : "Found at start in private/ or doaxbv-re; or choose or drop it here";
    }

    std::string buildStatus() const
    {
        const std::string names = versionNames();
        return !names.empty()
            ? "Installed: " + names + ". Build again after an update or for another disc"
            : "Not built yet: choose your DOA3 disc (Japan 3.1, USA or Europe), then Build";
    }

    std::string playInfo() const
    {
        if (!built()) return "Saves these settings and starts the game";
        return "Starts Dead or Alive 3 " + chosenName() + " with these settings";
    }

    std::string updateStatus() const
    {
        if (!updater_available) return "Updates are for the release package; this is a source checkout";
        if (pending) return "A newer version is available. Choose Install";
        return "Choose Check to look for a newer release";
    }

    std::string pageInfo(int m) const
    {
        if (m == kGamePage) return buildStatus();
        if (m == kUpdatePage) return !update_message.empty() ? update_message : updateStatus();
        return kPages[m].info;
    }

    std::string rowDetail(int item) const
    {
        if (item == CHOOSE_DISC) return discDetail();
        if (item == UPDATE) return pending ? "Update available" : updater_available ? "" : "Source checkout";
        return "";
    }

    std::string rowInfo(int item) const
    {
        if (item == PLAY) return playInfo();
        if (item == CHOOSE_DOAXBV) return doaxbvInfo();
        if (item == UPDATE) return !update_message.empty() ? update_message : updateStatus();
        return kRows[item].info;
    }

    void change(int item, int step)
    {
        if (isButton(item) || count(item) == 0) return;
        choice[item] = wrapIndex(choice[item] + step, count(item));
    }

    void clearNotice()
    {
        notice.clear();
        if (SDL_GetTicks() >= reset_armed_until) reset_armed_page = -1;
    }

    void openPage(int m, int r)
    {
        menu = m;
        row = r;
        scroll_px = 0.0f;
        hover_row = hover_seg = -1;
        row_rects.clear(); // the last frame's rows belong to the old page
        reset_armed_page = -1;
    }

    void focusGameRow(int r)
    {
        openPage(kGamePage, r);
        in_page = true;
        clampScroll(true);
    }

    void switchPage(int delta)
    {
        openPage(wrapIndex(menu + delta, kPageCount), 0);
    }

    void resetCurrentPage()
    {
        if (!kPages[menu].has_defaults) return;
        const Uint64 now = SDL_GetTicks();
        if (reset_armed_page == menu && now < reset_armed_until) {
            for (int item : rows()) if (!isButton(item)) choice[item] = defaults[item];
            reset_armed_page = -1;
            notice = std::string("Defaults restored on ") + kPages[menu].name;
        } else {
            reset_armed_page = menu;
            reset_armed_until = now + 4000;
            notice = std::string("Press Confirm Reset? to restore the defaults on ") + kPages[menu].name;
        }
    }

    int activate(int item)
    {
        if (!isButton(item)) change(item, 1);
        else if (item == PLAY) return play();
        else if (item == CHOOSE_DISC) chooseDoa3Disc();
        else if (item == CHOOSE_DOAXBV) chooseDoaxbvDisc();
        else if (item == BUILD) startBuild();
        else if (item == UPDATE) startUpdate(false);
        return -1;
    }

    int pressPrimaryCta()
    {
        if (busy() || built()) return play();
        focusGameRow(hasSource() ? kBuildRow : kDiscRow);
        return activate(rows()[row]);
    }

    void chooseVersion(const std::string &remembered)
    {
        choice[VERSION] = static_cast<int>(versions.size()) - 1;
        for (int i = 0; i < static_cast<int>(versions.size()); ++i)
            if (versions[i].name == remembered) choice[VERSION] = i;
        if (choice[VERSION] < 0) choice[VERSION] = 0;
    }

    bool extracted() const
    {
        return isFile(root + "/private/imported-disc/receipt.json")
            || isFile(root + "/private/imported-disc-jp/receipt.json")
            || isFile(root + "/private/imported-disc-eur/receipt.json")
            || isFile(root + "/private/imported-disc-pp/receipt.json");
    }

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
            if (!isFile(root + "/" + version.build_dir + "/recomp_program_runner")) continue;
            if (!isDirectory(root + "/private/" + version.play_disc)) continue;
            versions.push_back(version);
        }
    }

    void saveDoaxbvPath(std::string path)
    {
        if (endsWithIgnoreCase(path, ".afs") && isFile(path)) path = dirName(path);
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        doaxbv_source = path;
        SDL_CreateDirectory((root + "/private").c_str());
        std::ofstream(root + "/private/doaxbv-path.txt", std::ios::trunc) << doaxbv_source << '\n';
    }

    // Handles a dropped file/folder (DOAXBV or DOA3) or a DOA3 disc picked from the dialog.
    void useDisc(std::string path, bool from_drop)
    {
        if (from_drop) {
            const std::string doaxbv = detectDoaxbvPath(path);
            if (!doaxbv.empty()) {
                saveDoaxbvPath(doaxbv);
                notice = "Swimsuits: " + doaxbvInfo();
                return;
            }
        }
        if (build != nullptr) { notice = "Wait for the build to finish"; return; }
        SDL_PathInfo path_info{};
        const bool exists = SDL_GetPathInfo(path.c_str(), &path_info);
        if (exists && path_info.type == SDL_PATHTYPE_FILE && endsWithIgnoreCase(path, ".xbe")) {
            path = dirName(path);
        } else if (!exists || (path_info.type == SDL_PATHTYPE_FILE ? !endsWithIgnoreCase(path, ".iso")
                                                                   : path_info.type != SDL_PATHTYPE_DIRECTORY)) {
            notice = "Choose an Xbox .iso, or a disc folder with default.xbe";
            focusGameRow(kDiscRow);
            return;
        }
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        game_source = path;
        SDL_CreateDirectory((root + "/private").c_str());
        std::ofstream(root + "/private/game-source.txt", std::ios::trunc) << game_source << '\n';
        if (from_drop) {
            focusGameRow(kBuildRow);
            notice = "Disc: " + discDetail() + ". Press Build";
        }
    }

    static void SDLCALL dialogChosen(void *userdata, const char *const *files, int)
    {
        if (files == nullptr || files[0] == nullptr) return;
        SDL_Event event{};
        event.type = SDL_EVENT_USER;
        event.user.code = static_cast<Sint32>(reinterpret_cast<intptr_t>(userdata));
        event.user.data1 = SDL_strdup(files[0]);
        SDL_PushEvent(&event);
    }

    void chooseDoa3Disc()
    {
        static const SDL_DialogFileFilter filters[] = {
            {"DOA3 disc (*.iso, default.xbe)", "iso;xbe"},
            {"All files", "*"},
        };
        SDL_ShowOpenFileDialog(dialogChosen, reinterpret_cast<void *>(static_cast<intptr_t>(kEventDoa3Disc)),
                               window, filters, 2, nullptr, false);
    }

    void chooseDoaxbvDisc()
    {
        static const SDL_DialogFileFilter filters[] = {
            {"DOAXBV disc (*.iso, datahdd.afs)", "iso;afs"},
            {"All files", "*"},
        };
        SDL_ShowOpenFileDialog(dialogChosen, reinterpret_cast<void *>(static_cast<intptr_t>(kEventDoaxbvDisc)),
                               window, filters, 2, nullptr, false);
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
        if (work == Work::Installing) { notice = "Wait for the update to finish"; return; }
        if (!hasSource()) { notice = "Choose your DOA3 ISO or disc folder first"; return; }
        SDL_CreateDirectory((root + "/private").c_str());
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
        if (build == nullptr) { notice = std::string("Cannot start the build: ") + SDL_GetError(); return; }
        build_pid = static_cast<int>(SDL_GetNumberProperty(SDL_GetProcessProperties(build), SDL_PROP_PROCESS_PID_NUMBER, 0));
        stop_armed = false;
        cancel_until = 0;
        build_start = SDL_GetTicks();
        next_log = build_start + 500;
        progress = "Starting the build";
        clampScroll(true);
    }

    std::string logTail() const
    {
        std::ifstream file(root + "/private/build.log", std::ios::binary | std::ios::ate);
        if (!file) return "";
        const std::streamoff size = file.tellg();
        file.seekg(std::max<std::streamoff>(0, size - 8192));
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        const auto last_non_ws = text.find_last_not_of(" \n\t");
        if (last_non_ws == std::string::npos) return "";
        text.erase(last_non_ws + 1);
        const auto nl = text.rfind('\n');
        if (nl != std::string::npos) text.erase(0, nl + 1);
        return text;
    }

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
                std::snprintf(clock, sizeof clock, "%02d:%02d",
                              static_cast<int>(seconds / 60), static_cast<int>(seconds % 60));
                const std::string line = logTail();
                progress = std::string("Building ") + clock + "  \xC2\xB7  " + line;
            }
            return;
        }
        SDL_DestroyProcess(build);
        build = nullptr;
        progress.clear();
        const std::string chosen = chosenName();
        refreshInstalled();
        chooseVersion(chosen);
        if (code == 0) {
            notice = "Build complete. Press Play to start the game";
            if (menu == kGamePage) focusGameRow(kPlayRow);
        } else {
            const std::string tail = logTail();
            notice = tail.empty() ? "Build failed; see private/build.log"
                                  : "Build failed (see private/build.log): " + tail;
            focusGameRow(kBuildRow);
        }
    }

    void stopBuild()
    {
        if (build == nullptr) return;
        if (build_pid > 0) {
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
        notice = "Build cancelled";
    }

    void cancelBuild()
    {
        if (build == nullptr) return;
        const Uint64 now = SDL_GetTicks();
        if (now < cancel_until) {
            stopBuild();
            // The game may be installed already when only the costume downloads were left.
            const std::string chosen = chosenName();
            refreshInstalled();
            chooseVersion(chosen);
            return;
        }
        cancel_until = now + 4000;
        notice = "Press Cancel again to stop the build";
    }

    void startUpdate(bool quietly)
    {
        if (work != Work::Idle) return;
        if (build != nullptr && !quietly) { notice = "Wait for the build to finish"; return; }
        if (!updater_available) {
            if (!quietly) notice = updateStatus();
            return;
        }
        quiet = quietly;
        const bool install = pending;
        const std::string script = root + "/tools/update.py";
        std::string python = root + "/private/venv/bin/python3";
        if (!isFile(python)) python = "python3";
        const char *args[] = {python.c_str(), script.c_str(), install ? "install" : "check", nullptr};
        update = SDL_CreateProcess(args, true);
        if (update == nullptr) {
            if (!quiet) notice = std::string("Cannot run python3: ") + SDL_GetError();
            return;
        }
        work = install ? Work::Installing : Work::Checking;
        if (!quiet && !install) notice = "Checking for updates";
    }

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
        const auto end = output.find_last_not_of(" \r\n");
        if (end == std::string::npos) output.clear();
        else output.erase(end + 1);
        const auto nl = output.rfind('\n');
        if (nl != std::string::npos) output.erase(0, nl + 1);
        if (code == UPDATE_CURRENT || code == UPDATE_AVAILABLE || code == UPDATE_INSTALLED)
            pending = code == UPDATE_AVAILABLE;
        const std::string msg = output.empty() ? "update.py exited with " + std::to_string(code) : output;
        if (!quiet || code == UPDATE_AVAILABLE) {
            notice = msg;
            update_message = msg;
        }
    }

    bool waitForInstall()
    {
        if (work != Work::Installing) return false;
        notice = "Wait for the update to finish";
        return true;
    }

    int exitRequested()
    {
        if (waitForInstall()) return -1;
        if (build != nullptr && !stop_armed) {
            stop_armed = true;
            notice = "A build is running. Exit again to stop it";
            return -1;
        }
        return 1;
    }

    int play()
    {
        if (waitForInstall()) return -1;
        if (build != nullptr) { notice = "Wait for the build to finish"; return -1; }
        if (!built()) {
            focusGameRow(hasSource() ? kBuildRow : kDiscRow);
            notice = "Build the game first";
            return -1;
        }
        return 0;
    }

    int accept()
    {
        if (!in_page) { in_page = true; row = 0; clampScroll(true); return -1; }
        return activate(rows()[row]);
    }

    int back(bool can_close)
    {
        if (in_page) { in_page = false; return -1; }
        return can_close ? exitRequested() : -1;
    }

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
            clampScroll(true);
        }
    }

    void toggleFullscreen()
    {
        if (steam_mode) return;
        fullscreen = !fullscreen;
        SDL_SetWindowFullscreen(window, fullscreen);
    }

    int pressCap(int c)
    {
        if (c == 0) SDL_MinimizeWindow(window);
        else if (c == 1) toggleFullscreen();
        else if (c == 2) return exitRequested();
        return -1;
    }

    void setHandCursor(bool hand)
    {
        if (hand == using_hand) return;
        using_hand = hand;
        SDL_Cursor *target = hand ? hand_cursor : arrow_cursor;
        if (target != nullptr) SDL_SetCursor(target);
    }

    // Draws a rounded rectangle with a smooth vertical gradient over the top or bottom half.
    void addRoundedVerticalGradient(ImDrawList *dl, ImVec2 p0, ImVec2 p1, float radius,
                                    ImDrawFlags round_flags, ImU32 col_top, ImU32 col_bot) const
    {
        const int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(p0, p1, IM_COL32_WHITE, radius, round_flags);
        const int v1 = dl->VtxBuffer.Size;
        const float h = std::max(1.0f, p1.y - p0.y);
        for (int i = v0; i < v1; ++i) {
            ImDrawVert &v = dl->VtxBuffer[i];
            const bool soft_edge = (v.col & IM_COL32_A_MASK) == 0; // stays transparent, or two halves show a seam
            v.col = lerpColor(col_top, col_bot, (v.pos.y - p0.y) / h) & (soft_edge ? ~IM_COL32_A_MASK : ~0u);
        }
    }

    void draw()
    {
        updateWindowTransform();
        int fb_w = 960, fb_h = 540;
        SDL_GetCurrentRenderOutputSize(renderer, &fb_w, &fb_h);
        if (fb_w <= 0 || fb_h <= 0) return;

        fb_scale = std::max(0.25f, std::min(static_cast<float>(fb_w) / kW, static_cast<float>(fb_h) / kH));
        fb_off_x = (static_cast<float>(fb_w) - kW * fb_scale) * 0.5f;
        fb_off_y = (static_cast<float>(fb_h) - kH * fb_scale) * 0.5f;
        fonts.rebuild(fb_scale);

        ImGuiIO &io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(fb_w), static_cast<float>(fb_h));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        io.DeltaTime = 1.0f / 60.0f;

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui::NewFrame();

        ImDrawList *dl = ImGui::GetBackgroundDrawList();
        const ImU32 gold = rgba(229, 181, 123), gold_hover = rgba(240, 198, 145);
        const ImU32 ink = rgba(243, 236, 228), ink_soft = rgba(206, 196, 187);
        const ImU32 muted = rgba(158, 147, 137), dark_ink = rgba(26, 19, 13);
        const ImU32 ready_dot = rgba(107, 203, 139);
        const ImU32 danger = rgba(201, 77, 69), danger_hover = rgba(222, 95, 86);
        const ImU32 hairline = rgba(255, 255, 255, 18);
        const float border_1 = std::max(1.0f, ps(1.0f));

        // Clip everything to the 960x540 scene rectangle so letterbox bars stay pure black.
        dl->PushClipRect(pt(0, 0), pt(kW, kH), false);

        // Softened atmospheric backdrop across the right workspace.
        dl->AddRectFilled(pt(0, 0), pt(kW, kH), rgba(16, 13, 12));
        if (background != nullptr) {
            dl->AddImage(reinterpret_cast<ImTextureID>(background), pt(0, 0), pt(kW, kH));
        }
        dl->AddRectFilledMultiColor(pt(kRailW, kTopH), pt(kW, kH),
                                    rgba(16, 13, 12, 236), rgba(16, 13, 12, 212),
                                    rgba(16, 13, 12, 212), rgba(16, 13, 12, 236));

        // Left navigation rail.
        dl->AddRectFilled(pt(0, kTopH), pt(kRailW, kH), rgba(18, 15, 14, 248));
        dl->AddLine(pt(kRailW, kTopH), pt(kRailW, kH), hairline, border_1);

        // Top window header bar.
        dl->AddRectFilled(pt(0, 0), pt(kW, kTopH), rgba(14, 12, 11, 248));
        dl->AddLine(pt(0, kTopH), pt(kW, kTopH), hairline, border_1);

        // Quiet brand wordmark + status indicator on the left of the header bar.
        const std::string brand = "DEAD OR ALIVE 3";
        const float brand_w = measureText(fonts.small, brand);
        drawText(dl, fonts.small, brand, {18.0f, 0.0f, brand_w + 4.0f, kTopH}, ink_soft, Align::Near, false);
        const float dot_x = 18.0f + brand_w + 14.0f;
        dl->AddCircleFilled(pt(dot_x + 3.5f, kTopH * 0.5f), ps(3.5f), (pending || !built()) ? gold : ready_dot, 16);
        const std::string status_label = !built() ? "Not built yet" : pending ? "Update available" : "Ready to play";
        drawText(dl, fonts.meta, status_label, {dot_x + 12.0f, 0.0f, 220.0f, kTopH}, muted);

        // Minimal ghost window controls (minimize, fullscreen/restore, close), matching tools/launcher.cs.
        // Steam Game Mode is always fullscreen, so only close is shown there.
        for (int c = 0; c < 3; ++c) cap_rects[c] = {};
        float cx = kW - 12.0f;
        const int first_cap = steam_mode ? 2 : 0;
        for (int c = 2; c >= first_cap; --c) {
            cx -= 34.0f;
            if (c < 2) cx -= 4.0f;
            const Rect cr{cx, 7.0f, 34.0f, 24.0f};
            cap_rects[c] = cr;
            if (hover_cap == c) {
                dl->AddRectFilled(pt(cr.x, cr.y), pt(cr.right(), cr.bottom()),
                                  c == 2 ? danger : rgba(255, 255, 255, 24), ps(5.0f));
            }
            const ImU32 icon_col = hover_cap == c ? IM_COL32_WHITE : ink_soft;
            const float stroke = std::max(1.2f, ps(1.5f));
            const float mx = cr.x + cr.w * 0.5f, my = cr.y + cr.h * 0.5f;
            if (c == 0) {
                dl->AddLine(pt(mx - 5.0f, my + 3.0f), pt(mx + 5.0f, my + 3.0f), icon_col, stroke);
            } else if (c == 2) {
                dl->AddLine(pt(mx - 4.0f, my - 4.0f), pt(mx + 4.0f, my + 4.0f), icon_col, stroke);
                dl->AddLine(pt(mx - 4.0f, my + 4.0f), pt(mx + 4.0f, my - 4.0f), icon_col, stroke);
            } else if (!fullscreen) {
                dl->AddRect(pt(mx - 4.5f, my - 4.5f), pt(mx + 4.5f, my + 4.5f), icon_col, 0.0f, 0, stroke);
            } else {
                dl->AddRect(pt(mx - 5.0f, my - 2.5f), pt(mx + 2.5f, my + 5.0f), icon_col, 0.0f, 0, stroke);
                const ImVec2 back_pts[] = {
                    pt(mx - 2.5f, my - 2.5f), pt(mx - 2.5f, my - 5.0f), pt(mx + 5.0f, my - 5.0f),
                    pt(mx + 5.0f, my + 2.5f), pt(mx + 2.5f, my + 2.5f),
                };
                dl->AddPolyline(back_pts, 5, icon_col, ImDrawFlags_None, stroke);
            }
        }

        // Left navigation items.
        float ny = kTopH + 16.0f;
        for (int m = 0; m < kPageCount; ++m) {
            const Rect nr{12.0f, ny, kRailW - 24.0f, 38.0f};
            tab_rects[m] = nr;
            const bool active = m == menu, hovered = m == hover_tab;
            if (active) {
                dl->AddRectFilled(pt(nr.x, nr.y), pt(nr.right(), nr.bottom()),
                                  in_page ? rgba(229, 181, 123, 28) : rgba(229, 181, 123, 52), ps(7.0f));
                dl->AddRect(pt(nr.x, nr.y), pt(nr.right(), nr.bottom()),
                            in_page ? rgba(229, 181, 123, 75) : gold, ps(7.0f), 0, std::max(1.0f, ps(1.25f)));
            } else if (hovered) {
                dl->AddRectFilled(pt(nr.x, nr.y), pt(nr.right(), nr.bottom()), rgba(255, 255, 255, 14), ps(7.0f));
            }
            drawText(dl, active ? fonts.row_bold : fonts.row, kPages[m].name,
                     {nr.x + 14.0f, nr.y, nr.w - 36.0f, nr.h}, active || hovered ? ink : ink_soft);
            if (active || (m == kUpdatePage && pending)) {
                dl->AddCircleFilled(pt(nr.right() - 15.0f, nr.y + nr.h * 0.5f), ps(3.0f), gold, 16);
            }
            ny += 42.0f;
        }

        // Bottom pinned section of left rail: primary Play/Build CTA + quiet Discord link.
        dl->AddLine(pt(16.0f, kH - 118.0f), pt(kRailW - 16.0f, kH - 118.0f), hairline, border_1);
        play_rect = {14.0f, kH - 104.0f, kRailW - 28.0f, 42.0f};
        const bool is_busy = busy();
        dl->AddRectFilled(pt(play_rect.x, play_rect.y), pt(play_rect.right(), play_rect.bottom()),
                          !is_busy ? (hover_play ? gold_hover : gold)
                                   : (hover_play ? rgba(255, 255, 255, 28) : rgba(255, 255, 255, 16)),
                          ps(8.0f));
        if (is_busy) {
            dl->AddRect(pt(play_rect.x, play_rect.y), pt(play_rect.right(), play_rect.bottom()),
                        rgba(255, 255, 255, 36), ps(8.0f), 0, border_1);
        }
        const std::string cta_label = build != nullptr ? "Building..."
            : work == Work::Installing ? "Updating..."
            : built() ? "Play" : hasSource() ? "Build" : "Choose Disc";
        drawText(dl, fonts.cta, cta_label, play_rect, !is_busy ? dark_ink : ink, Align::Center, false);
        if (built() && !is_busy) {
            const std::string key_tag = gamepad_mode ? "START" : "F5";
            drawText(dl, fonts.small, key_tag, {play_rect.x, play_rect.y, play_rect.w - 12.0f, play_rect.h},
                     rgba(26, 19, 13, 150), Align::Far, false);
        }

        discord_rect = {14.0f, kH - 50.0f, kRailW - 28.0f, 32.0f};
        if (hover_discord) {
            dl->AddRectFilled(pt(discord_rect.x, discord_rect.y), pt(discord_rect.right(), discord_rect.bottom()),
                              rgba(88, 101, 242, 48), ps(6.0f));
        }
        // Eye cutout color matches the Discord button's composited backdrop over the rail.
        const ImU32 discord_eye = hover_discord ? rgba(31, 31, 57) : rgba(18, 15, 14);
        drawDiscordLogo(dl, discord_rect.x + 12.0f, discord_rect.y + 8.0f, 16.0f,
                        hover_discord ? rgba(148, 160, 255) : muted, discord_eye);
        drawText(dl, fonts.meta, "Join Discord",
                 {discord_rect.x + 36.0f, discord_rect.y, discord_rect.w - 42.0f, discord_rect.h},
                 hover_discord ? ink : muted);

        // Right workspace content.
        const PageDef &page = kPages[menu];
        reset_rect = {};
        if (menu == kGamePage) {
            const Rect hero{kContentX, kHeaderY, kContentW, kGameHeroH};
            const ImVec2 hp0 = pt(hero.x, hero.y), hp1 = pt(hero.right(), hero.bottom());
            const float hr = ps(10.0f);
            if (background != nullptr) {
                const float v0 = 38.0f / kH;
                const float v1 = (38.0f + kW * kGameHeroH / kContentW) / kH;
                dl->AddImageRounded(reinterpret_cast<ImTextureID>(background), hp0, hp1,
                                    ImVec2(0.0f, v0), ImVec2(1.0f, v1), IM_COL32_WHITE, hr);
            } else {
                dl->AddRectFilled(hp0, hp1, rgba(24, 20, 18), hr);
            }
            // Exact 3-stop hero vertical shade clipped cleanly to the rounded hero card.
            const float mid_y = py(hero.y + hero.h * 0.55f);
            addRoundedVerticalGradient(dl, hp0, ImVec2(hp1.x, mid_y), hr, ImDrawFlags_RoundCornersTop,
                                       rgba(14, 11, 10, 20), rgba(14, 11, 10, 90));
            addRoundedVerticalGradient(dl, ImVec2(hp0.x, mid_y), hp1, hr, ImDrawFlags_RoundCornersBottom,
                                       rgba(14, 11, 10, 90), rgba(14, 11, 10, 238));

            dl->PushClipRect(hp0, hp1, true);
            const float logo_right = hero.right() - 22.0f;
            const float three_w = measureText(fonts.big, "3");
            drawChromeText(dl, fonts.big, "3",
                           {hero.x, hero.y + 14.0f, logo_right - hero.x, 60.0f}, hero.y + 14.0f, 60.0f, 2.0f);
            drawChromeText(dl, fonts.logo, "DEAD OR ALIVE",
                           {hero.x, hero.y + 32.0f, logo_right - hero.x - three_w - 6.0f, 38.0f}, hero.y + 32.0f, 38.0f, 2.0f);

            const std::string sep = "  \xC2\xB7  ";
            const std::string config = built()
                ? chosenName() + sep + choiceText(RESOLUTION, choice[RESOLUTION]) + sep + choiceText(WIDESCREEN, choice[WIDESCREEN])
                : discDetail();
            drawText(dl, fonts.title, built() ? "Ready to Fight" : "Build Required",
                     {hero.x + 20.0f, hero.bottom() - 56.0f, hero.w - 40.0f, 26.0f}, ink);
            drawText(dl, fonts.meta, config,
                     {hero.x + 20.0f, hero.bottom() - 28.0f, hero.w - 40.0f, 20.0f}, ink_soft);
            dl->PopClipRect();
            dl->AddRect(hp0, hp1, rgba(255, 255, 255, 28), hr, 0, border_1);
        } else {
            const float head_text_w = page.has_defaults ? kContentW - 190.0f : kContentW;
            drawText(dl, fonts.title, page.name, {kContentX, kHeaderY - 2.0f, head_text_w, 26.0f}, ink);
            drawText(dl, fonts.meta, pageInfo(menu), {kContentX, kHeaderY + 21.0f, head_text_w, 18.0f}, muted);
            if (page.has_defaults) {
                const bool armed = reset_armed_page == menu && SDL_GetTicks() < reset_armed_until;
                const std::string reset_label = std::string(armed ? "Confirm Reset?" : "Reset Defaults") +
                    (!gamepad_mode ? " (R)" : playstationPad() ? " (Triangle)" : " (Y)");
                const float rw = measureText(fonts.ctrl, reset_label) + 24.0f;
                reset_rect = {kContentRight - rw, kHeaderY + 4.0f, rw, 28.0f};
                dl->AddRectFilled(pt(reset_rect.x, reset_rect.y), pt(reset_rect.right(), reset_rect.bottom()),
                                  armed ? rgba(229, 181, 123, 56)
                                        : (hover_reset ? rgba(255, 255, 255, 24) : rgba(255, 255, 255, 12)),
                                  ps(6.0f));
                dl->AddRect(pt(reset_rect.x, reset_rect.y), pt(reset_rect.right(), reset_rect.bottom()),
                            armed ? gold : (hover_reset ? rgba(255, 255, 255, 50) : rgba(255, 255, 255, 24)),
                            ps(6.0f), 0, border_1);
                drawText(dl, fonts.ctrl, reset_label, reset_rect,
                         armed ? gold : (hover_reset ? ink : ink_soft), Align::Center, false);
            }
            dl->AddLine(pt(kContentX, kListTopY - 8.0f), pt(kContentRight, kListTopY - 8.0f), hairline, border_1);
        }

        // Scrollable grouped rows list.
        clampScroll(false);
        const auto &r = rows();
        std::vector<float> y_tops;
        float total_h = 0.0f;
        computeRowLayout(y_tops, total_h);
        const float list_top = listStartY(), list_bot = listBottom(), rh = currentRowH();
        const bool has_scroll = max_scroll_px > 0.5f;
        const float list_right = has_scroll ? kContentRight - 14.0f : kContentRight;
        row_rects.assign(r.size(), {});
        seg_rects.assign(r.size(), {});

        dl->PushClipRect(pt(kContentX - 2.0f, list_top), pt(kContentRight + 2.0f, std::max(list_top + 1.0f, list_bot)), true);
        for (size_t i = 0; i < r.size(); ++i) {
            const int item = r[i];
            const float ry = list_top + y_tops[i] - scroll_px;
            if (kRows[item].section != nullptr) {
                const float sy = ry - kSectionH;
                if (sy + kSectionH >= list_top && sy <= list_bot) {
                    const std::string sec = kRows[item].section;
                    const float sw = measureText(fonts.section, sec);
                    drawText(dl, fonts.section, sec, {kContentX + 2.0f, sy, sw + 6.0f, kSectionH}, muted, Align::Near, false);
                    dl->AddLine(pt(kContentX + sw + 14.0f, sy + kSectionH * 0.5f + 1.0f),
                                pt(list_right, sy + kSectionH * 0.5f + 1.0f), hairline, border_1);
                }
            }
            if (ry + rh < list_top || ry > list_bot) continue;

            const Rect rr{kContentX, ry, list_right - kContentX, rh};
            row_rects[i] = rr;
            const bool selected = in_page && static_cast<int>(i) == row;
            const bool hovered = static_cast<int>(i) == hover_row;
            if (selected || hovered) {
                dl->AddRectFilled(pt(rr.x, rr.y), pt(rr.right(), rr.bottom()),
                                  selected ? rgba(229, 181, 123, 24) : rgba(255, 255, 255, 11), ps(6.0f));
                if (selected) {
                    dl->AddRect(pt(rr.x, rr.y), pt(rr.right(), rr.bottom()),
                                rgba(229, 181, 123, 72), ps(6.0f), 0, border_1);
                }
            }

            drawText(dl, selected ? fonts.row_bold : fonts.row, kRows[item].label,
                     {rr.x + 12.0f, rr.y, 210.0f, rr.h}, selected ? ink : ink_soft);

            if (isButton(item)) {
                const std::string label = verb(item);
                const float bw = std::max(88.0f, measureText(fonts.ctrl, label) + 26.0f);
                const Rect btn{rr.right() - bw - 8.0f, rr.y + (rr.h - 26.0f) * 0.5f, bw, 26.0f};
                seg_rects[i] = {btn};
                const ImU32 fill_col = hovered ? rgba(229, 181, 123, 44)
                    : (selected ? rgba(255, 255, 255, 26) : rgba(255, 255, 255, 16));
                const ImU32 border_col = hovered ? rgba(229, 181, 123, 150) : rgba(255, 255, 255, 34);
                dl->AddRectFilled(pt(btn.x, btn.y), pt(btn.right(), btn.bottom()), fill_col, ps(6.0f));
                dl->AddRect(pt(btn.x, btn.y), pt(btn.right(), btn.bottom()), border_col, ps(6.0f), 0, border_1);
                drawText(dl, fonts.ctrl, label, btn, ink, Align::Center, false);
                const std::string detail = rowDetail(item);
                if (!detail.empty()) {
                    drawText(dl, fonts.meta, detail,
                             {rr.x + 190.0f, rr.y, std::max(20.0f, btn.x - (rr.x + 204.0f)), rr.h},
                             muted, Align::Far);
                }
            } else if (kRows[item].is_toggle) {
                const bool on = choice[item] != 0;
                const float tw = 42.0f, th = 22.0f;
                const Rect track{rr.right() - tw - 10.0f, rr.y + (rr.h - th) * 0.5f, tw, th};
                seg_rects[i] = {track};
                drawText(dl, fonts.meta, on ? "On" : "Off", {track.x - 46.0f, rr.y, 38.0f, rr.h},
                         on ? gold : muted, Align::Far, false);
                dl->AddRectFilled(pt(track.x, track.y), pt(track.right(), track.bottom()),
                                  on ? gold : rgba(255, 255, 255, 20), ps(th * 0.5f));
                dl->AddRect(pt(track.x, track.y), pt(track.right(), track.bottom()),
                            on ? gold : rgba(255, 255, 255, 42), ps(th * 0.5f), 0, border_1);
                const float knob_r = 8.0f;
                const float kx = on ? track.right() - 3.0f - knob_r : track.x + 3.0f + knob_r;
                dl->AddCircleFilled(pt(kx, track.y + th * 0.5f), ps(knob_r), on ? dark_ink : ink, 20);
            } else {
                const int n = std::max(1, count(item));
                std::vector<float> sws(n);
                float total_seg_w = 0.0f;
                for (int s = 0; s < n; ++s) {
                    sws[s] = std::max(46.0f, measureText(fonts.ctrl, choiceText(item, s)) + 20.0f);
                    total_seg_w += sws[s];
                }
                const float tray_h = 26.0f, tray_x = rr.right() - total_seg_w - 8.0f;
                const float tray_y = rr.y + (rr.h - tray_h) * 0.5f;
                dl->AddRectFilled(pt(tray_x, tray_y), pt(tray_x + total_seg_w, tray_y + tray_h),
                                  rgba(255, 255, 255, 11), ps(6.0f));
                seg_rects[i].resize(n);
                float sx = tray_x;
                for (int s = 0; s < n; ++s) {
                    const Rect sr{sx, tray_y, sws[s], tray_h};
                    seg_rects[i][s] = sr;
                    const bool active = s == choice[item];
                    const bool seg_hot = hovered && hover_seg == s;
                    if (active) {
                        dl->AddRectFilled(pt(sr.x + 1.5f, sr.y + 1.5f), pt(sr.right() - 1.5f, sr.bottom() - 1.5f),
                                          selected || seg_hot ? gold_hover : gold, ps(4.5f));
                    } else if (seg_hot) {
                        dl->AddRectFilled(pt(sr.x + 1.5f, sr.y + 1.5f), pt(sr.right() - 1.5f, sr.bottom() - 1.5f),
                                          rgba(255, 255, 255, 22), ps(4.5f));
                    }
                    drawText(dl, fonts.ctrl, choiceText(item, s), sr,
                             active ? dark_ink : (seg_hot ? ink : ink_soft), Align::Center, false);
                    sx += sws[s];
                }
                dl->AddRect(pt(tray_x, tray_y), pt(tray_x + total_seg_w, tray_y + tray_h),
                            rgba(255, 255, 255, 24), ps(6.0f), 0, border_1);
            }
        }
        dl->PopClipRect();

        if (has_scroll) {
            const float track_x = kContentRight - 5.0f;
            const float view_h = std::max(40.0f, list_bot - list_top);
            const float thumb_h = std::max(28.0f, view_h * view_h / std::max(view_h, total_h));
            const float thumb_y = list_top + (view_h - thumb_h) * (scroll_px / max_scroll_px);
            dl->AddRectFilled(pt(track_x, list_top), pt(track_x + 4.0f, list_top + view_h),
                              rgba(255, 255, 255, 20), ps(2.0f));
            dl->AddRectFilled(pt(track_x, thumb_y), pt(track_x + 4.0f, thumb_y + thumb_h),
                              rgba(229, 181, 123, 150), ps(2.0f));
        }

        // Progress strip above the footer during a build or an update's install.
        cancel_rect = {};
        if (is_busy) {
            const Rect strip{kContentX, kTaskBarY, kContentW, kTaskBarH};
            dl->AddRectFilled(pt(strip.x, strip.y), pt(strip.right(), strip.bottom()),
                              rgba(229, 181, 123, 28), ps(6.0f));
            dl->AddRect(pt(strip.x, strip.y), pt(strip.right(), strip.bottom()),
                        rgba(229, 181, 123, 85), ps(6.0f), 0, border_1);
            float text_right = strip.right() - 10.0f;
            if (canCancelTask()) {
                const float cw = std::max(68.0f, measureText(fonts.ctrl, "Cancel") + 22.0f);
                cancel_rect = {strip.right() - cw - 4.0f, strip.y + 3.0f, cw, strip.h - 6.0f};
                dl->AddRectFilled(pt(cancel_rect.x, cancel_rect.y), pt(cancel_rect.right(), cancel_rect.bottom()),
                                  hover_cancel ? danger_hover : danger, ps(5.0f));
                drawText(dl, fonts.ctrl, "Cancel", cancel_rect, IM_COL32_WHITE, Align::Center, false);
                text_right = cancel_rect.x - 8.0f;
            }
            const std::string bar_text = build != nullptr
                ? (!progress.empty() ? progress : "Starting the build")
                : "Downloading the update";
            drawText(dl, fonts.ctrl, bar_text,
                     {strip.x + 12.0f, strip.y, std::max(40.0f, text_right - (strip.x + 12.0f)), strip.h}, gold);
        }

        // Calm footer: the focused row's information on the left, subtle adaptive hints on the right.
        dl->AddRectFilled(pt(kRailW + 1.0f, kFooterY), pt(kW, kH), rgba(14, 12, 11, 238));
        dl->AddLine(pt(kRailW + 1.0f, kFooterY), pt(kW, kFooterY), hairline, border_1);

        const bool ps_pad = gamepad_mode && playstationPad();
        const std::string hint = build != nullptr
            ? (gamepad_mode
                   ? (ps_pad ? "L1/R1 Tab  \xC2\xB7  D-Pad Adjust  \xC2\xB7  Square Cancel"
                             : "LB/RB Tab  \xC2\xB7  D-Pad Adjust  \xC2\xB7  X Cancel")
                   : "Q/E Tab  \xC2\xB7  Arrows Adjust  \xC2\xB7  Ctrl+C Cancel")
            : (gamepad_mode
                   ? (ps_pad ? "L1/R1 Tab  \xC2\xB7  D-Pad Adjust  \xC2\xB7  Start Play"
                             : "LB/RB Tab  \xC2\xB7  D-Pad Adjust  \xC2\xB7  Start Play")
                   : "Q/E Tab  \xC2\xB7  Arrows Adjust  \xC2\xB7  F5 Play");
        const float hint_w = measureText(fonts.small, hint) + 8.0f;
        drawText(dl, fonts.small, hint, {kContentRight - hint_w, kFooterY, hint_w, kFooterH},
                 muted, Align::Far, false);
        const std::string info = !notice.empty() ? notice : (in_page ? rowInfo(r[row]) : pageInfo(menu));
        drawTextWrapped(dl, fonts.meta, info,
                        {kContentX, kFooterY + 4.0f, std::max(120.0f, kContentRight - hint_w - kContentX - 18.0f), kFooterH - 8.0f},
                        !notice.empty() ? gold : ink_soft);

        dl->PopClipRect();

        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }
};

// Native window drag and edge resize for the borderless desktop window (works on both X11 and Wayland).
SDL_HitTestResult SDLCALL windowHitTest(SDL_Window *window, const SDL_Point *area, void *data)
{
    auto *launcher = static_cast<Launcher *>(data);
    if (launcher == nullptr || launcher->fullscreen) return SDL_HITTEST_NORMAL;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window, &ww, &wh);
    if (ww <= 0 || wh <= 0) return SDL_HITTEST_NORMAL;

    float sx = 0.0f, sy = 0.0f;
    launcher->toScene(static_cast<float>(area->x), static_cast<float>(area->y), sx, sy);
    if (launcher->hitCap(sx, sy) >= 0) return SDL_HITTEST_NORMAL;

    constexpr int kBorder = 6;
    const bool left = area->x < kBorder, right = area->x >= ww - kBorder;
    const bool top = area->y < kBorder, bottom = area->y >= wh - kBorder;
    if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
    if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (top) return SDL_HITTEST_RESIZE_TOP;
    if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
    if (left) return SDL_HITTEST_RESIZE_LEFT;
    if (right) return SDL_HITTEST_RESIZE_RIGHT;

    if (sy >= 0.0f && sy < kTopH) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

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
    const SDL_DisplayID display = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *primary = SDL_GetCurrentDisplayMode(display);
    const int primary_h = primary != nullptr ? primary->h : 720;
    if (settings.height == 0) settings.height = primary_h;

    // Steam sets these in Game Mode and on the Deck, where a window would only
    // be letterboxed by gamescope anyway.
    const bool steam_fullscreen = SDL_getenv("SteamTenfoot") != nullptr || SDL_getenv("SteamDeck") != nullptr;

    int win_w = static_cast<int>(kW), win_h = static_cast<int>(kH);
    if (steam_fullscreen) {
        if (primary != nullptr && primary->w > 0 && primary->h > 0) {
            win_w = primary->w;
            win_h = primary->h;
        }
    } else {
        SDL_Rect work{};
        if (SDL_GetDisplayUsableBounds(display, &work) && work.w > 0 && work.h > 0) {
            const float dpi = std::max(1.0f, SDL_GetDisplayContentScale(display));
            const float fits = std::min(work.w * 0.92f / kW, work.h * 0.92f / kH);
            const float max_fit = std::min(work.w / kW, work.h / kH);
            const float s = max_fit < 1.0f ? max_fit : std::max(1.0f, std::min(dpi, fits));
            win_w = static_cast<int>(std::lround(kW * s));
            win_h = static_cast<int>(std::lround(kH * s));
        }
    }

    Launcher launcher;
    launcher.root = root;
    launcher.steam_mode = steam_fullscreen;
    launcher.fullscreen = steam_fullscreen;
    launcher.updater_available = isFile(root + "/VERSION");
    launcher.refreshInstalled();
    launcher.game_source = firstLine(root + "/private/game-source.txt");
    launcher.doaxbv_source = firstLine(root + "/private/doaxbv-path.txt");
    launcher.fonts.paths = discoverFonts();

    const SDL_WindowFlags flags = steam_fullscreen
        ? (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY)
        : (SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    SDL_Window *window = nullptr;
    if (!SDL_CreateWindowAndRenderer("Dead or Alive 3", win_w, win_h, flags, &window, &launcher.renderer)) {
        std::fprintf(stderr, "launcher: cannot open a window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    launcher.window = window;
    if (!steam_fullscreen) {
        SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        SDL_SetWindowHitTest(window, windowHitTest, &launcher);
    }
    launcher.arrow_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    launcher.hand_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    launcher.gamepad_mode = steam_fullscreen;

    if (SDL_Surface *icon = SDL_LoadPNG((root + "/private/launcher-icon.png").c_str())) {
        SDL_SetWindowIcon(window, icon);
        SDL_DestroySurface(icon);
    }
    SDL_SetRenderVSync(launcher.renderer, 1);
    SDL_SetRenderDrawBlendMode(launcher.renderer, SDL_BLENDMODE_BLEND);

    if (SDL_Surface *picture = SDL_LoadPNG((root + "/tools/launcher-background.png").c_str())) {
        launcher.background = SDL_CreateTextureFromSurface(launcher.renderer, picture);
        if (launcher.background != nullptr) SDL_SetTextureScaleMode(launcher.background, SDL_SCALEMODE_LINEAR);
        SDL_DestroySurface(picture);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui_ImplSDLRenderer3_Init(launcher.renderer);

    const auto nearestHeight = [](int height) {
        return std::max(0, static_cast<int>(std::upper_bound(std::begin(kHeights), std::end(kHeights), height) - std::begin(kHeights)) - 1);
    };
    launcher.defaults[RESOLUTION] = nearestHeight(primary_h);
    launcher.defaults[VOLUME] = static_cast<int>(std::size(kVolumes)) - 1;
    launcher.defaults[WATER] = 1;
    launcher.defaults[SWIMSUITS] = 1;
    launcher.defaults[CHECK_UPDATES] = 1;
    launcher.defaults[MOVIES] = 1;

    launcher.choice[RESOLUTION] = nearestHeight(settings.height);
    launcher.choice[MSAA] = indexOf(kSamples, settings.msaa, 0);
    launcher.choice[VOLUME] = indexOf(kVolumes, settings.volume, launcher.defaults[VOLUME]);
    launcher.choice[WIDESCREEN] = 3;
    for (int i = 0; i < static_cast<int>(std::size(kScreens)); ++i) {
        if (settings.screen == kScreens[i]) launcher.choice[WIDESCREEN] = i;
    }
    launcher.choice[DISPLAY_MODE] = 0;
    for (int i = 0; i < static_cast<int>(std::size(kDisplayModes)); ++i) {
        if (settings.display_mode == lower(kDisplayModes[i])) launcher.choice[DISPLAY_MODE] = i;
    }
    launcher.choice[HUD] = settings.stretch_hud ? 1 : 0;
    launcher.choice[FPS] = indexOf(kFrameRates, settings.fps, 0);
    launcher.choice[VRR] = settings.vrr ? 1 : 0;
    launcher.choice[WATER] = settings.enhanced_water ? 1 : 0;
    launcher.choice[FREE_CAMERA] = settings.free_camera ? 1 : 0;
    launcher.choice[SWIMSUITS] = settings.swimsuits ? 1 : 0;
    launcher.choice[START_FAVORITE] = settings.start_favorite ? 1 : 0;
    launcher.choice[CHECK_UPDATES] = settings.check_updates ? 1 : 0;
    launcher.choice[MOVIES] = settings.movies ? 1 : 0;
    launcher.chooseVersion(settings.version);
    launcher.row = launcher.built() ? kPlayRow : kDiscRow;
    if (launcher.updater_available && settings.check_updates) launcher.startUpdate(true);

    const auto shown = [&launcher](Settings s) {
        s.height = kHeights[launcher.choice[RESOLUTION]];
        s.msaa = kSamples[launcher.choice[MSAA]];
        s.volume = kVolumes[launcher.choice[VOLUME]];
        s.screen = kScreens[launcher.choice[WIDESCREEN]];
        s.display_mode = lower(kDisplayModes[launcher.choice[DISPLAY_MODE]]);
        if (launcher.choice[WIDESCREEN] == 3) {
            const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
            s.screen = mode != nullptr && mode->w * 9 > mode->h * 16
                ? std::to_string(std::min(mode->w, mode->h * 4)) + ":" + std::to_string(mode->h)
                : "64:27";
        }
        s.stretch_hud = launcher.choice[HUD] != 0;
        s.fps = kFrameRates[launcher.choice[FPS]];
        s.vrr = launcher.choice[VRR] != 0;
        s.enhanced_water = launcher.choice[WATER] != 0;
        s.free_camera = launcher.choice[FREE_CAMERA] != 0;
        s.swimsuits = launcher.choice[SWIMSUITS] != 0;
        s.start_favorite = launcher.choice[START_FAVORITE] != 0;
        s.check_updates = launcher.choice[CHECK_UPDATES] != 0;
        s.movies = launcher.choice[MOVIES] != 0;
        if (!launcher.versions.empty()) s.version = launcher.chosenName();
        return s;
    };
    const int shown_screen = launcher.choice[WIDESCREEN];
    Settings opened = shown(settings);
    if (shown_screen == 3) opened.screen = settings.screen;

    launcher.updateWindowTransform();
    int result = -1;
    int held_dx = 0, held_dy = 0;
    Uint64 next_repeat = 0;
    while (result < 0) {
        const Uint64 frame_start = SDL_GetTicks();
        SDL_Event event;
        while (result < 0 && SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_EVENT_QUIT:
                result = launcher.exitRequested();
                break;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
                launcher.updateWindowTransform();
                break;
            case SDL_EVENT_USER:
                if (event.user.data1 != nullptr) {
                    const std::string chosen_path(static_cast<char *>(event.user.data1));
                    SDL_free(event.user.data1);
                    if (event.user.code == kEventDoaxbvDisc) launcher.saveDoaxbvPath(chosen_path);
                    else launcher.useDisc(chosen_path, false);
                }
                break;
            case SDL_EVENT_DROP_FILE:
                if (event.drop.data != nullptr) launcher.useDisc(event.drop.data, true);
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
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_NORTH) launcher.resetCurrentPage();
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) launcher.switchPage(-1);
                else if (event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) launcher.switchPage(1);
                break;
            case SDL_EVENT_KEY_DOWN: {
                // A held key repeats. Only moves may, or one long press would confirm its own prompt.
                const SDL_Keycode key = event.key.key;
                if (event.key.repeat && (key == SDLK_R || key == SDLK_C || key == SDLK_RETURN || key == SDLK_SPACE ||
                                         key == SDLK_ESCAPE || key == SDLK_F5 || key == SDLK_F11)) break;
                launcher.gamepad_mode = false;
                launcher.clearNotice();
                const SDL_Keymod mods = event.key.mod;
                const bool ctrl = (mods & SDL_KMOD_CTRL) != 0;
                const bool alt = (mods & SDL_KMOD_ALT) != 0;
                const bool no_mod = (mods & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) == 0;
                if (event.key.key == SDLK_F11 || (event.key.key == SDLK_RETURN && alt)) {
                    launcher.toggleFullscreen();
                    break;
                }
                if (event.key.key == SDLK_F5 || (event.key.key == SDLK_RETURN && ctrl)) {
                    result = launcher.play();
                    break;
                }
                if (event.key.key == SDLK_C && ctrl && !alt) { launcher.cancelBuild(); break; }
                if (event.key.key == SDLK_TAB && no_mod) {
                    launcher.switchPage((mods & SDL_KMOD_SHIFT) != 0 ? -1 : 1);
                    break;
                }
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
                case SDLK_R: if (no_mod) launcher.resetCurrentPage(); break;
                case SDLK_RETURN:
                case SDLK_SPACE: result = launcher.accept(); break;
                case SDLK_ESCAPE: result = launcher.back(true); break;
                case SDLK_BACKSPACE: result = launcher.back(false); break;
                default: break;
                }
                break;
            }
            case SDL_EVENT_WINDOW_MOUSE_LEAVE:
                launcher.hover_cap = launcher.hover_tab = launcher.hover_row = launcher.hover_seg = -1;
                launcher.hover_cancel = launcher.hover_play = launcher.hover_reset = launcher.hover_discord = false;
                launcher.setHandCursor(false);
                break;
            case SDL_EVENT_MOUSE_MOTION: {
                float mx = 0.0f, my = 0.0f;
                launcher.toScene(event.motion.x, event.motion.y, mx, my);
                const int cap = launcher.hitCap(mx, my);
                const int m = launcher.hitTab(mx, my);
                const int i = launcher.hitRow(mx, my);
                launcher.hover_cap = cap;
                launcher.hover_tab = m;
                launcher.hover_row = i;
                launcher.hover_seg = launcher.hitSeg(i, mx, my);
                launcher.hover_cancel = launcher.cancel_rect.contains(mx, my);
                launcher.hover_play = launcher.play_rect.contains(mx, my);
                launcher.hover_reset = launcher.reset_rect.contains(mx, my);
                launcher.hover_discord = launcher.discord_rect.contains(mx, my);
                if (i >= 0) { launcher.in_page = true; launcher.row = i; }
                launcher.setHandCursor(cap >= 0 || m >= 0 || i >= 0 || launcher.hover_cancel ||
                                       launcher.hover_play || launcher.hover_reset || launcher.hover_discord);
                break;
            }
            case SDL_EVENT_MOUSE_WHEEL:
                if (launcher.max_scroll_px > 0.5f) {
                    launcher.scroll_px = std::clamp(launcher.scroll_px + (event.wheel.y > 0 ? -48.0f : 48.0f),
                                                    0.0f, launcher.max_scroll_px);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                if (event.button.button != SDL_BUTTON_LEFT) break;
                launcher.gamepad_mode = false;
                launcher.clearNotice();
                float x = 0.0f, y = 0.0f;
                launcher.toScene(event.button.x, event.button.y, x, y);
                const int cap = launcher.hitCap(x, y);
                if (cap >= 0) { result = launcher.pressCap(cap); break; }
                if (event.button.clicks == 2 && y >= 0.0f && y < kTopH) {
                    launcher.toggleFullscreen();
                    break;
                }
                if (launcher.discord_rect.contains(x, y)) { SDL_OpenURL(kDiscordUrl); break; }
                if (launcher.play_rect.contains(x, y)) { result = launcher.pressPrimaryCta(); break; }
                if (launcher.reset_rect.contains(x, y)) { launcher.resetCurrentPage(); break; }
                if (launcher.cancel_rect.contains(x, y)) { launcher.cancelBuild(); break; }
                const int m = launcher.hitTab(x, y);
                if (m >= 0) {
                    if (m != launcher.menu) launcher.openPage(m, 0);
                    launcher.in_page = true;
                    break;
                }
                const int i = launcher.hitRow(x, y);
                if (i < 0) break;
                launcher.in_page = true;
                launcher.row = i;
                const int item = launcher.rows()[i];
                const int seg = launcher.hitSeg(i, x, y);
                if (Launcher::isButton(item) || kRows[item].is_toggle || seg < 0 || seg >= launcher.count(item)) {
                    result = launcher.activate(item);
                } else {
                    launcher.choice[item] = seg;
                }
                break;
            }
            default:
                break;
            }
        }

        int dx = 0, dy = 0;
        heldDirection(dx, dy);
        if (dx != 0) dy = 0;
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
        if (result < 0) {
            launcher.draw();
            const Uint64 elapsed = SDL_GetTicks() - frame_start;
            if (elapsed < 16) SDL_Delay(static_cast<Uint32>(16 - elapsed));
        }
    }

    {
        settings = shown(settings);
        if (result != 0 && launcher.choice[WIDESCREEN] == shown_screen) settings.screen = opened.screen;
        if (!saveSettings(settings_path, settings, opened)) {
            std::fprintf(stderr, "launcher: cannot write %s\n", settings_path.c_str());
            if (result == 0) result = 1;
        }
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui::DestroyContext();
    if (launcher.background != nullptr) SDL_DestroyTexture(launcher.background);
    if (launcher.arrow_cursor != nullptr) SDL_DestroyCursor(launcher.arrow_cursor);
    if (launcher.hand_cursor != nullptr) SDL_DestroyCursor(launcher.hand_cursor);
    launcher.stopBuild();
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
