/* controls.cpp - the players' controls (controls.h): bindings, the settings file's [player1], [player2], ..., and
 * the controllers. The game's own answers (players, 3 or 6 buttons, the settings file's name): host_game.h.
 *
 * Every Genesis button takes two keys and two controller inputs. A controller input is one of SDL's
 * standard game controller layout (south face button = `a`, `dpup`, `-lefty`, `lefttrigger`, ...), so
 * one binding works on every controller SDL knows: Xbox, PlayStation 3/4/5, Switch Pro and Joy-Cons,
 * Stadia, 8BitDo and the many others in SDL's own list, plus any in a gamecontrollerdb.txt beside the
 * program (SDL_GAMECONTROLLERCONFIG works too). Face buttons are by position on every controller
 * (SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS=0), so the default layout is the same shape on a Switch
 * pad as on an Xbox one, and the launcher names each input as printed on the player's controller.
 * A joystick SDL doesn't know (a generic USB pad, an arcade stick) gets a mapping made here: its
 * buttons in order, its first hat as the D-pad, its first axes as the sticks; the launcher's
 * press-a-button binds whatever it has.
 *
 * The defaults are the original fixed mapping: keyboard (player 1) arrows, Z X C = A B C,
 * Enter = Start; every controller D-pad or left stick, X A B = A B C, Start. A 6-button game adds A S D = X Y Z,
 * Q = Mode and LB Y RB = X Y Z, Back = Mode. Besides the pad's buttons, each player has Rewind (hold; rewind.cpp): no pad bit,
 * any player's rewinds the game; by default Backspace (player 1's keys) and every controller's left
 * trigger. Controllers go to the players in plug-in order (an unplugged one frees its
 * player, the next one plugged in takes the first free player). A player can instead have one
 * particular controller (by its GUID: two of the same model take the pinned players in plug-in
 * order) or none.
 *
 * The settings file, a section per player not at the defaults:
 *   [player2]
 *   controller = auto | none | GUID      (controller_name = its name, for when it's unplugged)
 *   deadzone = 37                        (% of a stick's travel)
 *   a = key:J, pad:x                     (each button: up to 2 key: and 2 pad: inputs; empty = none)
 * A button missing from the section keeps its default.
 *   [controls]
 *   keyboard_with_pad = 1                (off by default: a key that comes with a controller's press counts too)
 */
#include "controls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

extern "C" {
#include "video/genesis_bus.h"
}

PlayerControls g_controls[CTL_PLAYERS];
bool g_keyboard_with_pad;

namespace {

const char *const k_names[CB_COUNT] = {"Up", "Down", "Left", "Right", "A", "B", "C", "Start",
#if HOST_SIX_BUTTONS
                                       "X", "Y", "Z", "Mode",
#endif
                                       "Rewind (hold)"};
const char *const k_keys[CB_COUNT] = {"up", "down", "left", "right", "a", "b", "c", "start",
#if HOST_SIX_BUTTONS
                                      "x", "y", "z", "mode",
#endif
                                      "rewind"};
const uint16_t k_bits[CB_COUNT] = {GPAD_UP, GPAD_DOWN, GPAD_LEFT, GPAD_RIGHT, GPAD_A, GPAD_B, GPAD_C, GPAD_START,
#if HOST_SIX_BUTTONS
                                   GPAD_X, GPAD_Y, GPAD_Z, GPAD_MODE,
#endif
                                   0 /* CB_REWIND: the host's, no pad bit */};

PadIn btn(SDL_GameControllerButton b) { PadIn i; i.kind = PadIn::BUTTON; i.code = (int8_t)b; return i; }
PadIn axis(SDL_GameControllerAxis a, int dir) { PadIn i; i.kind = PadIn::AXIS; i.code = (int8_t)a; i.dir = (int8_t)dir; return i; }

/* the keyboard layouts (KEYS_ARROWS is player 1's default) */
const SDL_Scancode k_arrows[CB_COUNT] = {SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
                                         SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_RETURN,
#if HOST_SIX_BUTTONS
                                         SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_Q,
#endif
                                         SDL_SCANCODE_BACKSPACE};
const SDL_Scancode k_wasd[CB_COUNT] = {SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_D,
                                       SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_SPACE,
#if HOST_SIX_BUTTONS
                                       SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_TAB,
#endif
                                       SDL_SCANCODE_UNKNOWN /* rewind: the arrows layout's Backspace is enough */};

std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::string lower(std::string s)
{
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

/* ---- the controllers ---------------------------------------------------------------------------- */

std::vector<SDL_GameController *> s_open;   /* every controller, in plug-in order */
SDL_GameController *s_slot[CTL_PLAYERS];      /* each player's */
std::vector<std::string> s_generic;           /* GUIDs of the mappings made here */
Sint16 s_rest[16][SDL_CONTROLLER_AXIS_MAX];   /* controls_capture_begin: s_open's axes at rest */
SDL_JoystickID s_rest_id[16];

SDL_JoystickID pad_id(SDL_GameController *c) { return SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c)); }

std::string pad_guid(SDL_GameController *c)
{
    char g[64];
    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(c)), g, sizeof g);
    return g;
}

std::string pad_name(SDL_GameController *c)
{
    const char *n = SDL_GameControllerName(c);
    return n && *n ? n : "Controller";
}

bool is_generic(const std::string &guid) { return std::find(s_generic.begin(), s_generic.end(), guid) != s_generic.end(); }

/* A joystick SDL has no mapping for: one made from what it has (buttons in order, the first hat, the
   first axes). Wheels, flight sticks and throttles are left alone, and anything with under 4 buttons or
   nothing to move with. true: it is a game controller now. */
bool generic_map(int index)
{
    SDL_JoystickType t = SDL_JoystickGetDeviceType(index);
    if (t == SDL_JOYSTICK_TYPE_WHEEL || t == SDL_JOYSTICK_TYPE_FLIGHT_STICK || t == SDL_JOYSTICK_TYPE_THROTTLE) return false;
    SDL_Joystick *j = SDL_JoystickOpen(index);
    if (!j) return false;
    int nb = SDL_JoystickNumButtons(j), na = SDL_JoystickNumAxes(j), nh = SDL_JoystickNumHats(j);
    char guid[64];
    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(j), guid, sizeof guid);
    std::string name = SDL_JoystickName(j) ? SDL_JoystickName(j) : "";
    SDL_JoystickClose(j);
    if (nb < 4 || (nh < 1 && na < 2)) return false;
    for (char &c : name)
        if (c == ',' || c < 0x20) c = ' ';
    if (trim(name).empty()) name = "Generic controller";
    /* the common DirectInput pad's order: 4 face buttons, L1 R1 L2 R2, Select Start, L3 R3 */
    static const char *const bn[] = {"a", "b", "x", "y", "leftshoulder", "rightshoulder", "lefttrigger", "righttrigger",
                                     "back", "start", "leftstick", "rightstick", "guide", "misc1", "paddle1", "paddle2",
                                     "paddle3", "paddle4", "touchpad"};
    static const char *const an[] = {"leftx", "lefty", "rightx", "righty"};
    std::string m = std::string(guid) + "," + name + ",";
    for (int i = 0; i < nb && i < (int)(sizeof bn / sizeof bn[0]); i++) m += std::string(bn[i]) + ":b" + std::to_string(i) + ",";
    if (nh > 0) m += "dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8,";
    for (int i = 0; i < na && i < 4; i++) m += std::string(an[i]) + ":a" + std::to_string(i) + ",";
    if (SDL_GameControllerAddMapping(m.c_str()) < 0 || !SDL_IsGameController(index)) {
        fprintf(stderr, "[native] controller %s: no mapping (%s)\n", name.c_str(), SDL_GetError());
        return false;
    }
    if (!is_generic(guid)) s_generic.push_back(guid);
    fprintf(stderr, "[native] %s: unknown to SDL, mapped as a generic controller (%d buttons, %d axes, %d hats)\n",
            name.c_str(), nb, na, nh);
    return true;
}

