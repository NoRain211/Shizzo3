#include "input_host_win32.h"
#include "input_bindings.h"
#include "input_keyboard_win32.h"
#include "input_pulse_source.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <SDL3/SDL.h>

#include <ctype.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
static SRWLOCK host_lock = SRWLOCK_INIT;
#define lock_host() AcquireSRWLockExclusive(&host_lock)
#define unlock_host() ReleaseSRWLockExclusive(&host_lock)
#else
static pthread_mutex_t host_lock = PTHREAD_MUTEX_INITIALIZER;
#define lock_host() pthread_mutex_lock(&host_lock)
#define unlock_host() pthread_mutex_unlock(&host_lock)
#endif

enum {
    XBOX_DPAD_UP = 0x0001u,
    XBOX_DPAD_DOWN = 0x0002u,
    XBOX_DPAD_LEFT = 0x0004u,
    XBOX_DPAD_RIGHT = 0x0008u,
    XBOX_START = 0x0010u,
    XBOX_BACK = 0x0020u,
    XBOX_LEFT_THUMB = 0x0040u,
    XBOX_RIGHT_THUMB = 0x0080u,
    /* The game resends motors every frame; a stalled game stops rumbling. */
    RUMBLE_DURATION_MS = 1000u,
};

/* What a port holds: a gamepad and its joystick, or, for a device SDL has no
   gamepad mapping for, the joystick alone. Written under host_lock. */
typedef struct PadSlot {
    SDL_Gamepad *pad;
    SDL_Joystick *joystick; /* NULL for an empty port */
    SDL_JoystickID joystick_id;
    SDL_GamepadType type;
    char id[RECOMP_INPUT_PAD_ID_MAX];
    /* Each pad's name as the game can draw it, empty when it has nothing to show. */
    char shown_name[RECOMP_CONTROLLER_NAME_MAX + 1];
} PadSlot;
static PadSlot slots[RECOMP_INPUT_PORT_COUNT];
static char lost_ids[RECOMP_INPUT_PORT_COUNT][RECOMP_INPUT_PAD_ID_MAX]; /* the pad that left each empty port */
static char mapping_file[1024];
static bool mapping_file_dirty;
static uint32_t keyboard_port;
static bool keyboard_port_explicit;
static unsigned socd_mode;      /* RecompInputSocd; under host_lock */
static unsigned stick_deadzone; /* percent; under host_lock */
static bool last_input_keyboard;
static bool port_keyboard_used[RECOMP_INPUT_PORT_COUNT]; /* under host_lock */
static RecompInputSocdState socd_states[RECOMP_INPUT_PORT_COUNT];
static bool port_settling[RECOMP_INPUT_PORT_COUNT]; /* moved: silent until what is held is released */
static bool keyboard_last_focused;

#ifdef _WIN32
#define KEY(virtual_key, scancode) (virtual_key)
#else
#define KEY(virtual_key, scancode) (scancode)
enum {
    VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0d, VK_LEFT = 0x25,
    VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28,
};
#endif

#ifdef RECOMP_INPUT_TEST
static bool test_keys[RECOMP_INPUT_KEY_COUNT];
static int test_focused_override = -1;
#endif

#ifdef _WIN32
static bool pressed(int key)
{
#ifdef RECOMP_INPUT_TEST
    return key >= 0 && key < RECOMP_INPUT_KEY_COUNT && test_keys[key];
#else
    return (GetAsyncKeyState(key) & 0x8000) != 0;
#endif
}

static bool focused(void)
{
    DWORD foreground_process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foreground_process);
    return foreground_process == GetCurrentProcessId();
}

static unsigned long long tick_ms(void)
{
    return GetTickCount64();
}
#else
/* SDL tracks the keyboard from the events the presenter pumps each frame. */
static bool pressed(int key)
{
#ifdef RECOMP_INPUT_TEST
    return key >= 0 && key < RECOMP_INPUT_KEY_COUNT && test_keys[key];
#else
    const bool *keyboard = SDL_GetKeyboardState(NULL);
    return keyboard != NULL && keyboard[key];
#endif
}

static bool focused(void)
{
    return SDL_GetKeyboardFocus() != NULL;
}

static unsigned long long tick_ms(void)
{
    return SDL_GetTicks();
}
#endif

#ifdef RECOMP_INPUT_TEST
/* The test executable has no window; its keys stand in for the real ones. */
void recomp_input_host_test_key(uint32_t virtual_key, uint32_t scancode, bool down)
{
    const int key = KEY(virtual_key, scancode);
    if (key >= 0 && key < RECOMP_INPUT_KEY_COUNT) test_keys[key] = down;
}

void recomp_input_host_test_set_focused(int focused_state)
{
    test_focused_override = focused_state;
}
#endif

static bool trace_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("RECOMP_INPUT_TRACE") != NULL;
    return enabled != 0;
}

#ifndef _WIN32
/* Bindings store Windows virtual keys; SDL reads scancodes. These are
   the keys private/keyboard.json and run_game.py let a player bind. */
static uint8_t scancode_from_vk(unsigned long vk)
{
    if (vk >= 'A' && vk <= 'Z') return (uint8_t)(SDL_SCANCODE_A + (vk - 'A'));
    if (vk >= '1' && vk <= '9') return (uint8_t)(SDL_SCANCODE_1 + (vk - '1'));
    if (vk == '0') return SDL_SCANCODE_0;
    if (vk >= 0x70u && vk <= 0x7bu && vk != 0x79u && vk != 0x7au)
        return (uint8_t)(SDL_SCANCODE_F1 + (vk - 0x70u));
    switch (vk) {
    case 0x08u: return SDL_SCANCODE_BACKSPACE;
    case 0x09u: return SDL_SCANCODE_TAB;
    case 0x0du: return SDL_SCANCODE_RETURN;
    case 0x10u: return SDL_SCANCODE_LSHIFT;
    case 0x11u: return SDL_SCANCODE_LCTRL;
    case 0x1bu: return SDL_SCANCODE_ESCAPE;
    case 0x20u: return SDL_SCANCODE_SPACE;
    case 0x25u: return SDL_SCANCODE_LEFT;
    case 0x26u: return SDL_SCANCODE_UP;
    case 0x27u: return SDL_SCANCODE_RIGHT;
    case 0x28u: return SDL_SCANCODE_DOWN;
    default: return 0u;
    }
}
#endif

static uint8_t key_from_vk(unsigned long vk)
{
#ifdef _WIN32
    return vk > 0ul && vk < RECOMP_INPUT_KEY_COUNT ? (uint8_t)vk : 0u;
#else
    return scancode_from_vk(vk);
#endif
}

/* Host pad buttons a binding can take. SDL names face buttons by position,
   so Cross/Circle/Square/Triangle land on the Xbox A/B/X/Y slots. */
