#include "input_bindings.h"
#include "input_host_win32.h"
#include "input_pulse_source.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

static uint32_t rumbled[2];

static bool SDLCALL record_rumble(void *userdata, Uint16 low, Uint16 high)
{
    rumbled[(uintptr_t)userdata] = (uint32_t)low << 16 | high;
    return true;
}

/* A combo held with the left stick's click, as the swimsuit switch uses. */
static uint16_t combo_seen;

static bool combo_on_left_thumb(uint32_t port, const RecompInputGamepad *gamepad)
{
    (void)port;
    combo_seen = gamepad->buttons;
    return (gamepad->buttons & 0x0040u) != 0;
}

static uint16_t captured_clicks;

/* A capture hook that takes the pad, as the free camera does while it flies. */
static void capture_all(uint32_t port, RecompInputGamepad *gamepad, uint16_t stick_clicks)
{
    (void)port;
    captured_clicks = stick_clicks;
    memset(gamepad, 0, sizeof *gamepad);
}

static SDL_Joystick *attach(uintptr_t index, SDL_JoystickID *id)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = index == 0u ? "First  Pad" : "Second Pad";
    desc.userdata = (void *)index;
    desc.Rumble = record_rumble;
    *id = SDL_AttachVirtualJoystick(&desc);
    return *id != 0 ? SDL_OpenJoystick(*id) : NULL;
}

/* CMake runs this with RECOMP_KEYMAP=a=20,bogus,start=74,x=53,ltrig=31 and
   RECOMP_TEST_FOCUSED=1: Space is A, F5 is Start, S is X and 1 is the left
   trigger. The keys those had press nothing, and Y, which had S, has no key.
   "bogus" has no key and is skipped without losing the entries after it. */
static int keymap(void)
{
    RecompInputGamepad pad, keys;
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, true);
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, true);
    recomp_input_host_test_key(0x53u, SDL_SCANCODE_S, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u && (pad.buttons & 0x0010u) == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0x20u && pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    recomp_input_host_test_key(0x20u, SDL_SCANCODE_SPACE, true);
    recomp_input_host_test_key(0x74u, SDL_SCANCODE_F5, true);
    recomp_input_host_test_key(0x31u, SDL_SCANCODE_1, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u && (pad.buttons & 0x0010u) != 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0xffu);
    /* What the free camera leaves out while it flies. */
    recomp_input_host_keyboard_buttons(&keys);
    CHECK(keys.buttons == 0x0010u && keys.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    CHECK(keys.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0x20u && keys.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    CHECK(keys.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u && keys.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0xffu);
    /* What a netplay text field leaves out: Space, S and 1 type, F5 does not. */
    recomp_input_host_typing_buttons(&keys);
    CHECK(keys.buttons == 0u && keys.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    CHECK(keys.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0x20u && keys.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0xffu);
    /* Binding query, lookup and rebind with conflict swap. */
    CHECK(strcmp(recomp_input_host_binding_name(RECOMP_INPUT_BIND_A), "a") == 0);
    CHECK(strcmp(recomp_input_host_binding_name(RECOMP_INPUT_BIND_L3), "l3") == 0);
    CHECK(recomp_input_host_binding_name(RECOMP_INPUT_BIND_COUNT) == NULL);
    CHECK(recomp_input_host_source(false, "space") == 0x20);
    CHECK(strcmp(recomp_input_host_source_name(false, 0x20), "Space") == 0);
    /* A PlayStation pad names the same sources its own way. */
    CHECK(strcmp(recomp_input_bindings_source_label(RECOMP_INPUT_PAD_FAMILY_PS5, true, RECOMP_INPUT_PAD_SOURCE_A), "Cross") == 0);
    CHECK(strcmp(recomp_input_bindings_source_label(RECOMP_INPUT_PAD_FAMILY_PS4, true, RECOMP_INPUT_PAD_SOURCE_BACK), "Share") == 0);
    CHECK(strcmp(recomp_input_bindings_source_label(RECOMP_INPUT_PAD_FAMILY_PS3, true, RECOMP_INPUT_PAD_SOURCE_START), "Start") == 0);
    CHECK(strcmp(recomp_input_bindings_source_label(RECOMP_INPUT_PAD_FAMILY_XBOX, true, RECOMP_INPUT_PAD_SOURCE_A), "A") == 0);
    CHECK(strcmp(recomp_input_bindings_source_label(RECOMP_INPUT_PAD_FAMILY_PS5, false, 0x20), "Space") == 0);
    CHECK(recomp_input_host_source(false, "F11") == -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, false) == 0x20);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_Y, false) == -1);
    /* Rebinding A to B's key ('X') swaps B to A's old key (Space). */
    recomp_input_host_bind(RECOMP_INPUT_BIND_A, false, 'X');
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, false) == 'X');
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_B, false) == 0x20);
    /* Keyboard player port assignment: moving the keyboard to P2 drives port 1
       and leaves port 0 disconnected when no physical pad is on port 0. */
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, false);
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, false);
    recomp_input_host_test_key(0x53u, SDL_SCANCODE_S, false);
    recomp_input_host_test_key(0x20u, SDL_SCANCODE_SPACE, false);
    recomp_input_host_test_key(0x74u, SDL_SCANCODE_F5, false);
    recomp_input_host_test_key(0x31u, SDL_SCANCODE_1, false);
    recomp_input_host_bind(RECOMP_INPUT_BIND_A, false, -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, false) == 'Z');
    recomp_input_host_set_keyboard_port(1u);
    CHECK(recomp_input_host_keyboard_port() == 1u);
    recomp_input_host_set_keyboard_port(99u);
    CHECK(recomp_input_host_keyboard_port() == 1u);
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, true);
    /* Port 0 still answers, neutral, with no pad on it. */
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    CHECK(recomp_input_host_prompt_mode() == RECOMP_INPUT_PROMPT_KEYBOARD);
    /* Polling the keyboard's port first must not lag a key's release. */
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, false);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, false);
    recomp_input_host_set_keyboard_port(0u);
    CHECK(recomp_input_host_sample(0u, &pad) &&
          recomp_input_host_sample(1u, &pad) == recomp_input_host_pad_connected(1u));
    puts("input host keymap: ok");
    return 0;
}