/* the player a controller goes to: one that asked for it by GUID, else the first free `auto` one */
int assign(SDL_GameController *c)
{
    std::string g = pad_guid(c);
    for (int p = 0; p < CTL_PLAYERS; p++)
        if (!s_slot[p] && g_controls[p].device == g) { s_slot[p] = c; return p; }
    for (int p = 0; p < CTL_PLAYERS; p++)
        if (!s_slot[p] && g_controls[p].device == "auto") { s_slot[p] = c; return p; }
    return -1;
}

int slot_of(SDL_GameController *c)
{
    for (int p = 0; p < CTL_PLAYERS; p++)
        if (s_slot[p] == c) return p;
    return -1;
}

#ifdef __ANDROID__
/* Android calls anything with a D-pad a joystick, and SDL gives one with a confirm key a controller's mapping:
   a TV's remote, a fingerprint sensor that takes swipes. No player's: it would hide the on-screen buttons too. */
bool is_pad(SDL_GameController *c)
{
    return SDL_GameControllerHasButton(c, SDL_CONTROLLER_BUTTON_A) &&
           (SDL_GameControllerHasButton(c, SDL_CONTROLLER_BUTTON_X) || SDL_GameControllerHasButton(c, SDL_CONTROLLER_BUTTON_Y) ||
            SDL_GameControllerHasAxis(c, SDL_CONTROLLER_AXIS_LEFTX));
}
#endif

/* SDL2 also sends SDL_CONTROLLERDEVICEADDED for the controllers present at SDL_Init, which the scan has
   opened already: opening one again gives the same handle, so a controller is taken only once (v1.0.0
   on Linux: one pad was players 1 and 2). */
std::string pad_add(int index)
{
    if (!SDL_IsGameController(index) && !generic_map(index)) return "";
    SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(index);
    for (SDL_GameController *c : s_open)
        if (pad_id(c) == id) return "";
    SDL_GameController *c = SDL_GameControllerOpen(index);
    if (!c) return "";
#ifdef __ANDROID__
    if (!is_pad(c)) {
        fprintf(stderr, "[native] %s (instance %d): not a game controller\n", pad_name(c).c_str(), (int)id);
        SDL_GameControllerClose(c);
        return "";
    }
#endif
    s_open.push_back(c);
    int p = assign(c);
    if (p >= 0) fprintf(stderr, "[native] controller %d: %s (instance %d)\n", p + 1, pad_name(c).c_str(), (int)id);
    else fprintf(stderr, "[native] controller %s (instance %d): no player wants it\n", pad_name(c).c_str(), (int)id);
    return p >= 0 ? "PLAYER " + std::to_string(p + 1) + ": " + pad_name(c) : "";
}

std::string pad_remove(SDL_JoystickID id)
{
    std::string msg;
    for (size_t i = 0; i < s_open.size(); i++) {
        SDL_GameController *c = s_open[i];
        if (pad_id(c) != id) continue;
        int p = slot_of(c);
        if (p >= 0) {
            s_slot[p] = nullptr;
            fprintf(stderr, "[native] controller %d removed (instance %d)\n", p + 1, (int)id);
            msg = "PLAYER " + std::to_string(p + 1) + ": CONTROLLER UNPLUGGED";
        }
        SDL_GameControllerClose(c);
        s_open.erase(s_open.begin() + (long)i);
        /* a fifth controller, waiting, takes the freed player (if it may) */
        if (p >= 0)
            for (SDL_GameController *o : s_open)
                if (slot_of(o) < 0 && assign(o) >= 0) {
                    msg = "PLAYER " + std::to_string(p + 1) + ": " + pad_name(o);
                    break;
                }
        break;
    }
    return msg;
}

enum Family { FAM_XBOX, FAM_PS, FAM_NINTENDO, FAM_GENERIC };

Family family(SDL_GameController *c)
{
    if (!c) return FAM_XBOX;
    if (is_generic(pad_guid(c))) return FAM_GENERIC;
    switch (SDL_GameControllerGetType(c)) {
    case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5: return FAM_PS;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return FAM_NINTENDO;
    default: return FAM_XBOX;
    }
}

/* the controller whose labels player p's inputs are shown with: theirs, else the first plugged in */
SDL_GameController *label_pad(int p)
{
    if (p >= 0 && p < CTL_PLAYERS && s_slot[p]) return s_slot[p];
    return s_open.empty() ? nullptr : s_open[0];
}

/* ---- keys a controller types -------------------------------------------------------------------- */

/* Steam's desktop layout types keys for a controller's buttons and D-pad (Enter, Esc, the arrows, or what the player
   set there) in every program it didn't start, while the controller itself is read here: one press acts twice, and a
   typed Esc quits. So a key that goes down within TYPED_AFTER polls of a controller's press belongs to that press
   until both are let go: no Genesis button, no Esc, nothing in the launcher. The key can also come first, so while a
   controller is in use a key waits TYPED_BEFORE polls; with none in use it acts at once.
   - There is no list of pairs: Steam lets a player change them.
   - A player's key is judged only while that player uses a controller. Player 1 on the keyboard beside player 2 on a
     controller keeps every key. Keys that are no player's (Esc) are judged against every controller.
   - F1-F12 are never judged: they are the game's own keys (quick saves, the picture), pressed in the middle of play,
     and Steam types none unless the player asked for that one.
   SDL's event filter holds the keys back, so every loop over its events is covered; SDL's own key state is changed
   before the filter runs, so key_on() reads through the keys held. Not on Android: no Steam there, and its keys come
   from another thread. */
enum { TYPED_AFTER = 4, TYPED_BEFORE = 3, TYPED_IN_USE = 60 * 60 };   /* polls, at most 100 a second counted */

struct HeldKey {
    enum { WAITING, TYPED, TAPPED } state;   /* TAPPED: it was let go while it waited, and is down for one poll */
    SDL_KeyboardEvent down;
    bool up;           /* let go since */
    int age;
    SDL_JoystickID pad;   /* TYPED: the press it belongs to */
    uint32_t inputs;
};
std::vector<HeldKey> s_held_keys;

struct PadWatch {
    SDL_JoystickID id;
    uint32_t down;      /* pad_inputs() at the last poll */
    long long at[32];   /* when each went down */
    long long used;     /* when any was last down */
};
std::vector<PadWatch> s_watch;
long long s_poll;       /* the polls counted */
Uint32 s_poll_ms, s_poll_counted_ms;
bool s_passing;         /* our own event goes through the filter */
bool s_test_keys[SDL_NUM_SCANCODES];

/* a controller's presses: its buttons, each half of a stick, the triggers */
uint32_t pad_inputs(SDL_GameController *c)
{
    static_assert(SDL_CONTROLLER_BUTTON_TOUCHPAD + 1 + 2 * 4 + 2 <= 32, "an input has no bit");
    uint32_t m = 0;
    for (int b = 0; b <= SDL_CONTROLLER_BUTTON_TOUCHPAD; b++)
        if (SDL_GameControllerGetButton(c, (SDL_GameControllerButton)b)) m |= 1u << b;
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
        const int v = SDL_GameControllerGetAxis(c, (SDL_GameControllerAxis)a);
        const int bit = SDL_CONTROLLER_BUTTON_TOUCHPAD + 1 + (a < 4 ? 2 * a + (v < 0) : 8 + a - 4);
        if (abs(v) > 13000) m |= 1u << bit;
    }
    return m;
}