static const struct { int button, axis; } pad_sources[RECOMP_INPUT_PAD_SOURCE_COUNT] = {
    [RECOMP_INPUT_PAD_SOURCE_A] = {SDL_GAMEPAD_BUTTON_SOUTH, -1}, [RECOMP_INPUT_PAD_SOURCE_B] = {SDL_GAMEPAD_BUTTON_EAST, -1},
    [RECOMP_INPUT_PAD_SOURCE_X] = {SDL_GAMEPAD_BUTTON_WEST, -1}, [RECOMP_INPUT_PAD_SOURCE_Y] = {SDL_GAMEPAD_BUTTON_NORTH, -1},
    [RECOMP_INPUT_PAD_SOURCE_BACK] = {SDL_GAMEPAD_BUTTON_BACK, -1}, [RECOMP_INPUT_PAD_SOURCE_START] = {SDL_GAMEPAD_BUTTON_START, -1},
    [RECOMP_INPUT_PAD_SOURCE_LB] = {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, -1}, [RECOMP_INPUT_PAD_SOURCE_RB] = {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, -1},
    [RECOMP_INPUT_PAD_SOURCE_LT] = {-1, SDL_GAMEPAD_AXIS_LEFT_TRIGGER}, [RECOMP_INPUT_PAD_SOURCE_RT] = {-1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
    [RECOMP_INPUT_PAD_SOURCE_LS] = {SDL_GAMEPAD_BUTTON_LEFT_STICK, -1}, [RECOMP_INPUT_PAD_SOURCE_RS] = {SDL_GAMEPAD_BUTTON_RIGHT_STICK, -1},
    [RECOMP_INPUT_PAD_SOURCE_UP] = {SDL_GAMEPAD_BUTTON_DPAD_UP, -1}, [RECOMP_INPUT_PAD_SOURCE_DOWN] = {SDL_GAMEPAD_BUTTON_DPAD_DOWN, -1},
    [RECOMP_INPUT_PAD_SOURCE_LEFT] = {SDL_GAMEPAD_BUTTON_DPAD_LEFT, -1}, [RECOMP_INPUT_PAD_SOURCE_RIGHT] = {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, -1},
    [RECOMP_INPUT_PAD_SOURCE_MISC] = {SDL_GAMEPAD_BUTTON_MISC1, -1}, [RECOMP_INPUT_PAD_SOURCE_P1] = {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, -1},
    [RECOMP_INPUT_PAD_SOURCE_P2] = {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, -1}, [RECOMP_INPUT_PAD_SOURCE_P3] = {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, -1},
    [RECOMP_INPUT_PAD_SOURCE_P4] = {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, -1}, [RECOMP_INPUT_PAD_SOURCE_TOUCHPAD] = {SDL_GAMEPAD_BUTTON_TOUCHPAD, -1},
};



/* A joystick SDL cannot map: buttons 0, 1, 2... in the order most arcade
   encoders and DirectInput pads number them. */
static const uint8_t joystick_buttons[] = {
    RECOMP_INPUT_PAD_SOURCE_A, RECOMP_INPUT_PAD_SOURCE_B, RECOMP_INPUT_PAD_SOURCE_X, RECOMP_INPUT_PAD_SOURCE_Y,
    RECOMP_INPUT_PAD_SOURCE_LB, RECOMP_INPUT_PAD_SOURCE_RB, RECOMP_INPUT_PAD_SOURCE_LT, RECOMP_INPUT_PAD_SOURCE_RT,
    RECOMP_INPUT_PAD_SOURCE_BACK, RECOMP_INPUT_PAD_SOURCE_START, RECOMP_INPUT_PAD_SOURCE_LS, RECOMP_INPUT_PAD_SOURCE_RS,
    RECOMP_INPUT_PAD_SOURCE_MISC, RECOMP_INPUT_PAD_SOURCE_P1, RECOMP_INPUT_PAD_SOURCE_P2, RECOMP_INPUT_PAD_SOURCE_P3,
    RECOMP_INPUT_PAD_SOURCE_P4,
};

/* A bound Shift or Ctrl accepts either side, as the camera keys do. */
static bool pressed_binding(uint8_t key)
{
#ifdef _WIN32
    return pressed(key);
#else
    if (key == SDL_SCANCODE_LSHIFT) return pressed(SDL_SCANCODE_LSHIFT) || pressed(SDL_SCANCODE_RSHIFT);
    if (key == SDL_SCANCODE_LCTRL) return pressed(SDL_SCANCODE_LCTRL) || pressed(SDL_SCANCODE_RCTRL);
    return pressed(key);
#endif
}




void recomp_input_host_set_keyboard_port(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    lock_host();
    if (keyboard_port != port) {
        keyboard_port = port;
        memset(port_keyboard_used, 0, sizeof port_keyboard_used);
    }
    keyboard_port_explicit = true;
    unlock_host();
}

uint32_t recomp_input_host_keyboard_port(void)
{
    lock_host();
    static bool env_read;
    if (!env_read) {
        env_read = true;
        const char *port_env = getenv("RECOMP_KEYBOARD_PORT");
        if (!keyboard_port_explicit && port_env != NULL && port_env[0] >= '0' && port_env[0] <= '3' && port_env[1] == '\0')
            keyboard_port = (uint32_t)(port_env[0] - '0');
    }
    const uint32_t port = keyboard_port;
    unlock_host();
    return port;
}

void recomp_input_host_set_socd(unsigned mode)
{
    lock_host();
    socd_mode = mode < RECOMP_INPUT_SOCD_MODES ? mode : RECOMP_INPUT_SOCD_NEUTRAL;
    unlock_host();
}

unsigned recomp_input_host_socd(void)
{
    lock_host();
    const unsigned mode = socd_mode;
    unlock_host();
    return mode;
}

void recomp_input_host_set_stick_deadzone(unsigned percent)
{
    lock_host();
    stick_deadzone = percent < 100u ? percent : 0u;
    unlock_host();
}

unsigned recomp_input_host_stick_deadzone(void)
{
    lock_host();
    const unsigned percent = stick_deadzone;
    unlock_host();
    return percent;
}

void recomp_input_host_set_mapping_file(const char *path)
{
    lock_host();
    if (path != NULL && path[0] != '\0')
        snprintf(mapping_file, sizeof mapping_file, "%s", path);
    else
        mapping_file[0] = '\0';
    mapping_file_dirty = mapping_file[0] != '\0';
    unlock_host();
}

static int16_t clamp_axis(float value)
{
    return value >= 32767.0f ? INT16_MAX : value <= -32768.0f ? INT16_MIN : (int16_t)value;
}

void recomp_input_host_apply_deadzone(unsigned percent, int16_t *x, int16_t *y)
{
    if (percent == 0u) return;
    if (percent >= 100u) {
        *x = *y = 0;
        return;
    }
    const float full = 32767.0f, inner = full * (float)percent / 100.0f;
    const float length = SDL_sqrtf((float)*x * (float)*x + (float)*y * (float)*y);
    if (length <= inner) {
        *x = *y = 0;
        return;
    }
    float scale = full * (length - inner) / ((full - inner) * length);
    if (scale > 1.0f) scale = 1.0f;
    *x = clamp_axis((float)*x * scale);
    *y = clamp_axis((float)*y * scale);
}

bool recomp_input_host_pad_connected(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return false;
    lock_host();
    const bool connected = slots[port].joystick != NULL;
    unlock_host();
    return connected;
}

bool recomp_input_host_pad_in_use(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return false;
    lock_host();
    const bool in_use = slots[port].joystick != NULL && (port != keyboard_port || !port_keyboard_used[port]);
    unlock_host();
    return in_use;
}

bool recomp_input_host_pad_id(uint32_t port, char id[RECOMP_INPUT_PAD_ID_MAX])
{
    id[0] = '\0';
    if (port >= RECOMP_INPUT_PORT_COUNT) return false;
    lock_host();
    const bool present = slots[port].joystick != NULL && slots[port].id[0] != '\0';
    if (present) memcpy(id, slots[port].id, sizeof slots[port].id);
    unlock_host();
    return present;
}

bool recomp_input_host_pad_name(uint32_t port, char name[RECOMP_CONTROLLER_NAME_MAX + 1])
{
    name[0] = 0;
    if (port >= RECOMP_INPUT_PORT_COUNT) return false;
    lock_host();
    const bool shown = slots[port].joystick != NULL && slots[port].shown_name[0] != 0;
    if (shown) memcpy(name, slots[port].shown_name, sizeof slots[port].shown_name);
    unlock_host();
    return shown;
}

static bool playstation_type(SDL_GamepadType type)
{
    return type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5;
}

bool recomp_input_host_port_playstation_pad(uint32_t port)
{
    lock_host();
    const bool ps = port < RECOMP_INPUT_PORT_COUNT && slots[port].pad != NULL && playstation_type(slots[port].type);
    unlock_host();
    return ps;
}

int recomp_input_host_port_pad_family(uint32_t port)
{
    lock_host();
    const SDL_GamepadType type = port < RECOMP_INPUT_PORT_COUNT && slots[port].pad != NULL
        ? slots[port].type : SDL_GAMEPAD_TYPE_UNKNOWN;
    unlock_host();
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS3: return RECOMP_INPUT_PAD_FAMILY_PS3;
    case SDL_GAMEPAD_TYPE_PS4: return RECOMP_INPUT_PAD_FAMILY_PS4;
    case SDL_GAMEPAD_TYPE_PS5: return RECOMP_INPUT_PAD_FAMILY_PS5;
    default: return RECOMP_INPUT_PAD_FAMILY_XBOX;
    }
}