/* CMake runs this with the default keymap and RECOMP_TEST_FOCUSED=1: Enter
   is Start, but not while it is the Enter of Alt+Enter. */
static int alt_enter(void)
{
    RecompInputGamepad pad;
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, true);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) != 0u);
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, false);
    recomp_input_host_test_key(0x12u, SDL_SCANCODE_LALT, true);
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, true);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) == 0u);
    recomp_input_host_test_key(0x12u, SDL_SCANCODE_LALT, false);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) == 0u); /* until Enter is let go */
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, false);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) == 0u);
    recomp_input_host_test_key(0x0du, SDL_SCANCODE_RETURN, true);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) != 0u);
    puts("input host alt-enter: ok");
    return 0;
}

/* CMake runs this with the default keymap and RECOMP_TEST_FOCUSED=1: Tab is
   L3, so the keyboard alone opens the swimsuit menu, and while the menu is
   open the game gets none of the keys' buttons either. */
static int keyboard_menu(void)
{
    RecompInputGamepad pad;
    recomp_input_host_set_combo_hook(combo_on_left_thumb);
    recomp_input_host_test_key(0x09u, SDL_SCANCODE_TAB, true);
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK((combo_seen & 0x0040u) != 0u && (pad.buttons & 0x0040u) == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    /* The keys' own L3, so the free camera can tell it from a pad's. */
    RecompInputGamepad keys;
    recomp_input_host_keyboard_buttons(&keys);
    CHECK((keys.buttons & 0x0040u) != 0u);
    recomp_input_host_test_key(0x09u, SDL_SCANCODE_TAB, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK((combo_seen & 0x0040u) == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    recomp_input_host_set_combo_hook(NULL);
    puts("input host keyboard menu: ok");
    return 0;
}

/* CMake runs this with RECOMP_KEYBOARD_PORT=2 and RECOMP_TEST_FOCUSED=1:
   verifies JSON file loading (including unbound "" and conflict clearing)
   and startup keyboard port selection from the environment. */
static int keyboard_json(void)
{
    CHECK(recomp_input_host_keyboard_port() == 2u);
    const char *path = "recomp_input_host_keyboard_test.json";
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    fputs("{\n  \"a\": \"Space\",\n  \"b\": \"\",\n  \"x\": \"S\",\n  \"l3\": \"T\",\n  \"unknown\": \"Z\"\n}\n", file);
    fclose(file);
    CHECK(recomp_input_host_load_keyboard_settings(path));
    remove(path);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, false) == 0x20);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_B, false) == -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_X, false) == 'S');
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_Y, false) == -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_L3, false) == 'T');

    /* Malformed JSON is refused and leaves loaded bindings intact. */
    file = fopen(path, "wb");
    CHECK(file != NULL);
    fputs("{\"a\":", file);
    fclose(file);
    CHECK(!recomp_input_host_load_keyboard_settings(path));
    remove(path);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, false) == 0x20);

    RecompInputGamepad pad;
    recomp_input_host_test_key(0x20u, SDL_SCANCODE_SPACE, true);
    recomp_input_host_test_key(0x54u, SDL_SCANCODE_T, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(1u, &pad) == recomp_input_host_pad_connected(1u) &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(2u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u && (pad.buttons & 0x0040u) != 0u);
    CHECK(recomp_input_host_prompt_mode() == RECOMP_INPUT_PROMPT_KEYBOARD);
    recomp_input_host_test_key(0x20u, SDL_SCANCODE_SPACE, false);
    recomp_input_host_test_key(0x54u, SDL_SCANCODE_T, false);
    puts("input host keyboard json: ok");
    return 0;
}