void watch_pads(void)
{
    std::vector<PadWatch> now;
    for (SDL_GameController *c : s_open) {
        PadWatch w = {};
        w.id = pad_id(c);
        w.used = -TYPED_IN_USE - 1;
        for (long long &t : w.at) t = -TYPED_IN_USE - 1;
        for (const PadWatch &o : s_watch)
            if (o.id == w.id) w = o;
        const uint32_t down = pad_inputs(c);
        for (int i = 0; i < 32; i++)
            if (down & ~w.down & (1u << i)) w.at[i] = s_poll;
        if (down) w.used = s_poll;
        w.down = down;
        now.push_back(w);
    }
    s_watch.swap(now);
}

/* whether key sc is judged at all now: its player uses a controller (a key of no player's: anyone does) */
bool pad_in_use(int sc)
{
    for (int p = 0; p < CTL_PLAYERS; p++)
        for (int b = 0; b < CB_COUNT; b++)
            for (int s = 0; s < CTL_SLOTS; s++) {
                if (g_controls[p].key[b][s] != sc) continue;
                for (const PadWatch &w : s_watch)
                    if (s_slot[p] && w.id == pad_id(s_slot[p])) return s_poll - w.used <= TYPED_IN_USE;
                return false;
            }
    for (const PadWatch &w : s_watch)
        if (s_poll - w.used <= TYPED_IN_USE) return true;
    return false;
}

/* a press that key k goes with (any controller's: Steam types for them all) */
bool typed_by_pad(HeldKey &k)
{
    for (const PadWatch &w : s_watch) {
        uint32_t m = 0;
        for (int i = 0; i < 32; i++)
            if (s_poll - w.at[i] <= TYPED_AFTER) m |= 1u << i;
        if (!m) continue;
        k.pad = w.id;
        k.inputs = m;
        return true;
    }
    return false;
}

bool pad_still_down(const HeldKey &k)
{
    for (const PadWatch &w : s_watch)
        if (w.id == k.pad) return (w.down & k.inputs) != 0;
    return false;
}

int SDLCALL key_filter(void *, SDL_Event *e)
{
    if ((e->type != SDL_KEYDOWN && e->type != SDL_KEYUP) || s_passing) return 1;
    const bool down = e->type == SDL_KEYDOWN;
    const int sc = e->key.keysym.scancode;
    for (HeldKey &k : s_held_keys)
        if (k.down.keysym.scancode == sc) {
            if (!e->key.repeat) k.up = !down;
            return 0;
        }
    if (!down || e->key.repeat || sc <= 0 || g_keyboard_with_pad || s_open.empty()) return 1;
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return 1;
    if (SDL_GetTicks() - s_poll_ms > 500) return 1;   /* nobody polls: a key kept here would be lost */
    HeldKey k = {};
    k.state = HeldKey::WAITING;
    k.down = e->key;
    s_held_keys.push_back(k);
    return 0;
}

void send_key(const HeldKey &k, bool down)
{
    SDL_Event e;
    SDL_zero(e);
    e.key = k.down;
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    s_passing = true;
    SDL_PushEvent(&e);
    s_passing = false;
}

/* setting SDL's filter empties its queue: what is in it goes back */
void filter_on(void)
{
    SDL_EventFilter f = nullptr;
    void *u = nullptr;
    if (SDL_GetEventFilter(&f, &u) && f == key_filter) return;
    std::vector<SDL_Event> kept;
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) == 1) kept.push_back(e);
    SDL_SetEventFilter(key_filter, nullptr);
    if (!kept.empty()) SDL_PeepEvents(kept.data(), (int)kept.size(), SDL_ADDEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT);
}

/* a key held down, and not one of those kept back */
bool key_on(int sc)
{
    int n = 0;
    const Uint8 *k = SDL_GetKeyboardState(&n);
    if (sc <= 0 || sc >= n) return false;
    for (const HeldKey &h : s_held_keys)
        if (h.down.keysym.scancode == sc) return h.state == HeldKey::TAPPED;
    return (k && k[sc]) || s_test_keys[sc];
}

}   // namespace

const char *ctl_button_name(int b) { return k_names[b]; }
const char *ctl_button_key(int b) { return k_keys[b]; }
uint16_t ctl_button_bit(int b) { return k_bits[b]; }

/* ---- settings ----------------------------------------------------------------------------------- */

void controls_pad_defaults(int p)
{
    PlayerControls &c = g_controls[p];
    for (auto &row : c.pad)
        for (PadIn &i : row) i = PadIn();
    c.pad[CB_UP][0] = btn(SDL_CONTROLLER_BUTTON_DPAD_UP);       c.pad[CB_UP][1] = axis(SDL_CONTROLLER_AXIS_LEFTY, -1);
    c.pad[CB_DOWN][0] = btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN);   c.pad[CB_DOWN][1] = axis(SDL_CONTROLLER_AXIS_LEFTY, 1);
    c.pad[CB_LEFT][0] = btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT);   c.pad[CB_LEFT][1] = axis(SDL_CONTROLLER_AXIS_LEFTX, -1);
    c.pad[CB_RIGHT][0] = btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT); c.pad[CB_RIGHT][1] = axis(SDL_CONTROLLER_AXIS_LEFTX, 1);
    c.pad[CB_A][0] = btn(SDL_CONTROLLER_BUTTON_X);
    c.pad[CB_B][0] = btn(SDL_CONTROLLER_BUTTON_A);
    c.pad[CB_C][0] = btn(SDL_CONTROLLER_BUTTON_B);
    c.pad[CB_START][0] = btn(SDL_CONTROLLER_BUTTON_START);
#if HOST_SIX_BUTTONS
    c.pad[CB_X][0] = btn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
    c.pad[CB_Y][0] = btn(SDL_CONTROLLER_BUTTON_Y);
    c.pad[CB_Z][0] = btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    c.pad[CB_MODE][0] = btn(SDL_CONTROLLER_BUTTON_BACK);
#endif
    c.pad[CB_REWIND][0] = axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1);   /* the game uses neither trigger */
    c.deadzone = 37;
}

void controls_defaults(int p)
{
    PlayerControls &c = g_controls[p];
    c = PlayerControls();
    controls_pad_defaults(p);
    if (p == 0)
        for (int b = 0; b < CB_COUNT; b++) c.key[b][0] = k_arrows[b];
}

void controls_clear(int p)
{
    PlayerControls &c = g_controls[p];
    for (int b = 0; b < CB_COUNT; b++)
        for (int s = 0; s < CTL_SLOTS; s++) { c.key[b][s] = 0; c.pad[b][s] = PadIn(); }
}

bool controls_is_default(int p)
{
    PlayerControls now = g_controls[p];
    controls_defaults(p);
    PlayerControls def = g_controls[p];
    g_controls[p] = now;
    if (now.device != def.device || now.deadzone != def.deadzone) return false;
    for (int b = 0; b < CB_COUNT; b++)
        for (int s = 0; s < CTL_SLOTS; s++)
            if (now.key[b][s] != def.key[b][s] || now.pad[b][s] != def.pad[b][s]) return false;
    return true;
}

bool controls_reserved_key(int sc)
{
    return sc == SDL_SCANCODE_ESCAPE || sc == SDL_SCANCODE_F4 || sc == SDL_SCANCODE_F5 || sc == SDL_SCANCODE_F6 ||
           sc == SDL_SCANCODE_F7 || sc == SDL_SCANCODE_F8 || sc == SDL_SCANCODE_F9 || sc == SDL_SCANCODE_F10 ||
           sc == SDL_SCANCODE_F11 || sc == SDL_SCANCODE_F12;
}