/* With host_lock held. */
static SDL_GamepadType active_pad_type_locked(bool *any_connected)
{
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick == NULL) continue;
        *any_connected = true;
#ifdef RECOMP_INPUT_TEST
        const char *fake = getenv("RECOMP_TEST_PAD_TYPE");
        if (fake != NULL) {
            if (strcmp(fake, "ps3") == 0) return SDL_GAMEPAD_TYPE_PS3;
            if (strcmp(fake, "ps4") == 0) return SDL_GAMEPAD_TYPE_PS4;
            if (strcmp(fake, "ps5") == 0) return SDL_GAMEPAD_TYPE_PS5;
            if (strcmp(fake, "xbox") == 0) return SDL_GAMEPAD_TYPE_XBOX360;
        }
#endif
        return slots[port].pad != NULL ? slots[port].type : SDL_GAMEPAD_TYPE_UNKNOWN;
    }
    *any_connected = false;
    return SDL_GAMEPAD_TYPE_UNKNOWN;
}

bool recomp_input_host_playstation_pad(void)
{
    lock_host();
    bool any = false;
    const bool ps = playstation_type(active_pad_type_locked(&any));
    unlock_host();
    return ps;
}

RecompInputPromptMode recomp_input_host_prompt_mode(void)
{
    lock_host();
    bool any = false;
    const SDL_GamepadType type = active_pad_type_locked(&any);
    const RecompInputPromptMode mode = (!any || last_input_keyboard)
        ? RECOMP_INPUT_PROMPT_KEYBOARD
        : playstation_type(type) ? RECOMP_INPUT_PROMPT_PLAYSTATION : RECOMP_INPUT_PROMPT_XBOX;
    unlock_host();
    return mode;
}

/* Only the test target defines RECOMP_INPUT_TEST, so RECOMP_TEST_FOCUSED
   never takes the focus check away in the game. */
static bool test_focused(void)
{
#ifdef RECOMP_INPUT_TEST
    if (test_focused_override >= 0) return test_focused_override != 0;
    static int set = -1;
    if (set < 0) set = getenv("RECOMP_TEST_FOCUSED") != NULL;
    return set != 0;
#else
    return false;
#endif
}

static RecompInputGamepad keyboard_buttons; /* what the keymap pressed in its last sample */
static RecompInputGamepad typing_buttons;   /* the part of it pressed by keys that type text */

void recomp_input_host_keyboard_buttons(RecompInputGamepad *pressed_buttons)
{
    *pressed_buttons = keyboard_buttons;
}

void recomp_input_host_typing_buttons(RecompInputGamepad *pressed_buttons)
{
    *pressed_buttons = typing_buttons;
}

/* Letters, digits, space, punctuation, the keypad and Backspace also type in a
   host text field; arrows, Enter, Escape and modifiers do not. */
static bool types_text(int key)
{
#ifdef _WIN32
    return key == VK_BACK || key == VK_SPACE || (key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z') ||
        (key >= VK_NUMPAD0 && key <= VK_DIVIDE) || (key >= VK_OEM_1 && key <= VK_OEM_3) ||
        (key >= VK_OEM_4 && key <= VK_OEM_8) || key == VK_OEM_102;
#else
    return key == SDL_SCANCODE_BACKSPACE || key == SDL_SCANCODE_SPACE ||
        (key >= SDL_SCANCODE_A && key <= SDL_SCANCODE_0) || (key >= SDL_SCANCODE_MINUS && key <= SDL_SCANCODE_SLASH) ||
        (key >= SDL_SCANCODE_KP_DIVIDE && key <= SDL_SCANCODE_KP_PERIOD) || key == SDL_SCANCODE_NONUSBACKSLASH;
#endif
}

static void pad_identity(SDL_Joystick *joystick, char id[RECOMP_INPUT_PAD_ID_MAX])
{
    const unsigned vendor = SDL_GetJoystickVendor(joystick), product = SDL_GetJoystickProduct(joystick);
    if (vendor != 0u || product != 0u) {
        snprintf(id, RECOMP_INPUT_PAD_ID_MAX, "%04x:%04x", vendor, product);
        return;
    }
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUID(joystick), guid, sizeof guid);
    snprintf(id, RECOMP_INPUT_PAD_ID_MAX, "guid:%s", guid);
}