static void disable_physical_pads(void)
{
    /* Only virtual gamepads may be visible to the tests. */
    const char *drivers[] = {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_RAWINPUT,
        SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_DIRECTINPUT,
        SDL_HINT_JOYSTICK_GAMEINPUT};
    for (size_t i = 0; i < sizeof drivers / sizeof drivers[0]; ++i) SDL_SetHint(drivers[i], "0");
}

/* Opposite directions, held in each order, under each mode. */
static int test_socd(void)
{
    enum { UP = 1u, DOWN = 2u, LEFT = 4u, RIGHT = 8u, START = 0x10u };
    RecompInputSocdState state = {0};
#define CLEAN(mode, buttons) recomp_input_bindings_socd(&state, RECOMP_INPUT_SOCD_##mode, (buttons))
    CHECK(CLEAN(NEUTRAL, LEFT | START) == (LEFT | START) && CLEAN(NEUTRAL, UP | RIGHT) == (UP | RIGHT));
    CHECK(CLEAN(NEUTRAL, LEFT | RIGHT | UP | START) == (UP | START) && CLEAN(NEUTRAL, UP | DOWN | LEFT) == LEFT);
    CHECK(CLEAN(UP, UP | DOWN) == UP && CLEAN(UP, LEFT | RIGHT | DOWN) == DOWN &&
          CLEAN(UP, UP | DOWN | LEFT | RIGHT) == UP);
    CHECK(CLEAN(OFF, UP | DOWN | LEFT | RIGHT) == (UP | DOWN | LEFT | RIGHT));
    /* Last: the newer press wins while both are held, and the older one is back on its release. */
    CHECK(CLEAN(LAST, 0u) == 0u && CLEAN(LAST, LEFT) == LEFT);
    CHECK(CLEAN(LAST, LEFT | RIGHT) == RIGHT && CLEAN(LAST, LEFT | RIGHT) == RIGHT);
    CHECK(CLEAN(LAST, LEFT) == LEFT && CLEAN(LAST, LEFT | RIGHT) == RIGHT);
    CHECK(CLEAN(LAST, RIGHT) == RIGHT && CLEAN(LAST, LEFT | RIGHT) == LEFT);
    /* Each axis keeps its own order. */
    CHECK(CLEAN(LAST, LEFT | RIGHT | DOWN) == (LEFT | DOWN) && CLEAN(LAST, LEFT | RIGHT | DOWN | UP) == (LEFT | UP));
    CHECK(CLEAN(LAST, 0u) == 0u);
    /* Both in one sample have no order, so neither wins until one is let go. */
    CHECK(CLEAN(LAST, UP | DOWN) == 0u && CLEAN(LAST, DOWN) == DOWN && CLEAN(LAST, UP | DOWN) == UP);
#undef CLEAN
    return 0;
}