std::string controls_key_label(int sc)
{
    if (sc <= 0) return "";
    if (sc == SDL_SCANCODE_RETURN) return "Enter";
    if (sc == SDL_SCANCODE_KP_ENTER) return "Keypad Enter";
    const char *n = SDL_GetScancodeName((SDL_Scancode)sc);
    if (!n || !*n) return "Key " + std::to_string(sc);
    return n;
}

/* the settings file's names: key:NAME (SDL's scancode name; #N where it has a comma or none), pad:NAME (SDL's
   mapping names; an axis signed: pad:-lefty, pad:+lefttrigger or pad:lefttrigger) */
static std::string key_text(int sc)
{
    const char *n = SDL_GetScancodeName((SDL_Scancode)sc);
    if (!n || !*n || strchr(n, ',')) return "key:#" + std::to_string(sc);
    return std::string("key:") + n;
}

static std::string pad_text(PadIn in)
{
    if (in.kind == PadIn::BUTTON) {
        const char *n = SDL_GameControllerGetStringForButton((SDL_GameControllerButton)in.code);
        return std::string("pad:") + (n ? n : "?");
    }
    const char *n = SDL_GameControllerGetStringForAxis((SDL_GameControllerAxis)in.code);
    bool trig = in.code == SDL_CONTROLLER_AXIS_TRIGGERLEFT || in.code == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
    return std::string("pad:") + (trig ? "" : in.dir < 0 ? "-" : "+") + (n ? n : "?");
}

std::string controls_ini_value(int p, int b)
{
    const PlayerControls &c = g_controls[p];
    std::string o;
    for (int s = 0; s < CTL_SLOTS; s++)
        if (c.key[b][s]) o += (o.empty() ? "" : ", ") + key_text(c.key[b][s]);
    for (int s = 0; s < CTL_SLOTS; s++)
        if (c.pad[b][s].kind) o += (o.empty() ? "" : ", ") + pad_text(c.pad[b][s]);
    return o;
}

static bool parse_one(const std::string &t, int *key, PadIn *pad)
{
    *key = 0;
    *pad = PadIn();
    std::string l = lower(t);
    if (l.compare(0, 4, "key:") == 0) {
        std::string n = trim(t.substr(4));
        if (!n.empty() && n[0] == '#') *key = atoi(n.c_str() + 1);
        else if (lower(n) == "enter") *key = SDL_SCANCODE_RETURN;
        else *key = SDL_GetScancodeFromName(n.c_str());
        return *key > 0 && *key < SDL_NUM_SCANCODES && !controls_reserved_key(*key);
    }
    if (l.compare(0, 4, "pad:") == 0) {
        std::string n = trim(l.substr(4));
        int dir = 1;
        if (!n.empty() && (n[0] == '-' || n[0] == '+')) { dir = n[0] == '-' ? -1 : 1; n.erase(0, 1); }
        SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(n.c_str());
        if (b != SDL_CONTROLLER_BUTTON_INVALID) { *pad = btn(b); return true; }
        SDL_GameControllerAxis a = SDL_GameControllerGetAxisFromString(n.c_str());
        if (a != SDL_CONTROLLER_AXIS_INVALID) {
            bool trig = a == SDL_CONTROLLER_AXIS_TRIGGERLEFT || a == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
            *pad = axis(a, trig ? 1 : dir);
            return true;
        }
    }
    return false;
}

/* "key:Up, pad:dpup, pad:-lefty": up to two of each kind (more are dropped); false if any part isn't one */
bool controls_parse(const std::string &text, int keys[CTL_SLOTS], PadIn pads[CTL_SLOTS])
{
    int nk = 0, np = 0;
    bool ok = true;
    for (int s = 0; s < CTL_SLOTS; s++) { keys[s] = 0; pads[s] = PadIn(); }
    for (size_t p = 0; p <= text.size(); ) {
        size_t c = text.find(',', p);
        if (c == std::string::npos) c = text.size();
        std::string part = trim(text.substr(p, c - p));
        p = c + 1;
        if (part.empty()) continue;
        int k;
        PadIn in;
        if (!parse_one(part, &k, &in)) { ok = false; continue; }
        if (k && nk < CTL_SLOTS) keys[nk++] = k;
        if (in.kind && np < CTL_SLOTS) pads[np++] = in;
    }
    return ok;
}

static bool s_loaded;
static void rewind_inputs_yield(void);

void controls_load(void)
{
    if (s_loaded) return;
    s_loaded = true;
    for (int p = 0; p < CTL_PLAYERS; p++) {
        controls_defaults(p);
        std::string sec = "player" + std::to_string(p + 1);
        const std::string none = "\x01";
        PlayerControls &c = g_controls[p];
        std::string d = options_ini_get(sec.c_str(), "controller", "auto");
        c.device = lower(d) == "none" ? "none" : lower(d) == "auto" || d.empty() ? "auto" : d;
        c.device_name = options_ini_get(sec.c_str(), "controller_name", "");
        int dz = atoi(options_ini_get(sec.c_str(), "deadzone", "37").c_str());
        c.deadzone = dz < 5 ? 5 : dz > 90 ? 90 : dz;
        for (int b = 0; b < CB_COUNT; b++) {
            std::string v = options_ini_get(sec.c_str(), k_keys[b], none);
            if (v == none) continue;
            if (!controls_parse(v, c.key[b], c.pad[b]))
                fprintf(stderr, "[native] " HOST_INI_NAME " [%s] %s = %s: some of it isn't a key or controller input\n", sec.c_str(),
                        k_keys[b], v.c_str());
        }
    }
    rewind_inputs_yield();
    g_keyboard_with_pad = atoi(options_ini_get("controls", "keyboard_with_pad", "0").c_str()) != 0;
}

/* a settings file from before Rewind had inputs may bind its defaults (Backspace, a left trigger) to a
   button: the input stays the button's, Rewind has none there */
static void rewind_inputs_yield(void)
{
    for (int p = 0; p < CTL_PLAYERS; p++)
        for (int s = 0; s < CTL_SLOTS; s++) {
            int &k = g_controls[p].key[CB_REWIND][s];
            for (int q = 0; q < CTL_PLAYERS && k; q++)
                for (int b = 0; b < CB_COUNT && k; b++)
                    for (int t = 0; t < CTL_SLOTS && k; t++)
                        if (b != CB_REWIND && g_controls[q].key[b][t] == k) k = 0;
            PadIn &in = g_controls[p].pad[CB_REWIND][s];
            for (int b = 0; b < CB_COUNT && in.kind; b++)
                for (int t = 0; t < CTL_SLOTS && in.kind; t++)
                    if (b != CB_REWIND && g_controls[p].pad[b][t] == in) in = PadIn();
        }
}

bool controls_save(void)
{
    bool ok = true;
    for (int p = 0; p < CTL_PLAYERS; p++) {
        std::string sec = "player" + std::to_string(p + 1);
        std::vector<std::pair<std::string, std::string>> kv;
        if (!controls_is_default(p)) {
            const PlayerControls &c = g_controls[p];
            kv.emplace_back("controller", c.device);
            if (c.device != "auto" && c.device != "none") kv.emplace_back("controller_name", c.device_name);
            kv.emplace_back("deadzone", std::to_string(c.deadzone));
            for (int b = 0; b < CB_COUNT; b++) kv.emplace_back(k_keys[b], controls_ini_value(p, b));
        }
        std::string comment = "player " + std::to_string(p + 1) + "'s controls (the launcher's Controls page writes this)";
        ok &= options_ini_write(sec.c_str(), kv, comment.c_str());
    }
    return ok;
}

int controls_keyboard_layout(int p)
{
    const PlayerControls &c = g_controls[p];
    bool any = false, arrows = true, wasd = true;
    for (int b = 0; b < CB_COUNT; b++) {
        any |= c.key[b][0] || c.key[b][1];
        arrows &= c.key[b][0] == k_arrows[b] && !c.key[b][1];
        wasd &= c.key[b][0] == k_wasd[b] && !c.key[b][1];
    }
    return !any ? KEYS_NONE : arrows ? KEYS_ARROWS : wasd ? KEYS_WASD : KEYS_CUSTOM;
}