/* A device SDL has no gamepad mapping for. Wheels, throttles and flight
   sticks rest off centre, so they would steer the menus. */
static bool usable_joystick(SDL_JoystickID id)
{
    const SDL_JoystickType type = SDL_GetJoystickTypeForID(id);
    return type != SDL_JOYSTICK_TYPE_WHEEL && type != SDL_JOYSTICK_TYPE_THROTTLE &&
        type != SDL_JOYSTICK_TYPE_FLIGHT_STICK;
}

static void load_mapping_file(void)
{
    char path[sizeof mapping_file];
    lock_host();
    const bool load = mapping_file_dirty && mapping_file[0] != '\0';
    if (load) {
        memcpy(path, mapping_file, sizeof path);
        mapping_file_dirty = false;
    }
    unlock_host();
    if (!load) return;
    if (SDL_GetPathInfo(path, NULL)) {
        const int added = SDL_AddGamepadMappingsFromFile(path);
        if (added < 0) fprintf(stderr, "recomp input: cannot read %s: %s\n", path, SDL_GetError());
        else fprintf(stderr, "recomp input: %d controller mappings from %s\n", added, path);
    }
}

/* Opens a device on the empty port a pad of its model last left, else the lowest. */
static void open_device(SDL_JoystickID id, bool gamepad)
{
    uint32_t to = RECOMP_INPUT_PORT_COUNT;
    lock_host();
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick == NULL) {
            if (to == RECOMP_INPUT_PORT_COUNT) to = port;
        } else if (slots[port].joystick_id == id) {
            unlock_host();
            return;
        }
    }
    unlock_host();
    if (to == RECOMP_INPUT_PORT_COUNT) return;
    PadSlot slot = {0};
    if (gamepad) {
        slot.pad = SDL_OpenGamepad(id);
        slot.joystick = slot.pad != NULL ? SDL_GetGamepadJoystick(slot.pad) : NULL;
        slot.type = slot.pad != NULL ? SDL_GetGamepadType(slot.pad) : SDL_GAMEPAD_TYPE_UNKNOWN;
    } else {
        slot.joystick = SDL_OpenJoystick(id);
        slot.type = SDL_GAMEPAD_TYPE_UNKNOWN;
    }
    if (slot.joystick == NULL) return;
    slot.joystick_id = id;
    pad_identity(slot.joystick, slot.id);
    const char *raw_name = gamepad ? SDL_GetGamepadName(slot.pad) : SDL_GetJoystickName(slot.joystick);
    recomp_controller_name(raw_name, slot.shown_name);
    lock_host();
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick == NULL && strcmp(lost_ids[port], slot.id) == 0) {
            to = port;
            break;
        }
    }
    if (slots[to].joystick != NULL) {
        to = RECOMP_INPUT_PORT_COUNT;
        for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
            if (slots[port].joystick == NULL) {
                to = port;
                break;
            }
        }
    }
    if (to == RECOMP_INPUT_PORT_COUNT) {
        unlock_host();
        if (slot.pad != NULL) SDL_CloseGamepad(slot.pad);
        else SDL_CloseJoystick(slot.joystick);
        return;
    }
    lost_ids[to][0] = '\0';
    slots[to] = slot;
    unlock_host();
    fprintf(stderr, "recomp input: %s '%s' (%s) on port=%u\n",
        gamepad ? "gamepad" : "joystick", raw_name != NULL ? raw_name : "", slot.id, (unsigned)to);
}

/* SDL starts lazily on the guest thread that polls it. There is no SDL event
   loop; SDL_UpdateGamepads pumps it. A device keeps its port until it
   disconnects or the player moves it (recomp_input_host_step_port). */
static void update_pads(void)
{
    static bool initialized;

    if (!initialized) {
        initialized = true;
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "recomp input: SDL gamepad init failed: %s\n", SDL_GetError());
        }
        SDL_SetJoystickEventsEnabled(false);
        SDL_SetGamepadEventsEnabled(false);
    }
    load_mapping_file();
    SDL_UpdateGamepads();
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        lock_host();
        SDL_Joystick *js = slots[port].joystick;
        unlock_host();
        if (js != NULL && !SDL_JoystickConnected(js)) {
            lock_host();
            PadSlot closed;
            memset(&closed, 0, sizeof closed);
            if (slots[port].joystick == js) {
                closed = slots[port];
                strcpy(lost_ids[port], closed.id);
                memset(&slots[port], 0, sizeof slots[port]);
                if (port != keyboard_port) {
                    memset(&socd_states[port], 0, sizeof socd_states[port]);
                }
                port_keyboard_used[port] = false;
                port_settling[port] = false;
            }
            unlock_host();
            if (closed.pad != NULL) SDL_CloseGamepad(closed.pad);
            else if (closed.joystick != NULL) SDL_CloseJoystick(closed.joystick);
        }
    }
    int count = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    /* Gamepads first, so an unmapped device never takes a port from one found with it. */
    for (int i = 0; ids != NULL && i < count; ++i)
        if (SDL_IsGamepad(ids[i])) open_device(ids[i], true);
    for (int i = 0; ids != NULL && i < count; ++i)
        if (!SDL_IsGamepad(ids[i]) && usable_joystick(ids[i])) open_device(ids[i], false);
    SDL_free(ids);
}

/* What a player can put on a port besides another port's pad. */
enum { DEVICE_KEYBOARD = RECOMP_INPUT_PORT_COUNT, DEVICE_NONE, DEVICE_COUNT };

/* Puts a device (the port of a pad, or one of the above) on a port, and what
   the port had where the device was. The keyboard can share a port with a pad;
   it moves only when it is what the port shows. False when no port is free
   for what has to move. With host_lock held. */