static int test_deadzone(void)
{
    int16_t x, y;
#define ZONE(percent, from_x, from_y) (x = (from_x), y = (from_y), recomp_input_host_apply_deadzone((percent), &x, &y))
    ZONE(0u, 123, INT16_MIN);
    CHECK(x == 123 && y == INT16_MIN);
    ZONE(100u, INT16_MAX, INT16_MIN);
    CHECK(x == 0 && y == 0);
    ZONE(20u, 6553, 0);
    CHECK(x == 0 && y == 0);
    ZONE(20u, 4500, -4500); /* 6364 from the centre: inside radial zone */
    CHECK(x == 0 && y == 0);
    ZONE(20u, 6600, 0); /* just past the edge starts near 0 */
    CHECK(x > 0 && x < 100 && y == 0);
    ZONE(20u, 0, -19660); /* halfway from the edge to full */
    CHECK(x == 0 && y < -16300 && y > -16450);
    ZONE(20u, 9000, 12000); /* angle stays */
    CHECK(x * 4 - y * 3 >= -4 && x * 4 - y * 3 <= 4 && x > 0);
    for (unsigned percent = 10u; percent <= 30u; percent += 5u) {
        ZONE(percent, INT16_MAX, 0);
        CHECK(x >= INT16_MAX - 1 && y == 0);
        ZONE(percent, 0, INT16_MIN);
        CHECK(x == 0 && y <= -INT16_MAX);
        ZONE(percent, INT16_MAX, INT16_MIN); /* square gate corner must not wrap */
        CHECK(x >= INT16_MAX - 1 && y <= -INT16_MAX);
        ZONE(percent, INT16_MAX, 16000);
        CHECK(x == INT16_MAX && y == 16000);
        ZONE(percent, INT16_MIN, 16000);
        CHECK(x == INT16_MIN && y == 16000);
        int16_t before = 0;
        for (int from = 0; from <= INT16_MAX; from += 97) {
            ZONE(percent, (int16_t)from, 0);
            CHECK(x >= before && x - before < 200);
            before = x;
        }
    }
#undef ZONE
    return 0;
}

static SDL_Joystick *attach_as(const char *name, SDL_JoystickType type, uint16_t product, uint16_t hats, SDL_JoystickID *id)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = (Uint16)type;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.nhats = hats;
    desc.name = name;
    desc.vendor_id = 0x1209;
    desc.product_id = product;
    *id = SDL_AttachVirtualJoystick(&desc);
    return *id != 0 ? SDL_OpenJoystick(*id) : NULL;
}

/* What each port shows: a pad's first letter, K for the keyboard, - for nothing. */
static const char *layout(void)
{
    static char text[RECOMP_INPUT_PORT_COUNT + 1];
    char name[RECOMP_CONTROLLER_NAME_MAX + 1];
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port)
        text[port] = recomp_input_host_pad_name(port, name) ? name[0]
            : recomp_input_host_keyboard_port() == port ? 'K' : '-';
    return text;
}

static bool layout_is(const char *want)
{
    const char *now = layout();
    if (strcmp(now, want) != 0) fprintf(stderr, "ports are %s, not %s\n", now, want);
    return strcmp(now, want) == 0;
}

static void clear_test_keys(void)
{
    recomp_input_host_test_key(0x25u, SDL_SCANCODE_LEFT, false);
    recomp_input_host_test_key(0x26u, SDL_SCANCODE_UP, false);
    recomp_input_host_test_key(0x27u, SDL_SCANCODE_RIGHT, false);
    recomp_input_host_test_key(0x28u, SDL_SCANCODE_DOWN, false);
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, false);
}