std::string controls_keyboard_preset(int p, int preset)
{
    PlayerControls &c = g_controls[p];
    for (int b = 0; b < CB_COUNT; b++) c.key[b][0] = c.key[b][1] = 0;
    if (preset != KEYS_ARROWS && preset != KEYS_WASD) return "";
    const SDL_Scancode *k = preset == KEYS_ARROWS ? k_arrows : k_wasd;
    std::string notes;
    for (int b = 0; b < CB_COUNT; b++) {
        if (!k[b]) continue;   /* none in this layout */
        std::string n = controls_bind_key(p, b, 0, k[b]);
        if (!n.empty()) notes += (notes.empty() ? "" : " ") + n;
    }
    return notes;
}

/* ---- binding ------------------------------------------------------------------------------------ */

std::string controls_bind_key(int p, int b, int slot, int sc)
{
    if (controls_reserved_key(sc))
        return controls_key_label(sc) + " is the game's own key (Esc quits, F5-F7 save and load, F4 and F8-F11 "
                                        "change the picture, F12 saves it).";
    std::string note;
    for (int q = 0; q < CTL_PLAYERS; q++)
        for (int bb = 0; bb < CB_COUNT; bb++)
            for (int s = 0; s < CTL_SLOTS; s++) {
                if ((q == p && bb == b && s == slot) || g_controls[q].key[bb][s] != sc) continue;
                g_controls[q].key[bb][s] = 0;
                if (q == p && bb == b) continue;   /* the same button's other box */
                note = controls_key_label(sc) + " was player " + std::to_string(q + 1) + "'s " + k_names[bb] + ": moved here.";
            }
    g_controls[p].key[b][slot] = sc;
    return note;
}

std::string controls_bind_pad(int p, int b, int slot, PadIn in)
{
    std::string note;
    PlayerControls &c = g_controls[p];
    for (int bb = 0; bb < CB_COUNT; bb++)
        for (int s = 0; s < CTL_SLOTS; s++) {
            if ((bb == b && s == slot) || c.pad[bb][s] != in) continue;
            c.pad[bb][s] = PadIn();
            if (bb != b) note = controls_pad_label(in, p) + " was " + k_names[bb] + ": moved here.";
        }
    c.pad[b][slot] = in;
    return note;
}

/* ---- labels ------------------------------------------------------------------------------------- */

static std::string generic_label(SDL_GameController *c, PadIn in)
{
    SDL_GameControllerButtonBind bd = in.kind == PadIn::BUTTON
                                          ? SDL_GameControllerGetBindForButton(c, (SDL_GameControllerButton)in.code)
                                          : SDL_GameControllerGetBindForAxis(c, (SDL_GameControllerAxis)in.code);
    if (bd.bindType == SDL_CONTROLLER_BINDTYPE_BUTTON) return "Button " + std::to_string(bd.value.button + 1);
    if (bd.bindType == SDL_CONTROLLER_BINDTYPE_HAT) {
        int m = bd.value.hat.hat_mask;
        return m == 1 ? "D-pad up" : m == 2 ? "D-pad right" : m == 4 ? "D-pad down" : "D-pad left";
    }
    if (bd.bindType == SDL_CONTROLLER_BINDTYPE_AXIS) return "Axis " + std::to_string(bd.value.axis + 1) + (in.dir < 0 ? "-" : "+");
    return "";
}

std::string controls_pad_label(PadIn in, int p)
{
    if (!in.kind) return "";
    SDL_GameController *c = label_pad(p);
    Family f = family(c);
    if (f == FAM_GENERIC) {
        std::string g = generic_label(c, in);
        if (!g.empty()) return g;
        f = FAM_XBOX;
    }
    if (in.kind == PadIn::AXIS) {
        switch (in.code) {
        case SDL_CONTROLLER_AXIS_LEFTX: return in.dir < 0 ? "Left stick left" : "Left stick right";
        case SDL_CONTROLLER_AXIS_LEFTY: return in.dir < 0 ? "Left stick up" : "Left stick down";
        case SDL_CONTROLLER_AXIS_RIGHTX: return in.dir < 0 ? "Right stick left" : "Right stick right";
        case SDL_CONTROLLER_AXIS_RIGHTY: return in.dir < 0 ? "Right stick up" : "Right stick down";
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: return f == FAM_PS ? "L2" : f == FAM_NINTENDO ? "ZL" : "LT";
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: return f == FAM_PS ? "R2" : f == FAM_NINTENDO ? "ZR" : "RT";
        }
        return "Axis";
    }
    bool one = c && SDL_GameControllerGetType(c) == SDL_CONTROLLER_TYPE_XBOXONE;
    SDL_GameControllerType t = c ? SDL_GameControllerGetType(c) : SDL_CONTROLLER_TYPE_UNKNOWN;
    switch (in.code) {
    /* by position: south, east, west, north */
    case SDL_CONTROLLER_BUTTON_A: return f == FAM_PS ? "Cross" : f == FAM_NINTENDO ? "B" : "A";
    case SDL_CONTROLLER_BUTTON_B: return f == FAM_PS ? "Circle" : f == FAM_NINTENDO ? "A" : "B";
    case SDL_CONTROLLER_BUTTON_X: return f == FAM_PS ? "Square" : f == FAM_NINTENDO ? "Y" : "X";
    case SDL_CONTROLLER_BUTTON_Y: return f == FAM_PS ? "Triangle" : f == FAM_NINTENDO ? "X" : "Y";
    case SDL_CONTROLLER_BUTTON_BACK:
        return f == FAM_PS ? (t == SDL_CONTROLLER_TYPE_PS5 ? "Create" : t == SDL_CONTROLLER_TYPE_PS4 ? "Share" : "Select")
             : f == FAM_NINTENDO ? "Minus" : one ? "View" : "Back";
    case SDL_CONTROLLER_BUTTON_GUIDE: return f == FAM_PS ? "PS" : f == FAM_NINTENDO ? "Home" : "Guide";
    case SDL_CONTROLLER_BUTTON_START:
        return f == FAM_PS ? (t == SDL_CONTROLLER_TYPE_PS3 ? "Start" : "Options") : f == FAM_NINTENDO ? "Plus" : one ? "Menu" : "Start";
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return f == FAM_PS ? "L3" : "Left stick press";
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return f == FAM_PS ? "R3" : "Right stick press";
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return f == FAM_PS ? "L1" : f == FAM_NINTENDO ? "L" : "LB";
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return f == FAM_PS ? "R1" : f == FAM_NINTENDO ? "R" : "RB";
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return "D-pad up";
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "D-pad down";
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "D-pad left";
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "D-pad right";
    case SDL_CONTROLLER_BUTTON_MISC1: return f == FAM_PS ? "Mute" : f == FAM_NINTENDO ? "Capture" : "Share";
    case SDL_CONTROLLER_BUTTON_PADDLE1: return "Paddle 1";
    case SDL_CONTROLLER_BUTTON_PADDLE2: return "Paddle 2";
    case SDL_CONTROLLER_BUTTON_PADDLE3: return "Paddle 3";
    case SDL_CONTROLLER_BUTTON_PADDLE4: return "Paddle 4";
    case SDL_CONTROLLER_BUTTON_TOUCHPAD: return "Touchpad";
    }
    return "Button";
}

/* the first box of each button, side by side ("Z  X  C"); directions that are the arrow keys, the
   D-pad or one stick in full say so */