static bool give_port_locked(uint32_t port, uint32_t device)
{
    const uint32_t old_keyboard = keyboard_port;
    uint32_t keyboard = old_keyboard, other = 0u;
    while (other < RECOMP_INPUT_PORT_COUNT &&
           (other == port || other == old_keyboard || slots[other].joystick != NULL)) ++other;
    if (device == DEVICE_KEYBOARD) {
        if (slots[port].joystick == NULL) other = port;
        else if (slots[old_keyboard].joystick == NULL) other = old_keyboard;
        keyboard = port;
    } else {
        if (device != DEVICE_NONE) other = device;
        if (old_keyboard == port && (device == DEVICE_NONE || slots[port].joystick == NULL)) keyboard = other;
    }
    if (other == RECOMP_INPUT_PORT_COUNT) return false;
    const PadSlot moved = slots[port];
    slots[port] = slots[other];
    slots[other] = moved;
    if (keyboard_port != keyboard) memset(port_keyboard_used, 0, sizeof port_keyboard_used);
    keyboard_port = keyboard;
    keyboard_port_explicit = true;
    /* The press that moved a device must not press again on its new port.
       Settle only the ports touched by this swap so untouched pads stay responsive. */
    port_settling[port] = true;
    port_settling[other] = true;
    memset(&socd_states[port], 0, sizeof socd_states[port]);
    memset(&socd_states[other], 0, sizeof socd_states[other]);
    if (old_keyboard != keyboard && old_keyboard < RECOMP_INPUT_PORT_COUNT) {
        port_settling[old_keyboard] = true;
        memset(&socd_states[old_keyboard], 0, sizeof socd_states[old_keyboard]);
    }
    return true;
}

uint32_t recomp_input_host_step_port(uint32_t port, bool forward)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return recomp_input_host_keyboard_port();
    lock_host();
    /* Pads in the order they connected, which no move changes, so stepping reaches each. */
    uint32_t order[DEVICE_COUNT];
    unsigned count = 0u, at = 0u;
    for (uint32_t p = 0u; p < RECOMP_INPUT_PORT_COUNT; ++p) {
        if (slots[p].joystick == NULL) continue;
        unsigned i = count++;
        for (; i > 0u && slots[order[i - 1u]].joystick_id > slots[p].joystick_id; --i)
            order[i] = order[i - 1u];
        order[i] = p;
    }
    order[count++] = DEVICE_KEYBOARD;
    order[count++] = DEVICE_NONE;
    const uint32_t now = slots[port].joystick != NULL ? port
        : keyboard_port == port ? DEVICE_KEYBOARD : DEVICE_NONE;
    while (order[at] != now) ++at;
    do {
        at = (at + (forward ? 1u : count - 1u)) % count;
    } while (order[at] != now && !give_port_locked(port, order[at]));
    const uint32_t kb = keyboard_port;
    unlock_host();
    return kb;
}

void recomp_input_host_set_vibration(
    uint32_t port,
    uint16_t left_motor,
    uint16_t right_motor)
{
    static uint32_t traced[RECOMP_INPUT_PORT_COUNT];
    uint32_t motors = (uint32_t)left_motor << 16 | right_motor;

    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    lock_host();
    SDL_Joystick *js = slots[port].joystick;
    /* SDL sends only changed values and keeps a held value alive. Holding
       host_lock orders this against closing the device. */
    bool sent = js != NULL && SDL_RumbleJoystick(js, left_motor, right_motor, RUMBLE_DURATION_MS);
    unlock_host();
    if (js != NULL && trace_enabled() && traced[port] != motors) {
        traced[port] = motors;
        fprintf(stderr, "recomp input: vibration port=%u left=%u right=%u sent=%u\n",
            (unsigned)port, (unsigned)left_motor, (unsigned)right_motor, (unsigned)sent);
    }
}

void recomp_input_host_stop_vibration(void)
{
    lock_host();
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick != NULL)
            (void)SDL_RumbleJoystick(slots[port].joystick, 0u, 0u, 0u);
    }
    unlock_host();
}

static void trace_sample(
    const RecompInputGamepad *pad, SDL_Joystick *host, bool is_focused)
{
    static bool seen;
    static unsigned lines;
    static RecompInputGamepad previous;
    static SDL_JoystickID previous_id;
    static bool previous_focused;
    if (!trace_enabled() || lines >= 4096u) return;
    SDL_JoystickID id = host != NULL ? SDL_GetJoystickID(host) : 0;
    if (seen && memcmp(&previous, pad, sizeof previous) == 0 &&
        previous_id == id && previous_focused == is_focused) return;
    const char *host_name = host != NULL ? SDL_GetJoystickName(host) : NULL;
    fprintf(stderr,
        "[DEBUG-r501-input] tick_ms=%llu pad='%s' focused=%u"
        " digital=%04x analog=%02x,%02x,%02x,%02x,%02x,%02x,%02x,%02x"
        " axes=%d,%d,%d,%d\n",
        tick_ms(), host_name != NULL ? host_name : "none",
        is_focused ? 1u : 0u,
        (unsigned)pad->buttons, pad->analog_buttons[0], pad->analog_buttons[1],
        pad->analog_buttons[2], pad->analog_buttons[3], pad->analog_buttons[4],
        pad->analog_buttons[5], pad->analog_buttons[6], pad->analog_buttons[7],
        pad->thumb_lx, pad->thumb_ly, pad->thumb_rx, pad->thumb_ry);
    previous = *pad;
    previous_id = id;
    previous_focused = is_focused;
    seen = true;
    ++lines;
}

/* Host face buttons are digital, but Xbox ones report pressure, and games in
   analog-button mode read a full press as a hard hit. Report a light press
   instead: 0x20 is DOA3's pressed threshold, well below its 0x80 hard-press
   threshold. RECOMP_INPUT_BUTTON_PRESSURE (1-255) overrides it. */
static uint8_t pressed_pressure(void)
{
    static int pressure = -1;
    if (pressure < 0) {
        const char *text = getenv("RECOMP_INPUT_BUTTON_PRESSURE");
        long value = text != NULL ? strtol(text, NULL, 0) : 0;
        pressure = value >= 1 && value <= 255 ? (int)value : 0x20;
    }
    return (uint8_t)pressure;
}

/* An unmapped joystick's hat is the D-pad. Without a hat its stick is, as on
   arcade encoders that report the lever as two axes. */
static bool joystick_pressed(SDL_Joystick *joystick, int source)
{
    const bool lever = SDL_GetNumJoystickHats(joystick) <= 0;
    const Uint8 hat = lever ? SDL_HAT_CENTERED : SDL_GetJoystickHat(joystick, 0);
    const int x = lever ? SDL_GetJoystickAxis(joystick, 0) : 0, y = lever ? SDL_GetJoystickAxis(joystick, 1) : 0;
    switch (source) {
    case RECOMP_INPUT_PAD_SOURCE_UP: return (hat & SDL_HAT_UP) != 0 || y < -16000;
    case RECOMP_INPUT_PAD_SOURCE_DOWN: return (hat & SDL_HAT_DOWN) != 0 || y > 16000;
    case RECOMP_INPUT_PAD_SOURCE_LEFT: return (hat & SDL_HAT_LEFT) != 0 || x < -16000;
    case RECOMP_INPUT_PAD_SOURCE_RIGHT: return (hat & SDL_HAT_RIGHT) != 0 || x > 16000;
    default: break;
    }
    for (int i = 0; i < (int)sizeof joystick_buttons; ++i)
        if (joystick_buttons[i] == source) return SDL_GetJoystickButton(joystick, i);
    return false;
}