/* Port swaps, unmapped joysticks, custom gamecontrollerdb.txt, SOCD, deadzone, and pad_in_use. */
static int test_ports(void)
{
    RecompInputGamepad pad;
    char id[RECOMP_INPUT_PAD_ID_MAX];
    if (test_socd() != 0 || test_deadzone() != 0) return 1;
    clear_test_keys();
    recomp_input_host_test_set_focused(1);
    recomp_input_host_set_keyboard_port(0u);
    CHECK(layout_is("K---"));
    CHECK(recomp_input_host_step_port(0u, true) == 1u && layout_is("-K--"));
    CHECK(recomp_input_host_step_port(0u, false) == 0u && layout_is("K---"));
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) (void)recomp_input_host_sample(port, &pad);

    SDL_JoystickID stick_id, wheel_id, mapped_id, a_id, b_id;
    /* The joystick is attached first, but a gamepad discovered with it takes an earlier port. */
    SDL_Joystick *stick = attach_as("Stick", SDL_JOYSTICK_TYPE_ARCADE_STICK, 0x0001, 1u, &stick_id);
    SDL_Joystick *wheel = attach_as("Wheel", SDL_JOYSTICK_TYPE_WHEEL, 0x0002, 1u, &wheel_id);
    SDL_Joystick *a = attach_as("A pad", SDL_JOYSTICK_TYPE_GAMEPAD, 0x0003, 0u, &a_id);
    SDL_Joystick *mapped = attach_as("Mapped", SDL_JOYSTICK_TYPE_ARCADE_STICK, 0x0004, 1u, &mapped_id);
    CHECK(stick != NULL && wheel != NULL && a != NULL && mapped != NULL);
    CHECK(!SDL_IsGamepad(stick_id));

    /* A player's gamecontrollerdb.txt turns the mapped stick into a gamepad: button 5 is A. */
    char guid[33], line[256];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(mapped_id), guid, sizeof guid);
    snprintf(line, sizeof line, "%s,My Stick,a:b5,dpup:h0.1,platform:%s,\n", guid, SDL_GetPlatform());
    const char *db_path = "recomp_input_host_gamecontrollerdb_test.txt";
    FILE *db = fopen(db_path, "wb");
    CHECK(db != NULL);
    fputs(line, db);
    fclose(db);
    recomp_input_host_set_mapping_file(db_path);
    CHECK(recomp_input_host_sample(0u, &pad));
    remove(db_path);
    recomp_input_host_set_mapping_file(NULL);
    CHECK(layout_is("AMS-")); /* and the wheel takes no port */
    SDL_SetJoystickVirtualButton(mapped, 5, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    SDL_CloseJoystick(mapped);
    SDL_CloseJoystick(wheel);
    CHECK(SDL_DetachVirtualJoystick(mapped_id) && SDL_DetachVirtualJoystick(wheel_id));
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("A-S-"));

    /* The unmapped joystick: hat = D-pad, axes 0/1 = left stick, buttons in order, later axes ignored. */
    CHECK(recomp_input_host_pad_id(2u, id) && strcmp(id, "1209:0001") == 0);
    CHECK(!recomp_input_host_port_playstation_pad(2u));
    SDL_SetJoystickVirtualHat(stick, 0, SDL_HAT_LEFTUP);
    SDL_SetJoystickVirtualAxis(stick, 0, 20000);
    SDL_SetJoystickVirtualAxis(stick, 1, -30000);
    SDL_SetJoystickVirtualAxis(stick, 2, -32768);
    CHECK(recomp_input_host_sample(2u, &pad));
    CHECK(pad.buttons == 0x0005u && pad.thumb_lx == 20000 && pad.thumb_ly == 30000 && pad.thumb_rx == 0 && pad.thumb_ry == 0);
    SDL_SetJoystickVirtualHat(stick, 0, SDL_HAT_CENTERED);
    SDL_SetJoystickVirtualAxis(stick, 0, 0);
    SDL_SetJoystickVirtualAxis(stick, 1, 0);
    static const uint8_t analogs[8] = {RECOMP_INPUT_ANALOG_A, RECOMP_INPUT_ANALOG_B, RECOMP_INPUT_ANALOG_X, RECOMP_INPUT_ANALOG_Y,
        RECOMP_INPUT_ANALOG_WHITE, RECOMP_INPUT_ANALOG_BLACK, RECOMP_INPUT_ANALOG_LTRIG, RECOMP_INPUT_ANALOG_RTRIG};
    static const uint16_t digitals[4] = {0x0020u, 0x0010u, 0x0040u, 0x0080u};
    for (int button = 0; button < 12; ++button) {
        SDL_SetJoystickVirtualButton(stick, button, true);
        CHECK(recomp_input_host_sample(2u, &pad));
        const uint8_t want = (button == 6 || button == 7) ? 0xffu : 0x20u;
        for (int i = 0; i < 8; ++i) CHECK(pad.analog_buttons[analogs[i]] == (i == button ? want : 0u));
        CHECK(pad.buttons == (button >= 8 ? digitals[button - 8] : 0u));
        SDL_SetJoystickVirtualButton(stick, button, false);
    }

    /* Per-model rebinding isolates this stick model from shared pad bindings. */
    CHECK(recomp_input_host_pad_bind(RECOMP_INPUT_BIND_A, id, RECOMP_INPUT_PAD_SOURCE_RT));
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, id) == RECOMP_INPUT_PAD_SOURCE_RT);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, true) == RECOMP_INPUT_PAD_SOURCE_A);
    SDL_SetJoystickVirtualButton(stick, 7, true);
    CHECK(recomp_input_host_sample(2u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u);
    SDL_SetJoystickVirtualButton(stick, 7, false);
    recomp_input_host_pad_reset(id);
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, id) == RECOMP_INPUT_PAD_SOURCE_A);

    /* An encoder with no hat reports its lever as axes 0/1: D-pad and left stick. */
    SDL_JoystickID lever_id;
    SDL_Joystick *lever = attach_as("Lever", SDL_JOYSTICK_TYPE_UNKNOWN, 0x0005, 0u, &lever_id);
    CHECK(lever != NULL && recomp_input_host_sample(0u, &pad) && layout_is("ALS-"));
    SDL_SetJoystickVirtualAxis(lever, 0, 32767);
    SDL_SetJoystickVirtualAxis(lever, 1, 32767);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x000au && pad.thumb_lx == 32767 && pad.thumb_ly == -32767);
    SDL_CloseJoystick(lever);
    CHECK(SDL_DetachVirtualJoystick(lever_id));
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("A-S-"));
    SDL_CloseJoystick(stick);
    CHECK(SDL_DetachVirtualJoystick(stick_id));

    /* P1-P4 swaps: Right on P1 cycles B, Keyboard alone, None, A again. */
    SDL_Joystick *b = attach_as("B pad", SDL_JOYSTICK_TYPE_GAMEPAD, 0x0006, 0u, &b_id);
    CHECK(b != NULL && recomp_input_host_sample(0u, &pad) && layout_is("AB--"));
    CHECK(recomp_input_host_step_port(0u, true) == 0u && layout_is("BA--"));
    CHECK(recomp_input_host_step_port(0u, true) == 0u && layout_is("KAB-"));
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("-ABK"));
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("A-BK"));
    CHECK(recomp_input_host_step_port(0u, false) == 3u && layout_is("-ABK"));
    CHECK(recomp_input_host_step_port(0u, false) == 0u && layout_is("KAB-"));
    CHECK(recomp_input_host_step_port(1u, false) == 0u && layout_is("K-BA"));
    CHECK(recomp_input_host_step_port(1u, false) == 1u && layout_is("-KBA"));
    CHECK(recomp_input_host_step_port(1u, false) == 2u && layout_is("-BKA"));
    CHECK(recomp_input_host_step_port(0u, true) == 2u && layout_is("ABK-"));
    CHECK(recomp_input_host_step_port(0u, true) == 2u && layout_is("BAK-"));
    CHECK(recomp_input_host_step_port(1u, false) == 2u && layout_is("B-KA"));
    CHECK(recomp_input_host_step_port(1u, false) == 1u && layout_is("BK-A"));
    CHECK(recomp_input_host_step_port(RECOMP_INPUT_PORT_COUNT, true) == 1u && layout_is("BK-A"));

    /* The press that moved a pad stays silent on its new port until released. */
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) (void)recomp_input_host_sample(port, &pad);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0x0008u);
    CHECK(recomp_input_host_step_port(0u, false) == 1u && layout_is("AK-B"));
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0u && recomp_input_host_sample(3u, &pad) && pad.buttons == 0u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0x0008u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);

    /* A disconnected pad reclaims the port it left. */
    SDL_CloseJoystick(a);
    CHECK(SDL_DetachVirtualJoystick(a_id));
    SDL_CloseJoystick(b);
    CHECK(SDL_DetachVirtualJoystick(b_id));
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("-K--"));
    b = attach_as("B pad", SDL_JOYSTICK_TYPE_GAMEPAD, 0x0006, 0u, &b_id);
    CHECK(b != NULL && recomp_input_host_sample(0u, &pad) && layout_is("-K-B"));

    /* SOCD on samples: keys on P2, D-pad on P4, and key+pad merged on P4. */
    CHECK(recomp_input_host_sample(1u, &pad));
    recomp_input_host_test_key(0x25u, SDL_SCANCODE_LEFT, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x0004u);
    recomp_input_host_test_key(0x27u, SDL_SCANCODE_RIGHT, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0u); /* neutral by default */
    recomp_input_host_set_socd(RECOMP_INPUT_SOCD_LAST);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x0008u);
    recomp_input_host_set_socd(RECOMP_INPUT_SOCD_OFF);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x000cu);
    recomp_input_host_set_socd(RECOMP_INPUT_SOCD_UP);
    recomp_input_host_test_key(0x25u, SDL_SCANCODE_LEFT, false);
    recomp_input_host_test_key(0x27u, SDL_SCANCODE_RIGHT, false);
    CHECK(recomp_input_host_sample(3u, &pad));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0x0001u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
    recomp_input_host_set_keyboard_port(3u);
    recomp_input_host_test_key(0x26u, SDL_SCANCODE_UP, true);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0x0001u);
    recomp_input_host_set_socd(99u); /* unknown clamps to neutral */
    CHECK(recomp_input_host_socd() == RECOMP_INPUT_SOCD_NEUTRAL);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0u);
    clear_test_keys();

    /* Deadzone reaches both sticks of a sample. */
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_LEFTX, 6000);
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_RIGHTY, -6000);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.thumb_lx == 6000 && pad.thumb_ry == 6000);
    recomp_input_host_set_stick_deadzone(20u);
    CHECK(recomp_input_host_stick_deadzone() == 20u);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.thumb_lx == 0 && pad.thumb_ry == 0);
    recomp_input_host_set_stick_deadzone(0u);

    /* Moving a pad off the port it shares with the keyboard leaves the keyboard there. */
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("B--K"));

    /* Per-port pad_in_use tracks the local port's input source. */
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_LEFTX, 0);
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_RIGHTY, 0);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
    recomp_input_host_set_keyboard_port(1u);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_pad_in_use(0u) && !recomp_input_host_pad_in_use(1u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    recomp_input_host_test_key(0x5au, SDL_SCANCODE_Z, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_pad_in_use(0u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_pad_in_use(0u));
    recomp_input_host_set_keyboard_port(0u);
    CHECK(recomp_input_host_sample(0u, &pad) && !recomp_input_host_pad_in_use(0u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_pad_in_use(0u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    clear_test_keys();
    recomp_input_host_set_keyboard_port(3u);
    CHECK(layout_is("B--K"));

    /* With four pads no port is free for Keyboard or None, so stepping skips both. */
    SDL_JoystickID more_ids[3];
    SDL_Joystick *more[3];
    static const char *const names[3] = {"C pad", "D pad", "E pad"};
    for (int i = 0; i < 3; ++i)
        CHECK((more[i] = attach_as(names[i], SDL_JOYSTICK_TYPE_GAMEPAD, (uint16_t)(0x10 + i), 0u, &more_ids[i])) != NULL);
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("BCDE"));
    CHECK(recomp_input_host_step_port(0u, false) == 3u && layout_is("ECDB"));
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("BCDE"));
    for (int i = 0; i < 3; ++i) {
        SDL_CloseJoystick(more[i]);
        CHECK(SDL_DetachVirtualJoystick(more_ids[i]));
    }
    SDL_CloseJoystick(b);
    CHECK(SDL_DetachVirtualJoystick(b_id));
    recomp_input_host_set_keyboard_port(0u);
    recomp_input_host_test_set_focused(-1);
    puts("input host ports: ok");
    return 0;
}

int main(int argc, char **argv)
{
    disable_physical_pads();
    if (argc > 1)
        return strcmp(argv[1], "alt-enter") == 0 ? alt_enter() :
            strcmp(argv[1], "keyboard-menu") == 0 ? keyboard_menu() :
            strcmp(argv[1], "keyboard-json") == 0 ? keyboard_json() : keymap();
    CHECK(SDL_Init(SDL_INIT_GAMEPAD));

    RecompInputGamepad pad;
    /* No physical gamepad yet: prompt mode is keyboard. */
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(!recomp_input_host_pad_connected(0u));
    CHECK(recomp_input_host_prompt_mode() == RECOMP_INPUT_PROMPT_KEYBOARD);

    SDL_JoystickID first_id, second_id;
    SDL_Joystick *first = attach(0u, &first_id);
    CHECK(first != NULL);

    /* SDL discards the first jump of an axis that starts at an extreme (triggers). */
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_pad_connected(0u));
    char name[RECOMP_CONTROLLER_NAME_MAX + 1];
    CHECK(recomp_input_host_pad_name(0u, name) && strcmp(name, "First Pad") == 0);
    CHECK(!recomp_input_host_pad_name(1u, name) && name[0] == 0);
    CHECK(!recomp_input_host_pad_name(RECOMP_INPUT_PORT_COUNT, name) && name[0] == 0);
    CHECK(!recomp_input_host_port_playstation_pad(0u) &&
          recomp_input_host_port_pad_family(0u) == 0 && recomp_input_host_port_pad_family(1u) == 0);
    CHECK(!recomp_input_host_sample(1u, &pad));
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_NORTH, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_START, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
    SDL_SetJoystickVirtualAxis(first, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    SDL_SetJoystickVirtualAxis(first, SDL_GAMEPAD_AXIS_LEFTY, SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(first, SDL_GAMEPAD_AXIS_RIGHTX, 1000);

    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_prompt_mode() == RECOMP_INPUT_PROMPT_XBOX);
    CHECK(!recomp_input_host_playstation_pad());
    CHECK(pad.buttons == 0x0014u); /* START | DPAD_LEFT */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0x20u); /* a light press */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0x20u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0x20u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_RTRIG] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0u);
    CHECK(pad.thumb_ly == 32767); /* stick up is positive, as in XInput */
    CHECK(pad.thumb_rx == 1000);
    CHECK(pad.thumb_ry == 0);

    /* A second pad takes port 1 and gets its own input and rumble. It covers
       the mappings the first pad leaves unpressed. */
    SDL_Joystick *second = attach(1u, &second_id);
    CHECK(second != NULL);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_BACK, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    SDL_SetJoystickVirtualAxis(second, SDL_GAMEPAD_AXIS_LEFTX, -1000);
    SDL_SetJoystickVirtualAxis(second, SDL_GAMEPAD_AXIS_RIGHTY, 2000);
    CHECK(recomp_input_host_sample(1u, &pad));
    SDL_SetJoystickVirtualAxis(second, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x0060u); /* BACK | LEFT_THUMB */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0x20u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0x20u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0xffu);
    CHECK(pad.thumb_lx == -1000 && pad.thumb_ry == -2000);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_STICK, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x00a0u); /* BACK | RIGHT_THUMB */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0x20u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    recomp_input_host_set_vibration(1u, 0x1234u, 0x5678u);
    CHECK(rumbled[1] == 0x12345678u && rumbled[0] == 0u);
    recomp_input_host_stop_vibration();
    CHECK(rumbled[1] == 0u);

    /* With a combo hook set the stick clicks never reach the game; while the
       hook reports its combo held, the other buttons and the sticks do not
       either. Back stays the game's. */
    recomp_input_host_set_combo_hook(combo_on_left_thumb);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x0020u); /* BACK; RIGHT_THUMB withheld */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0x20u);
    CHECK(combo_seen == 0x00a0u);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x0020u); /* BACK only */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0u);
    CHECK(pad.thumb_lx == 0 && pad.thumb_ry == 0);
    CHECK(combo_seen == 0x00e1u);
    /* A capture hook still sees the stick clicks the combo hook withholds,
       and what it leaves is what the game gets. */
    recomp_input_host_set_capture_hook(capture_all);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(captured_clicks == 0x00c0u);
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    recomp_input_host_set_capture_hook(NULL);
    recomp_input_host_set_combo_hook(NULL);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_DPAD_UP, false);

    /* Removing port 0's pad leaves port 1 in place. */
    SDL_CloseJoystick(first);
    CHECK(SDL_DetachVirtualJoystick(first_id));
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x00a0u);
    CHECK(!recomp_input_host_pad_name(0u, name) && recomp_input_host_pad_name(1u, name) &&
          strcmp(name, "Second Pad") == 0);

    SDL_CloseJoystick(second);
    CHECK(SDL_DetachVirtualJoystick(second_id));
    CHECK(!recomp_input_host_sample(1u, &pad));
    puts("input host SDL mapping: ok");
    return test_ports();
}