std::string controls_summary(int p, const int *buttons, int n, bool keyboard)
{
    const PlayerControls &c = g_controls[p];
    if (n == 4 && buttons[0] == CB_UP) {
        if (keyboard && c.key[CB_UP][0] == SDL_SCANCODE_UP && c.key[CB_DOWN][0] == SDL_SCANCODE_DOWN &&
            c.key[CB_LEFT][0] == SDL_SCANCODE_LEFT && c.key[CB_RIGHT][0] == SDL_SCANCODE_RIGHT) return "Arrow keys";
        if (!keyboard) {
            bool dpad = false, stick = false;
            for (int s = 0; s < CTL_SLOTS; s++) {
                dpad |= c.pad[CB_UP][s] == btn(SDL_CONTROLLER_BUTTON_DPAD_UP) && c.pad[CB_LEFT][s] == btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT);
                stick |= c.pad[CB_UP][s] == axis(SDL_CONTROLLER_AXIS_LEFTY, -1) && c.pad[CB_LEFT][s] == axis(SDL_CONTROLLER_AXIS_LEFTX, -1);
            }
            if (dpad || stick) return dpad && stick ? "D-pad or left stick" : dpad ? "D-pad" : "Left stick";
        }
    }
    std::string o;
    for (int i = 0; i < n; i++) {
        int b = buttons[i];
        std::string l = keyboard ? controls_key_label(c.key[b][0] ? c.key[b][0] : c.key[b][1])
                                 : controls_pad_label(c.pad[b][0].kind ? c.pad[b][0] : c.pad[b][1], p);
        o += (i ? "  " : "") + (l.empty() ? std::string("-") : l);
    }
    return o;
}

/* ---- the controllers ---------------------------------------------------------------------------- */

void controls_sdl_hints(void)
{
    /* face buttons by position on every controller (Nintendo's labels are swapped: the launcher names
       them as printed) */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
}

void controls_devices_init(void)
{
    controls_load();
    std::string db = options_exe_dir() + "/gamecontrollerdb.txt";
    if (FILE *f = fopen(db.c_str(), "rb")) {
        fclose(f);
        int n = SDL_GameControllerAddMappingsFromFile(db.c_str());
        fprintf(stderr, "[native] gamecontrollerdb.txt: %d mappings%s%s\n", n < 0 ? 0 : n, n < 0 ? ", " : "", n < 0 ? SDL_GetError() : "");
    }
    for (int i = 0; i < SDL_NumJoysticks(); i++) pad_add(i);
}

void controls_devices_close(void)
{
    for (SDL_GameController *c : s_open) SDL_GameControllerClose(c);
    s_open.clear();
    for (auto &s : s_slot) s = nullptr;
}

std::string controls_event(const SDL_Event &e)
{
    /* a joystick SDL doesn't know as a controller comes as a joystick only: mapped, it's one */
    if (e.type == SDL_JOYDEVICEADDED && !SDL_IsGameController(e.jdevice.which)) return pad_add(e.jdevice.which);
    if (e.type == SDL_CONTROLLERDEVICEADDED) return pad_add(e.cdevice.which);
    if (e.type == SDL_CONTROLLERDEVICEREMOVED) return pad_remove(e.cdevice.which);
    if (e.type == SDL_JOYDEVICEREMOVED) return pad_remove(e.jdevice.which);   /* (a no-op when the above did it) */
    return "";
}

void controls_reassign(void)
{
    for (auto &s : s_slot) s = nullptr;
    for (SDL_GameController *c : s_open) assign(c);
}

void controls_poll(void)
{
#ifndef __ANDROID__
    SDL_PumpEvents();
    const Uint32 now = SDL_GetTicks();
    s_poll_ms = now;
    if (g_keyboard_with_pad) { s_held_keys.clear(); return; }
    filter_on();
    const bool counted = now - s_poll_counted_ms >= 10;   /* a 240 Hz launcher's four polls are not a press apart */
    if (counted) { s_poll++; s_poll_counted_ms = now; }
    watch_pads();
    for (size_t i = 0; i < s_held_keys.size(); ) {
        HeldKey &k = s_held_keys[i];
        const int sc = k.down.keysym.scancode;
        bool done = false;
        if (k.state == HeldKey::TAPPED) {
            send_key(k, false);
            done = k.up;
            k.state = HeldKey::WAITING;   /* pressed again meanwhile */
            k.age = 0;
        } else if (k.state == HeldKey::TYPED) {
            done = k.up && !pad_still_down(k);
        } else if (pad_in_use(sc) && typed_by_pad(k)) {
            k.state = HeldKey::TYPED;
            static bool said;
            if (!said) fprintf(stderr, "[native] key %s came with a controller's button (Steam's desktop layout types them): left to "
                                       "the button, as any such key ([controls] keyboard_with_pad = 1 in " HOST_INI_NAME " plays both)\n",
                               controls_key_label(sc).c_str());
            said = true;
        } else if (k.age >= TYPED_BEFORE || !pad_in_use(sc)) {
            send_key(k, true);
            done = !k.up;
            k.state = HeldKey::TAPPED;
        } else if (counted) {
            k.age++;
        }
        if (done) s_held_keys.erase(s_held_keys.begin() + (long)i);
        else i++;
    }
#endif
}

void controls_test_key(int sc, bool down)
{
    s_test_keys[sc] = down;
    SDL_Event e;
    SDL_zero(e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.scancode = (SDL_Scancode)sc;
    e.key.keysym.sym = SDL_GetKeyFromScancode((SDL_Scancode)sc);
    SDL_PushEvent(&e);
}

uint16_t controls_mask(int p)
{
    if (p < 0 || p >= CTL_PLAYERS) return 0;
    const PlayerControls &c = g_controls[p];
    SDL_GameController *pad = s_slot[p];
    int dead = c.deadzone * 32767 / 100;
    uint16_t m = 0;
    for (int b = 0; b < CB_COUNT; b++) {
        bool on = false;
        for (int s = 0; s < CTL_SLOTS && !on; s++) {
            on = key_on(c.key[b][s]);
            const PadIn &in = c.pad[b][s];
            if (!on && pad && in.kind == PadIn::BUTTON) on = SDL_GameControllerGetButton(pad, (SDL_GameControllerButton)in.code) != 0;
            if (!on && pad && in.kind == PadIn::AXIS) on = SDL_GameControllerGetAxis(pad, (SDL_GameControllerAxis)in.code) * in.dir > dead;
        }
        if (on) m |= k_bits[b];
    }
    return m;
}

SDL_GameController *controls_player_pad(int p) { return p >= 0 && p < CTL_PLAYERS ? s_slot[p] : nullptr; }

/* player p's Rewind input is held (rewind.cpp: no pad bit, the host's) */
bool controls_rewind_held_by(int p)
{
    if (p < 0 || p >= CTL_PLAYERS) return false;
    const PlayerControls &c = g_controls[p];
    SDL_GameController *pad = s_slot[p];
    int dead = c.deadzone * 32767 / 100;
    for (int s = 0; s < CTL_SLOTS; s++) {
        if (key_on(c.key[CB_REWIND][s])) return true;
        const PadIn &in = c.pad[CB_REWIND][s];
        if (pad && in.kind == PadIn::BUTTON && SDL_GameControllerGetButton(pad, (SDL_GameControllerButton)in.code)) return true;
        if (pad && in.kind == PadIn::AXIS && SDL_GameControllerGetAxis(pad, (SDL_GameControllerAxis)in.code) * in.dir > dead) return true;
    }
    return false;
}

/* any player's (the whole game goes back, whoever holds it) */
bool controls_rewind_held(void)
{
    for (int p = 0; p < CTL_PLAYERS; p++)
        if (controls_rewind_held_by(p)) return true;
    return false;
}

bool controls_any_pad_held(void)
{
    for (SDL_GameController *c : s_open) {
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++)
            if (SDL_GameControllerGetButton(c, (SDL_GameControllerButton)b)) return true;
        for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++)
            if (abs(SDL_GameControllerGetAxis(c, (SDL_GameControllerAxis)a)) > 12000) return true;
    }
    return false;
}