static uint8_t source_value(const PadSlot *slot, int source, bool is_trigger)
{
    if (source < 0 || source >= RECOMP_INPUT_PAD_SOURCE_COUNT) return 0u;
    if (slot->pad == NULL) {
        if (!joystick_pressed(slot->joystick, source)) return 0u;
        return is_trigger ? 0xffu : pressed_pressure();
    }
    if (pad_sources[source].axis >= 0) {
        const uint8_t raw = (uint8_t)(SDL_GetGamepadAxis(slot->pad, (SDL_GamepadAxis)pad_sources[source].axis) >> 7);
        if (is_trigger) return raw;
        return raw > RECOMP_INPUT_TRIGGER_DOWN ? pressed_pressure() : 0u;
    }
    if (!SDL_GetGamepadButton(slot->pad, (SDL_GamepadButton)pad_sources[source].button)) return 0u;
    return is_trigger ? 0xffu : pressed_pressure();
}

/* SDL Y axes point down; XInput Y axes point up. */
static int16_t up_axis(int16_t down)
{
    return down == INT16_MIN ? INT16_MAX : (int16_t)-down;
}

static void read_pad(const PadSlot *slot, RecompInputGamepad *gamepad)
{
    RecompInputBindingEntry bound[RECOMP_INPUT_BIND_COUNT];
    recomp_input_bindings_snapshot_pad(slot->id, bound);
    if (source_value(slot, RECOMP_INPUT_PAD_SOURCE_RS, true) > RECOMP_INPUT_TRIGGER_DOWN)
        gamepad->buttons |= XBOX_RIGHT_THUMB;
    for (size_t i = 0; i < RECOMP_INPUT_BIND_COUNT; ++i) {
        const int src = bound[i].source;
        if (src < 0 || src >= RECOMP_INPUT_PAD_SOURCE_COUNT) continue;
        if (bound[i].button != 0u) {
            const bool down = source_value(slot, src, true) > RECOMP_INPUT_TRIGGER_DOWN;
            if (down) gamepad->buttons |= bound[i].button;
        } else {
            const bool is_trigger = bound[i].analog == RECOMP_INPUT_ANALOG_LTRIG ||
                bound[i].analog == RECOMP_INPUT_ANALOG_RTRIG;
            const uint8_t value = source_value(slot, src, is_trigger);
            if (value > gamepad->analog_buttons[bound[i].analog])
                gamepad->analog_buttons[bound[i].analog] = value;
        }
    }
    if (slot->pad != NULL) {
        gamepad->thumb_lx = SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_LEFTX);
        gamepad->thumb_ly = up_axis(SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_LEFTY));
        gamepad->thumb_rx = SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_RIGHTX);
        gamepad->thumb_ry = up_axis(SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_RIGHTY));
    } else {
        /* Later axes may be triggers resting at an end, so only the first stick is
           read; a gamecontrollerdb.txt line maps the rest. */
        gamepad->thumb_lx = SDL_GetJoystickAxis(slot->joystick, 0);
        gamepad->thumb_ly = up_axis(SDL_GetJoystickAxis(slot->joystick, 1));
    }
    lock_host();
    const unsigned deadzone = stick_deadzone;
    unlock_host();
    recomp_input_host_apply_deadzone(deadzone, &gamepad->thumb_lx, &gamepad->thumb_ly);
    recomp_input_host_apply_deadzone(deadzone, &gamepad->thumb_rx, &gamepad->thumb_ry);
}

static RecompInputComboHook combo_hook;

void recomp_input_host_set_combo_hook(RecompInputComboHook hook)
{
    combo_hook = hook;
}

static RecompInputCaptureHook capture_hook;

void recomp_input_host_set_capture_hook(RecompInputCaptureHook hook)
{
    capture_hook = hook;
}

static bool sample(uint32_t port, RecompInputGamepad *gamepad, uint16_t *stick_clicks);

static bool pad_has_input(const RecompInputGamepad *gamepad, int stick)
{
    if (gamepad->buttons != 0u) return true;
    for (unsigned i = 0u; i < RECOMP_INPUT_ANALOG_BUTTON_COUNT; ++i)
        if (recomp_input_analog_down(gamepad, i)) return true;
    return gamepad->thumb_lx > stick || gamepad->thumb_lx < -stick ||
        gamepad->thumb_ly > stick || gamepad->thumb_ly < -stick ||
        gamepad->thumb_rx > stick || gamepad->thumb_rx < -stick ||
        gamepad->thumb_ry > stick || gamepad->thumb_ry < -stick;
}

bool recomp_input_host_sample(uint32_t port, RecompInputGamepad *gamepad)
{
    uint16_t stick_clicks = 0u;
    const bool present = sample(port, gamepad, &stick_clicks);
    if (present && capture_hook != NULL) capture_hook(port, gamepad, stick_clicks);
    return present;
}

/* While the combo hook reports its combo held (the swimsuit menu), the game
   gets none of that pad's buttons, sticks, d-pad or Start; Back stays the
   game's. The stick clicks are the combo's own, so the game never sees them. */
static void withhold_for_combo(uint32_t port, RecompInputGamepad *gamepad)
{
    const bool combo = combo_hook(port, gamepad);
    gamepad->buttons &= (uint16_t)~(XBOX_LEFT_THUMB | XBOX_RIGHT_THUMB);
    if (!combo) return;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_BLACK] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_WHITE] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_RTRIG] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_X] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_Y] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_A] = 0u;
    gamepad->analog_buttons[RECOMP_INPUT_ANALOG_B] = 0u;
    gamepad->buttons &= (uint16_t)~(XBOX_DPAD_UP | XBOX_DPAD_DOWN | XBOX_DPAD_LEFT | XBOX_DPAD_RIGHT | XBOX_START);
    gamepad->thumb_lx = gamepad->thumb_ly = gamepad->thumb_rx = gamepad->thumb_ry = 0;
}

/* Samples the keyboard bindings into keyboard_buttons and typing_buttons;
   false while the window does not have the keyboard. */
static bool sample_keyboard(void)
{
    memset(&keyboard_buttons, 0, sizeof keyboard_buttons);
    memset(&typing_buttons, 0, sizeof typing_buttons);
    if (!focused() && !test_focused()) {
        keyboard_last_focused = false;
        return false;
    }
    keyboard_last_focused = true;

    RecompInputBindingEntry bound[RECOMP_INPUT_BIND_COUNT];
    recomp_input_bindings_snapshot(false, bound);
    /* Alt+Enter switches fullscreen. The presenter swallows its messages, not
       the key's state, so Enter presses nothing from then until it is let go. */
    static bool alt_enter;
    const int enter = KEY(VK_RETURN, SDL_SCANCODE_RETURN);
    if (!pressed(enter)) alt_enter = false;
    else if (pressed(KEY(VK_MENU, SDL_SCANCODE_LALT)) || pressed(KEY(VK_MENU, SDL_SCANCODE_RALT))) alt_enter = true;
    for (size_t i = 0; i < RECOMP_INPUT_BIND_COUNT; ++i) {
        if (bound[i].source < 0) continue;
        const uint8_t key = key_from_vk((unsigned long)bound[i].source);
        if (key == 0u || (alt_enter && key == enter) || !pressed_binding(key)) continue;
        RecompInputGamepad *const into[2] = {&keyboard_buttons, types_text(key) ? &typing_buttons : NULL};
        for (unsigned j = 0; j < 2u && into[j] != NULL; ++j) {
            if (bound[i].button != 0u) into[j]->buttons |= bound[i].button;
            else if (bound[i].analog == RECOMP_INPUT_ANALOG_LTRIG || bound[i].analog == RECOMP_INPUT_ANALOG_RTRIG)
                into[j]->analog_buttons[bound[i].analog] = 0xffu;
            else into[j]->analog_buttons[bound[i].analog] = pressed_pressure();
        }
    }
    if (pad_has_input(&keyboard_buttons, 16000)) {
        lock_host();
        last_input_keyboard = true;
        unlock_host();
    }
    return true;
}

static bool sample(uint32_t port, RecompInputGamepad *gamepad, uint16_t *stick_clicks)
{
    if (gamepad == NULL || port >= RECOMP_INPUT_PORT_COUNT) {
        return false;
    }
    memset(gamepad, 0, sizeof *gamepad);
    update_pads();
    lock_host();
    const PadSlot slot = slots[port];
    unlock_host();
    bool pad_active = false;
    if (slot.joystick != NULL) {
        read_pad(&slot, gamepad);
        pad_active = pad_has_input(gamepad, 16000);
        if (pad_active) {
            lock_host();
            last_input_keyboard = false;
            unlock_host();
        }
    }
    const uint32_t kb_port = recomp_input_host_keyboard_port();
    /* Port 0 samples the keys for the host hotkeys, the keyboard's port for
       its pad. Polling the keys is stateless, so each port takes its own read
       and no order of ports can serve a stale one. */
    if (port == 0u || port == kb_port) sample_keyboard();
    if (port != kb_port) {
        if (pad_active) {
            lock_host();
            port_keyboard_used[port] = false;
            unlock_host();
        }
        if (slot.joystick == NULL) {
            lock_host();
            port_settling[port] = false;
            unlock_host();
            if (port == 0u) trace_sample(gamepad, slot.joystick, keyboard_last_focused);
            /* Port 0 stays connected, neutral, with the keyboard on another
               port: a netplay session keeps sending a pad for it. */
            return port == 0u;
        }
    } else {
        /* Keys first, so the keyboard's Tab (L3) and menu buttons reach the combo hook. */
        if (keyboard_last_focused) {
            gamepad->buttons |= keyboard_buttons.buttons;
            for (unsigned i = 0; i < RECOMP_INPUT_ANALOG_BUTTON_COUNT; ++i) /* the harder press of pad and key */
                if (keyboard_buttons.analog_buttons[i] > gamepad->analog_buttons[i])
                    gamepad->analog_buttons[i] = keyboard_buttons.analog_buttons[i];
        }
        const bool kb_active = keyboard_last_focused && pad_has_input(&keyboard_buttons, 16000);
        if (pad_active || kb_active) {
            lock_host();
            port_keyboard_used[port] = !pad_active && kb_active;
            unlock_host();
        }
    }
    lock_host();
    if (port_settling[port]) {
        port_settling[port] = pad_has_input(gamepad, 16000);
        memset(gamepad, 0, sizeof *gamepad);
    }
    /* Clean after merging keyboard and D-pad, before delivering to guest or rollback. */
    const unsigned mode = socd_mode;
    gamepad->buttons = recomp_input_bindings_socd(&socd_states[port], mode, gamepad->buttons);
    unlock_host();
    *stick_clicks = gamepad->buttons & (XBOX_LEFT_THUMB | XBOX_RIGHT_THUMB);
    if (combo_hook != NULL) withhold_for_combo(port, gamepad);
    if (port == 0u) trace_sample(gamepad, slot.joystick, keyboard_last_focused);
    return true;
}

bool recomp_input_host_sample_keyboard(uint32_t port, RecompInputGamepad *gamepad)
{
    if (gamepad == NULL || port >= RECOMP_INPUT_PORT_COUNT) return false;
    memset(gamepad, 0, sizeof *gamepad);
    sample_keyboard();
    if (keyboard_last_focused) {
        *gamepad = keyboard_buttons;
    }
    lock_host();
    if (port_settling[port]) {
        port_settling[port] = pad_has_input(gamepad, 16000);
        memset(gamepad, 0, sizeof *gamepad);
    }
    const unsigned mode = socd_mode;
    gamepad->buttons = recomp_input_bindings_socd(&socd_states[port], mode, gamepad->buttons);
    unlock_host();
    if (combo_hook != NULL) withhold_for_combo(port, gamepad);
    return true;
}