std::vector<CtlDevice> controls_devices(void)
{
    std::vector<CtlDevice> v;
    for (SDL_GameController *c : s_open) v.push_back({pad_guid(c), pad_name(c), (int)pad_id(c), slot_of(c), is_generic(pad_guid(c))});
    return v;
}

std::string controls_device_label(int p)
{
    if (s_slot[p]) return pad_name(s_slot[p]);
    return "none connected";
}

void controls_capture_begin(void)
{
    for (size_t i = 0; i < s_open.size() && i < 16; i++) {
        s_rest_id[i] = pad_id(s_open[i]);
        for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) s_rest[i][a] = SDL_GameControllerGetAxis(s_open[i], (SDL_GameControllerAxis)a);
    }
}

/* the next button pressed, or a stick or trigger moved over half way from where it rested */
bool controls_capture_pad(const SDL_Event &e, PadIn *in)
{
    if (e.type == SDL_CONTROLLERBUTTONDOWN) {
        if (e.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE) return false;   /* the system's (Steam, Game Bar) */
        /* past SDL2's own buttons: an SDL3 underneath (sdl2-compat) has more, and a Steam Controller's or Deck's touch
           sensors are among them (misc3 to misc6): holding the controller would be the press */
        if (e.cbutton.button > SDL_CONTROLLER_BUTTON_TOUCHPAD) return false;
        *in = btn((SDL_GameControllerButton)e.cbutton.button);
        return true;
    }
    if (e.type != SDL_CONTROLLERAXISMOTION) return false;
    int v = e.caxis.value, rest = 0;
    for (size_t i = 0; i < s_open.size() && i < 16; i++)
        if (s_rest_id[i] == e.caxis.which) rest = s_rest[i][e.caxis.axis];
    if (abs(v) < 16000 || abs(v - rest) < 16000) return false;
    *in = axis((SDL_GameControllerAxis)e.caxis.axis, v < 0 ? -1 : 1);
    return true;
}

/* ---- the self-test (<prefix>PAD_SELFTEST, with host_sdl.cpp's slots) ------------------------------ */

/* controls_poll's rule, on players 1 and 2's (virtual) controllers: X is player 1's B key and the controller's west
   button their A, so a key that acts shows. Every poll is counted (SDL_Delay); seen: every poll's pads and the key's events. */
static int typed_selftest(void)
{
#ifdef __ANDROID__
    return 0;
#else
    int bad = 0;
    auto check = [&](const std::string &what, bool ok) {
        bad += !ok;
        fprintf(stderr, "[native] controls selftest: %s %s\n", what.c_str(), ok ? "ok" : "WRONG");
    };
    const bool keep = g_keyboard_with_pad;
    g_keyboard_with_pad = false;
    SDL_Joystick *j1 = s_slot[0] ? SDL_GameControllerGetJoystick(s_slot[0]) : nullptr;
    check("keys a controller types: a controller to press", j1 != nullptr);
    if (!j1) return bad;
    struct Seen { uint16_t pads; int on, downs, ups, first; } seen;
    int watched = SDL_SCANCODE_X, polls = 0, player = 0;
    auto poll = [&](int n) {
        for (; n > 0; n--) {
            SDL_Delay(11);
            controls_poll();
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) { controls_event(e); continue; }
                if (e.key.keysym.scancode != watched) continue;
                (e.type == SDL_KEYDOWN ? seen.downs : seen.ups)++;
                if (e.type == SDL_KEYDOWN && seen.first < 0) seen.first = polls;
            }
            const uint16_t m = controls_mask(player);
            seen.pads |= m;
            seen.on += (m & GPAD_B) != 0;
            polls++;
        }
    };
    auto button = [&](bool down) { SDL_JoystickSetVirtualButton(j1, SDL_CONTROLLER_BUTTON_X, down); };
    auto start = [&](int key) { watched = key; player = 0; poll(8); seen = {0, 0, 0, 0, -1}; polls = 0; };   /* the last press is past */
    auto line = [&](const char *what) {
        char s[200];
        snprintf(s, sizeof s, "%s (pads %04x, key %d down %d up)", what, seen.pads, seen.downs, seen.ups);
        return std::string(s);
    };
    /* the button, then the key D polls later (D < 0: the key first) */
    auto pair = [&](int d, int key) {
        start(key);
        if (d < 0) { controls_test_key(key, true); poll(-d); }
        button(true);
        if (d > 0) poll(d);
        if (d >= 0) controls_test_key(key, true);
        poll(6);
        button(false);
        controls_test_key(key, false);
        poll(3);
    };
    for (int d = 0; d <= TYPED_AFTER; d++) {
        pair(d, SDL_SCANCODE_X);
        check(line(("a key " + std::to_string(d) + " polls after the button: the button alone").c_str()),
              seen.pads == GPAD_A && !seen.downs && !seen.ups);
    }
    for (int d = 1; d <= TYPED_BEFORE; d++) {
        pair(-d, SDL_SCANCODE_X);
        check(line(("a key " + std::to_string(d) + " polls before it: the button alone").c_str()), seen.pads == GPAD_A && !seen.downs && !seen.ups);
    }
    pair(0, SDL_SCANCODE_ESCAPE);
    check(line("Esc with the button: no Esc"), seen.pads == GPAD_A && !seen.downs && !seen.ups);
    pair(0, SDL_SCANCODE_F5);
    check(line("F5 with the button: F5"), seen.pads == GPAD_A && seen.downs == 1 && seen.ups == 1);
    pair(TYPED_AFTER + 2, SDL_SCANCODE_X);
    check(line("a key well after the button: both"), seen.pads == (GPAD_A | GPAD_B) && seen.downs == 1 && seen.ups == 1);
    /* until both are let go */
    start(SDL_SCANCODE_X);
    button(true);
    controls_test_key(SDL_SCANCODE_X, true);
    poll(8);
    controls_test_key(SDL_SCANCODE_X, false);
    poll(8);
    controls_test_key(SDL_SCANCODE_X, true);
    poll(8);
    button(false);
    poll(8);
    check(line("typed again while the button is held: the button alone"), seen.pads == GPAD_A && !seen.downs && !seen.ups);
    controls_test_key(SDL_SCANCODE_X, false);
    poll(2);
    controls_test_key(SDL_SCANCODE_X, true);
    poll(6);
    controls_test_key(SDL_SCANCODE_X, false);
    poll(2);
    check(line("both let go, then the key: it acts"), seen.pads == (GPAD_A | GPAD_B) && seen.downs == 1 && seen.ups == 1);
    /* no press near it */
    start(SDL_SCANCODE_X);
    controls_test_key(SDL_SCANCODE_X, true);
    poll(6);
    controls_test_key(SDL_SCANCODE_X, false);
    poll(2);
    check(line("a key alone, a controller in use: it acts, 3 polls later"), seen.pads == GPAD_B && seen.downs == 1 && seen.ups == 1 && seen.first == TYPED_BEFORE);
    start(SDL_SCANCODE_X);
    controls_test_key(SDL_SCANCODE_X, true);
    controls_test_key(SDL_SCANCODE_X, false);
    poll(8);
    check(line("a tap between two polls: one press"), seen.pads == GPAD_B && seen.on == 1 && seen.downs == 1 && seen.ups == 1);
    start(SDL_SCANCODE_X);
    s_poll += TYPED_IN_USE + 1;   /* a minute goes by */
    controls_test_key(SDL_SCANCODE_X, true);
    poll(2);
    controls_test_key(SDL_SCANCODE_X, false);
    poll(2);
    check(line("a key alone, no controller in use: it acts at once"), seen.pads == GPAD_B && seen.first == 0);