bool recomp_input_host_key(RecompInputHostKey key)
{
    if (!focused()) return false;
    switch (key) {
    case RECOMP_INPUT_HOST_KEY_F1: return pressed(KEY(VK_F1, SDL_SCANCODE_F1));
    case RECOMP_INPUT_HOST_KEY_F2: return pressed(KEY(VK_F2, SDL_SCANCODE_F2));
    case RECOMP_INPUT_HOST_KEY_GRAVE: return pressed(KEY(VK_OEM_3, SDL_SCANCODE_GRAVE));
    case RECOMP_INPUT_HOST_KEY_F12: return pressed(KEY(VK_F12, SDL_SCANCODE_F12));
    case RECOMP_INPUT_HOST_KEY_W: return pressed(KEY('W', SDL_SCANCODE_W));
    case RECOMP_INPUT_HOST_KEY_A: return pressed(KEY('A', SDL_SCANCODE_A));
    case RECOMP_INPUT_HOST_KEY_S: return pressed(KEY('S', SDL_SCANCODE_S));
    case RECOMP_INPUT_HOST_KEY_D: return pressed(KEY('D', SDL_SCANCODE_D));
    case RECOMP_INPUT_HOST_KEY_Q: return pressed(KEY('Q', SDL_SCANCODE_Q));
    case RECOMP_INPUT_HOST_KEY_E: return pressed(KEY('E', SDL_SCANCODE_E));
    case RECOMP_INPUT_HOST_KEY_R: return pressed(KEY('R', SDL_SCANCODE_R));
    case RECOMP_INPUT_HOST_KEY_Z: return pressed(KEY('Z', SDL_SCANCODE_Z));
    case RECOMP_INPUT_HOST_KEY_X: return pressed(KEY('X', SDL_SCANCODE_X));
    case RECOMP_INPUT_HOST_KEY_C: return pressed(KEY('C', SDL_SCANCODE_C));
    case RECOMP_INPUT_HOST_KEY_P: return pressed(KEY('P', SDL_SCANCODE_P));
    case RECOMP_INPUT_HOST_KEY_H: return pressed(KEY('H', SDL_SCANCODE_H));
    case RECOMP_INPUT_HOST_KEY_PERIOD: return pressed(KEY(VK_OEM_PERIOD, SDL_SCANCODE_PERIOD));
    case RECOMP_INPUT_HOST_KEY_BACKSLASH: return pressed(KEY(VK_OEM_5, SDL_SCANCODE_BACKSLASH));
    case RECOMP_INPUT_HOST_KEY_LEFT_BRACKET: return pressed(KEY(VK_OEM_4, SDL_SCANCODE_LEFTBRACKET));
    case RECOMP_INPUT_HOST_KEY_RIGHT_BRACKET: return pressed(KEY(VK_OEM_6, SDL_SCANCODE_RIGHTBRACKET));
    case RECOMP_INPUT_HOST_KEY_MINUS: return pressed(KEY(VK_OEM_MINUS, SDL_SCANCODE_MINUS));
    case RECOMP_INPUT_HOST_KEY_EQUALS: return pressed(KEY(VK_OEM_PLUS, SDL_SCANCODE_EQUALS));
    case RECOMP_INPUT_HOST_KEY_PAGE_UP: return pressed(KEY(0x21, SDL_SCANCODE_PAGEUP));
    case RECOMP_INPUT_HOST_KEY_PAGE_DOWN: return pressed(KEY(0x22, SDL_SCANCODE_PAGEDOWN));
    case RECOMP_INPUT_HOST_KEY_UP: return pressed(KEY(VK_UP, SDL_SCANCODE_UP));
    case RECOMP_INPUT_HOST_KEY_DOWN: return pressed(KEY(VK_DOWN, SDL_SCANCODE_DOWN));
    case RECOMP_INPUT_HOST_KEY_LEFT: return pressed(KEY(VK_LEFT, SDL_SCANCODE_LEFT));
    case RECOMP_INPUT_HOST_KEY_RIGHT: return pressed(KEY(VK_RIGHT, SDL_SCANCODE_RIGHT));
    case RECOMP_INPUT_HOST_KEY_RETURN: return pressed(KEY(VK_RETURN, SDL_SCANCODE_RETURN));
    case RECOMP_INPUT_HOST_KEY_BACKSPACE: return pressed(KEY(VK_BACK, SDL_SCANCODE_BACKSPACE));
    case RECOMP_INPUT_HOST_KEY_SHIFT:
        return pressed(KEY(VK_LSHIFT, SDL_SCANCODE_LSHIFT)) || pressed(KEY(VK_RSHIFT, SDL_SCANCODE_RSHIFT));
    case RECOMP_INPUT_HOST_KEY_CONTROL:
        return pressed(KEY(VK_LCONTROL, SDL_SCANCODE_LCTRL)) || pressed(KEY(VK_RCONTROL, SDL_SCANCODE_RCTRL));
    case RECOMP_INPUT_HOST_KEY_F3: return pressed(KEY(VK_F3, SDL_SCANCODE_F3));
    case RECOMP_INPUT_HOST_KEY_1: return pressed(KEY('1', SDL_SCANCODE_1));
    case RECOMP_INPUT_HOST_KEY_2: return pressed(KEY('2', SDL_SCANCODE_2));
    case RECOMP_INPUT_HOST_KEY_F5: return pressed(KEY(VK_F5, SDL_SCANCODE_F5));
    case RECOMP_INPUT_HOST_KEY_F6: return pressed(KEY(VK_F6, SDL_SCANCODE_F6));
    case RECOMP_INPUT_HOST_KEY_F: return pressed(KEY('F', SDL_SCANCODE_F));
    case RECOMP_INPUT_HOST_KEY_G: return pressed(KEY('G', SDL_SCANCODE_G));
    case RECOMP_INPUT_HOST_KEY_F4: return pressed(KEY(VK_F4, SDL_SCANCODE_F4));
    case RECOMP_INPUT_HOST_KEY_ESCAPE: return pressed(KEY(VK_ESCAPE, SDL_SCANCODE_ESCAPE));
    case RECOMP_INPUT_HOST_KEY_COUNT: break;
    }
    return false;
}

bool recomp_input_host_mouse_drag(float *dx, float *dy)
{
    static bool dragging;
    static float last_x, last_y;
    float x = 0.0f, y = 0.0f;
    bool held = false;

    *dx = *dy = 0.0f;
    if (focused()) {
#ifdef _WIN32
        /* GetAsyncKeyState reads physical buttons; swapped buttons put the
           logical right one on the left. */
        const int right = GetSystemMetrics(SM_SWAPBUTTON) ? VK_LBUTTON : VK_RBUTTON;
        POINT point = {0, 0};
        held = pressed(right) && GetCursorPos(&point);
        if (held && !dragging) {
            /* A drag starts only over the game's client area. */
            HWND window = GetForegroundWindow();
            POINT client = point;
            RECT area;
            held = ScreenToClient(window, &client) && GetClientRect(window, &area) &&
                PtInRect(&area, client);
        }
        x = (float)point.x;
        y = (float)point.y;
#else
        held = (SDL_GetMouseState(&x, &y) & SDL_BUTTON_RMASK) != 0u;
#endif
    }
    if (held && dragging) {
        *dx = x - last_x;
        *dy = y - last_y;
    }
    dragging = held;
    last_x = x;
    last_y = y;
    return held;
}

bool recomp_input_host_pointer(float *x, float *y, float *width, float *height)
{
    if (!focused()) return false;
#ifdef _WIN32
    HWND window = GetForegroundWindow();
    POINT point;
    RECT area;
    if (!GetCursorPos(&point) || !ScreenToClient(window, &point) || !GetClientRect(window, &area) ||
        !PtInRect(&area, point)) return false;
    *x = (float)point.x;
    *y = (float)point.y;
    *width = (float)area.right;
    *height = (float)area.bottom;
#else
    int w = 0, h = 0;
    SDL_Window *window = SDL_GetMouseFocus();
    if (window == NULL || !SDL_GetWindowSize(window, &w, &h) || w <= 0 || h <= 0) return false;
    SDL_GetMouseState(x, y);
    *width = (float)w;
    *height = (float)h;
#endif
    return true;
}