#if HOST_PLAYERS > 1
    /* player 2 on the keyboard beside player 1's controller: every key is theirs */
    controls_keyboard_preset(1, KEYS_WASD);
    start(SDL_SCANCODE_K);
    s_poll += TYPED_IN_USE + 1;
    player = 1;
    button(true);
    controls_test_key(SDL_SCANCODE_K, true);
    poll(2);
    button(false);
    controls_test_key(SDL_SCANCODE_K, false);
    poll(2);
    check(line("player 2's key with player 1's button: it acts at once"), seen.pads == GPAD_B && seen.downs == 1 && seen.first == 0);
    controls_defaults(0);
    controls_defaults(1);
#endif
    /* the rule off: what happened before it */
    g_keyboard_with_pad = true;
    for (int d = 0; d <= TYPED_AFTER; d++) {
        pair(d, SDL_SCANCODE_X);
        check(line(("the rule off, " + std::to_string(d) + " polls after: both act").c_str()),
              seen.pads == (GPAD_A | GPAD_B) && seen.downs == 1 && seen.ups == 1);
    }
    g_keyboard_with_pad = keep;
    /* press-a-button: no button SDL2 has no name for */
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_CONTROLLERBUTTONDOWN;
    PadIn in;
    bool none = true;
    for (int b = SDL_CONTROLLER_BUTTON_TOUCHPAD + 1; b < 32; b++) { e.cbutton.button = (Uint8)b; none &= !controls_capture_pad(e, &in); }
    e.cbutton.button = SDL_CONTROLLER_BUTTON_TOUCHPAD;
    check("touch sensors are not presses to bind, the touchpad's click is", none && controls_capture_pad(e, &in));
    return bad;
#endif
}

int controls_selftest(void)
{
    int bad = 0;
    auto check = [&](const char *what, bool ok) {
        bad += !ok;
        fprintf(stderr, "[native] controls selftest: %s %s\n", what, ok ? "ok" : "WRONG");
    };
    PlayerControls keep[CTL_PLAYERS];
    for (int p = 0; p < CTL_PLAYERS; p++) keep[p] = g_controls[p];
    for (int p = 0; p < CTL_PLAYERS; p++) controls_defaults(p);
    check("player 1's defaults are the arrows layout", controls_keyboard_layout(0) == KEYS_ARROWS && controls_is_default(0));
    check("player 2 has no keys by default", controls_keyboard_layout(1) == KEYS_NONE);
    check("defaults' text", controls_ini_value(0, CB_UP) == "key:Up, pad:dpup, pad:-lefty" &&
                                controls_ini_value(0, CB_START) == "key:Return, pad:start" && controls_ini_value(1, CB_A) == "pad:x");
    /* every default reads back as itself */
    bool round = true;
    for (int p = 0; p < 2; p++)
        for (int b = 0; b < CB_COUNT; b++) {
            int k[CTL_SLOTS];
            PadIn pd[CTL_SLOTS];
            round &= controls_parse(controls_ini_value(p, b), k, pd);
            for (int s = 0; s < CTL_SLOTS; s++) round &= k[s] == g_controls[p].key[b][s] && pd[s] == g_controls[p].pad[b][s];
        }
    check("the text reads back", round);
    int k[CTL_SLOTS];
    PadIn pd[CTL_SLOTS];
    check("odd names parse", controls_parse("key:Left Shift, key:#54, pad:+lefttrigger, PAD:-RightX", k, pd) &&
                                 k[0] == SDL_SCANCODE_LSHIFT && k[1] == 54 && pd[0] == axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1) &&
                                 pd[1] == axis(SDL_CONTROLLER_AXIS_RIGHTX, -1));
    check("the comma key is written by number", key_text(SDL_SCANCODE_COMMA) == "key:#54");
    check("bad parts are refused", !controls_parse("key:Nope, pad:a", k, pd) && pd[0] == btn(SDL_CONTROLLER_BUTTON_A) &&
                                       !controls_parse("key:Escape", k, pd) && !k[0]);
    /* binding moves a key from wherever it was */
    std::string note = controls_bind_key(1, CB_START, 0, SDL_SCANCODE_Z);
    check("a key bound twice moves", g_controls[1].key[CB_START][0] == SDL_SCANCODE_Z && g_controls[0].key[CB_A][0] == 0 &&
                                         note == "Z was player 1's A: moved here.");
    check("Esc can't be bound", !controls_bind_key(0, CB_A, 0, SDL_SCANCODE_ESCAPE).empty() && g_controls[0].key[CB_A][0] == 0);
    note = controls_bind_pad(0, CB_A, 1, btn(SDL_CONTROLLER_BUTTON_A));
    check("a controller input moves within a player", g_controls[0].pad[CB_A][1] == btn(SDL_CONTROLLER_BUTTON_A) &&
                                                          !g_controls[0].pad[CB_B][0].kind && g_controls[1].pad[CB_B][0].kind);
    controls_bind_key(0, CB_C, 1, SDL_SCANCODE_J);
    controls_keyboard_preset(1, KEYS_WASD);
    check("WASD for player 2 takes J from player 1", controls_keyboard_layout(1) == KEYS_WASD && !g_controls[0].key[CB_C][1] &&
                                                         g_controls[0].key[CB_UP][0] == SDL_SCANCODE_UP);
#if HOST_SIX_BUTTONS
    check("... and A S D", !g_controls[0].key[CB_X][0] && !g_controls[0].key[CB_Y][0] && !g_controls[0].key[CB_Z][0]);
#endif
    controls_defaults(1);
    check("not default after a change", !controls_is_default(0) && controls_is_default(1));
    /* Rewind (rewind.cpp): Backspace and the left trigger, no pad bit; F5-F7 are the game's own; an
       old settings file's Backspace or left trigger on a button keeps it there */
    for (int p = 0; p < CTL_PLAYERS; p++) controls_defaults(p);
    check("Rewind's defaults", controls_ini_value(0, CB_REWIND) == "key:Backspace, pad:lefttrigger" &&
                                   controls_ini_value(1, CB_REWIND) == "pad:lefttrigger" && !ctl_button_bit(CB_REWIND));
    check("F12 can't be bound", !controls_bind_key(0, CB_A, 0, SDL_SCANCODE_F12).empty() &&
                                    g_controls[0].key[CB_A][0] == SDL_SCANCODE_Z && !controls_parse("key:F12", k, pd));
    check("F5-F7 can't be bound", !controls_bind_key(0, CB_A, 0, SDL_SCANCODE_F5).empty() &&
                                      !controls_bind_key(0, CB_A, 0, SDL_SCANCODE_F7).empty() &&
                                      g_controls[0].key[CB_A][0] == SDL_SCANCODE_Z && !controls_parse("key:F6", k, pd));
    g_controls[0].key[CB_START][1] = SDL_SCANCODE_BACKSPACE;   /* as controls_load reads an old [player1] */
    g_controls[1].pad[CB_C][1] = axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1);
    rewind_inputs_yield();
    check("an old Backspace or left trigger on a button keeps it",
          g_controls[0].key[CB_START][1] == SDL_SCANCODE_BACKSPACE && !g_controls[0].key[CB_REWIND][0] &&
              g_controls[0].pad[CB_REWIND][0] == axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 1) &&
              !g_controls[1].pad[CB_REWIND][0].kind);
    for (int p = 0; p < CTL_PLAYERS; p++) controls_defaults(p);
    bad += typed_selftest();
    for (int p = 0; p < CTL_PLAYERS; p++) g_controls[p] = keep[p];
    return bad;
}
