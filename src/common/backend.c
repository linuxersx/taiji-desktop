// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend.h"
#include "util.h"
#include "taiji_mum.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ── LVGL display plumbing ─────────────────────────────────────────────────── */

static uint32_t tick_cb(void)
{
    return SDL_GetTicks();
}

static int g_refresh_detected = 60;
static int g_refresh_limit;
static int g_refresh_effective = 60;
static bool g_renderer_vsync;

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    Backend *b = lv_display_get_user_data(disp);
    (void)px_map;
    if (getenv("TAJI_DRAW_DEBUG")) {
        fprintf(stderr, "[draw] %d,%d %dx%d\n", area->x1, area->y1,
                area->x2 - area->x1 + 1, area->y2 - area->y1 + 1);
    }
    if (b && area && b->width > 0 && b->height > 0) {
        int x1 = area->x1, y1 = area->y1, x2 = area->x2, y2 = area->y2;
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        if (x2 > b->width - 1) x2 = b->width - 1;
        if (y2 > b->height - 1) y2 = b->height - 1;
        if (x2 >= x1 && y2 >= y1) {
            if (!b->overlay_dirty) {
                b->dirty_x1 = x1;
                b->dirty_y1 = y1;
                b->dirty_x2 = x2;
                b->dirty_y2 = y2;
            } else {
                if (x1 < b->dirty_x1) b->dirty_x1 = x1;
                if (y1 < b->dirty_y1) b->dirty_y1 = y1;
                if (x2 > b->dirty_x2) b->dirty_x2 = x2;
                if (y2 > b->dirty_y2) b->dirty_y2 = y2;
            }
            b->overlay_dirty = true;
        }
    }
    b->needs_present = true;
    lv_display_flush_ready(disp);
}

static void backend_output_size(Backend *b, int *w, int *h)
{
    int ow = 0, oh = 0;
    if (!b || !b->window) {
        if (w) *w = 0;
        if (h) *h = 0;
        return;
    }
    int ww = 0, wh = 0;
    SDL_GetWindowSize(b->window, &ww, &wh);
    int raw_w = ww, raw_h = wh;
    if (SDL_GetWindowFlags(b->window) & SDL_WINDOW_OPENGL)
        SDL_GL_GetDrawableSize(b->window, &raw_w, &raw_h);
    const char *no_hidpi = getenv("TAIJI_NO_HIDPI");

    /* Small handheld windows keep the old 1x layout.  Without this guard a
     * 640x360 Wayland window on a 1280x720 panel would suddenly use the
     * 720p design and every element would look much smaller. */
    bool use_hidpi = !(no_hidpi && *no_hidpi);
    if (use_hidpi && (ww < 1200 || wh < 700)) use_hidpi = false;
    if (use_hidpi && (raw_w > 3000 || raw_h > 2000)) use_hidpi = false;
    /* Only integer 2x-class scaling benefits from the denser native layout.
     * Fractional compositor scales keep the old 1x layout to avoid shrinking
     * the UI on handhelds. */
    if (use_hidpi && ww > 0 && raw_w > 0) {
        float ratio = (float)raw_w / (float)ww;
        if (ratio < 1.90f) use_hidpi = false;
    }

    if (use_hidpi && raw_w > 0 && raw_h > 0) {
        ow = raw_w;
        oh = raw_h;
    } else {
        ow = ww;
        oh = wh;
    }
    if (w) *w = ow;
    if (h) *h = oh;
}

void backend_logical_to_window(Backend *b, int *x, int *y)
{
    if (!b || !b->window || !x || !y) return;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(b->window, &ww, &wh);
    if (ww > 0 && wh > 0 && b->width > 0 && b->height > 0) {
        *x = (int)((float)*x * (float)ww / (float)b->width);
        *y = (int)((float)*y * (float)wh / (float)b->height);
    }
}

static void pointer_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    Backend *b = lv_indev_get_user_data(indev);
    data->point.x = b->mouse_x;
    data->point.y = b->mouse_y;
    if (b->mouse_pressed) {
        data->state = LV_INDEV_STATE_PRESSED;
        b->mouse_pressed = false;
    } else if (b->mouse_released) {
        data->state = LV_INDEV_STATE_RELEASED;
        b->mouse_released = false;
    } else {
        data->state = b->mouse_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    }
}

/* ── Gamepad mapping ───────────────────────────────────────────────────────── */

typedef struct {
    bool swap_ab;
    bool swap_xy;
    bool swap_ps;
    bool custom;
    int confirm_btn;
    int cancel_btn;
    int menu1_btn;
    int menu2_btn;
    bool capture;
    int captured_btn;
} PadMap;

static PadMap g_map = {
    .swap_ab = false,
    .swap_xy = false,
    .swap_ps = false,
    .custom = false,
    .confirm_btn = SDL_CONTROLLER_BUTTON_A,
    .cancel_btn = SDL_CONTROLLER_BUTTON_B,
    .menu1_btn = SDL_CONTROLLER_BUTTON_X,
    .menu2_btn = SDL_CONTROLLER_BUTTON_Y,
    .capture = false,
    .captured_btn = -1,
};

void backend_configure_gamepad(bool swap_ab, bool swap_xy, bool swap_ps,
                               bool custom, int confirm_btn, int cancel_btn,
                               int menu1_btn, int menu2_btn)
{
    g_map.swap_ab = swap_ab;
    g_map.swap_xy = swap_xy;
    g_map.swap_ps = swap_ps;
    g_map.custom = custom;
    g_map.confirm_btn = confirm_btn;
    g_map.cancel_btn = cancel_btn;
    g_map.menu1_btn = menu1_btn;
    g_map.menu2_btn = menu2_btn;
}

void backend_set_capture(bool enabled)
{
    g_map.capture = enabled;
    g_map.captured_btn = -1;
}

int backend_take_captured_button(void)
{
    int v = g_map.captured_btn;
    g_map.captured_btn = -1;
    return v;
}

/* ── Input helpers ─────────────────────────────────────────────────────────── */

#define NAV_BTN_COUNT 32
static bool g_btn_cur[NAV_BTN_COUNT];
static bool g_btn_prev[NAV_BTN_COUNT];
static float g_axis_x, g_axis_y;
static int g_trig_lt, g_trig_rt;
static bool g_lt_held, g_rt_held;
static int g_nav_dir;
static uint32_t g_nav_next;
static int g_stick_dir;
static int g_stick_axis;
static float g_stick_mag;
static int g_stick_candidate;
static uint32_t g_stick_candidate_since;
static int g_kbd_dir;
static bool g_nav_present;

static void emit(Backend *b, InputAction a, const char *text)
{
    if (b->input_cb) b->input_cb(b->input_userdata, a, text);
}

static void open_controller(Backend *b, int index)
{
    if (b->controller) return;
    if (!SDL_IsGameController(index)) return;
    b->controller = SDL_GameControllerOpen(index);
    if (!b->controller) return;
    SDL_Joystick *js = SDL_GameControllerGetJoystick(b->controller);
    b->controller_id = SDL_JoystickInstanceID(js);
    const char *name = SDL_GameControllerName(b->controller);
    snprintf(b->controller_name, sizeof(b->controller_name), "%s", name ? name : "Gamepad");
    b->controller_family = 0;
#if SDL_VERSION_ATLEAST(2, 0, 12)
    Uint16 vendor = SDL_GameControllerGetVendor(b->controller);
    if (vendor == 0x045e) b->controller_family = 1;
    else if (vendor == 0x054c) b->controller_family = 2;
    else if (vendor == 0x057e) b->controller_family = 3;
#endif
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (b->controller_family == 0) {
        switch (SDL_GameControllerGetType(b->controller)) {
            case SDL_CONTROLLER_TYPE_XBOX360:
            case SDL_CONTROLLER_TYPE_XBOXONE:
                b->controller_family = 1;
                break;
            case SDL_CONTROLLER_TYPE_PS3:
            case SDL_CONTROLLER_TYPE_PS4:
            case SDL_CONTROLLER_TYPE_PS5:
                b->controller_family = 2;
                break;
            case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
                b->controller_family = 3;
                break;
            default:
                break;
        }
    }
#endif
    if (b->controller_family == 0) {
        if (str_contains_icase(b->controller_name, "xbox") ||
            str_contains_icase(b->controller_name, "x-box") ||
            str_contains_icase(b->controller_name, "xinput") ||
            str_contains_icase(b->controller_name, "microsoft")) {
            b->controller_family = 1;
        } else if (str_contains_icase(b->controller_name, "playstation") ||
                   str_contains_icase(b->controller_name, "dualshock") ||
                   str_contains_icase(b->controller_name, "dualsense") ||
                   str_contains_icase(b->controller_name, "sony") ||
                   str_contains_icase(b->controller_name, "ps3") ||
                   str_contains_icase(b->controller_name, "ps4") ||
                   str_contains_icase(b->controller_name, "ps5")) {
            b->controller_family = 2;
        } else if (str_contains_icase(b->controller_name, "switch") ||
                   str_contains_icase(b->controller_name, "joy-con") ||
                   str_contains_icase(b->controller_name, "joycon") ||
                   str_contains_icase(b->controller_name, "nintendo")) {
            b->controller_family = 3;
        }
    }
    memset(g_btn_cur, 0, sizeof(g_btn_cur));
    memset(g_btn_prev, 0, sizeof(g_btn_prev));
    g_axis_x = (float)SDL_GameControllerGetAxis(
                   b->controller, SDL_CONTROLLER_AXIS_LEFTX) / 32767.0f;
    g_axis_y = (float)SDL_GameControllerGetAxis(
                   b->controller, SDL_CONTROLLER_AXIS_LEFTY) / 32767.0f;
    g_trig_lt = SDL_GameControllerGetAxis(
                    b->controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    g_trig_rt = SDL_GameControllerGetAxis(
                    b->controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    g_lt_held = g_trig_lt > 18000;
    g_rt_held = g_trig_rt > 18000;
    g_nav_dir = 0;
    g_stick_dir = 0;
    g_stick_axis = 0;
    g_stick_mag = 0;
    g_stick_candidate = 0;
    g_stick_candidate_since = 0;
    g_kbd_dir = 0;
    SDL_GameControllerEventState(SDL_ENABLE);
    fprintf(stderr, "[taiji] controller connected: %s\n", b->controller_name);
}

static void close_controller(Backend *b, SDL_JoystickID id)
{
    if (!b->controller) return;
    SDL_Joystick *js = SDL_GameControllerGetJoystick(b->controller);
    if (b->controller_id == id || id < 0) {
        fprintf(stderr, "[taiji] controller disconnected: %s\n", b->controller_name);
        SDL_GameControllerClose(b->controller);
        b->controller = NULL;
        b->controller_id = -1;
        b->controller_family = 0;
        b->controller_name[0] = '\0';
        memset(g_btn_cur, 0, sizeof(g_btn_cur));
        memset(g_btn_prev, 0, sizeof(g_btn_prev));
        g_axis_x = g_axis_y = 0;
        g_trig_lt = g_trig_rt = 0;
        g_lt_held = g_rt_held = false;
        g_nav_dir = 0;
        g_stick_dir = 0;
        g_stick_axis = 0;
        g_stick_mag = 0;
        g_stick_candidate = 0;
        g_stick_candidate_since = 0;
        g_kbd_dir = 0;
    }
    (void)js;
}

static InputAction map_face_button(Backend *b, int button, bool down)
{
    (void)b;
    if (!down) return IN_NONE;

    if (g_map.capture) {
        g_map.captured_btn = button;
        g_map.capture = false;
        return IN_NONE;
    }

    if (g_map.custom) {
        if (button == g_map.confirm_btn) return IN_PAD_CONFIRM;
        if (button == g_map.cancel_btn) return IN_PAD_CANCEL;
        if (button == g_map.menu1_btn) return IN_X;
        if (button == g_map.menu2_btn) return IN_Y;
        return IN_NONE;
    }

    bool swap_ab = g_map.swap_ab;
    if (b->controller_family == 2 && g_map.swap_ps) swap_ab = !swap_ab;
    if (button == SDL_CONTROLLER_BUTTON_A) return swap_ab ? IN_PAD_CANCEL : IN_PAD_CONFIRM;
    if (button == SDL_CONTROLLER_BUTTON_B) return swap_ab ? IN_PAD_CONFIRM : IN_PAD_CANCEL;
    if (button == SDL_CONTROLLER_BUTTON_X) return g_map.swap_xy ? IN_Y : IN_X;
    if (button == SDL_CONTROLLER_BUTTON_Y) return g_map.swap_xy ? IN_X : IN_Y;
    return IN_NONE;
}

/* Menu input model follows RetroArch: SDL events only update button state,
 * and backend_poll() turns that state into at most one navigation action per
 * frame. Holding a direction repeats every 50 ms (20 steps/s). */
static const char *dir_name(int dir)
{
    switch (dir) {
        case IN_UP: return "up";
        case IN_DOWN: return "down";
        case IN_LEFT: return "left";
        case IN_RIGHT: return "right";
        default: return "none";
    }
}

static int dpad_button_of(int dir)
{
    switch (dir) {
        case IN_UP: return SDL_CONTROLLER_BUTTON_DPAD_UP;
        case IN_DOWN: return SDL_CONTROLLER_BUTTON_DPAD_DOWN;
        case IN_LEFT: return SDL_CONTROLLER_BUTTON_DPAD_LEFT;
        case IN_RIGHT: return SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
        default: return -1;
    }
}

static int dpad_current(void)
{
    if (g_btn_cur[SDL_CONTROLLER_BUTTON_DPAD_UP]) return IN_UP;
    if (g_btn_cur[SDL_CONTROLLER_BUTTON_DPAD_DOWN]) return IN_DOWN;
    if (g_btn_cur[SDL_CONTROLLER_BUTTON_DPAD_LEFT]) return IN_LEFT;
    if (g_btn_cur[SDL_CONTROLLER_BUTTON_DPAD_RIGHT]) return IN_RIGHT;
    return 0;
}

static bool dpad_edge(int dir)
{
    int b = dpad_button_of(dir);
    return b >= 0 && g_btn_cur[b] && !g_btn_prev[b];
}

static bool button_edge(int btn)
{
    return btn >= 0 && btn < NAV_BTN_COUNT && g_btn_cur[btn] && !g_btn_prev[btn];
}

/* One action per frame. A fresh press is immediate; a held direction repeats
 * on a 50 ms real-time schedule, carrying over frame overshoot. */
static void nav_step(Backend *b, int dir, uint32_t now, bool fresh,
                     uint32_t first_ms, uint32_t repeat_ms)
{
    if (dir <= 0) {
        g_nav_dir = 0;
        return;
    }
    if (fresh || g_nav_dir != dir) {
        g_nav_dir = dir;
        g_nav_next = now + first_ms;
        taiji_debug_log("nav %s (press)", dir_name(dir));
        emit(b, (InputAction)dir, NULL);
        g_nav_present = true;
        return;
    }
    if ((int32_t)(now - g_nav_next) >= 0) {
        g_nav_next = now + repeat_ms;
        taiji_debug_log("nav %s (repeat)", dir_name(dir));
        emit(b, (InputAction)dir, NULL);
        g_nav_present = true;
    }
}

static int stick_current(void)
{
    float ax = g_axis_x;
    float ay = g_axis_y;
    float aax = fabsf(ax);
    float aay = fabsf(ay);
    float mag = aax > aay ? aax : aay;
    if (mag < 0.45f) {
        g_stick_axis = 0;
        g_stick_mag = 0;
        return 0;
    }
    int axis = g_stick_axis;
    if (aax > aay * 1.15f) axis = 1;
    else if (aay > aax * 1.15f) axis = 2;
    if (axis == 0) axis = aax >= aay ? 1 : 2;
    g_stick_axis = axis;
    float primary = axis == 1 ? aax : aay;
    if (primary < 0.45f) {
        g_stick_mag = 0;
        return 0;
    }
    g_stick_mag = primary;
    return axis == 1 ? (ax < 0 ? IN_LEFT : IN_RIGHT)
                     : (ay < 0 ? IN_UP : IN_DOWN);
}

static void process_gamepad(Backend *b)
{
    uint32_t now = SDL_GetTicks();

    /* Triggers (L2/R2). */
    if (g_trig_lt > 18000 && !g_lt_held) {
        taiji_debug_log("trigger LT");
        emit(b, IN_LT, NULL);
        g_lt_held = true;
    } else if (g_trig_lt < 14000) {
        g_lt_held = false;
    }
    if (g_trig_rt > 18000 && !g_rt_held) {
        taiji_debug_log("trigger RT");
        emit(b, IN_RT, NULL);
        g_rt_held = true;
    } else if (g_trig_rt < 14000) {
        g_rt_held = false;
    }

    /* Menu/action buttons: one action per physical press. */
    int face_btns[4] = {
        SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B,
        SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y
    };
    for (int i = 0; i < 4; i++) {
        if (button_edge(face_btns[i])) {
            InputAction a = map_face_button(b, face_btns[i], true);
            if (a != IN_NONE) emit(b, a, NULL);
        }
    }
    if (button_edge(SDL_CONTROLLER_BUTTON_START)) emit(b, IN_START, NULL);
    if (button_edge(SDL_CONTROLLER_BUTTON_BACK)) emit(b, IN_SELECT, NULL);
    if (button_edge(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) emit(b, IN_LB, NULL);
    if (button_edge(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) emit(b, IN_RB, NULL);

    /* Direction: keyboard first, then d-pad, then left stick. */
    const Uint8 *ks = SDL_GetKeyboardState(NULL);
    int kdir = 0;
    if (ks[SDL_SCANCODE_UP]) kdir = IN_UP;
    else if (ks[SDL_SCANCODE_DOWN]) kdir = IN_DOWN;
    else if (ks[SDL_SCANCODE_LEFT]) kdir = IN_LEFT;
    else if (ks[SDL_SCANCODE_RIGHT]) kdir = IN_RIGHT;
    bool kedge = (kdir != g_kbd_dir);
    g_kbd_dir = kdir;

    int dpad = dpad_current();
    bool dedge = dpad_edge(dpad);

    int raw_stick = stick_current();
    if (raw_stick != g_stick_candidate) {
        g_stick_candidate = raw_stick;
        g_stick_candidate_since = now;
        taiji_debug_log("stick raw=%s x=%.2f y=%.2f", dir_name(raw_stick),
                        g_axis_x, g_axis_y);
    }
    int stick = 0;
    if (g_stick_candidate &&
        (int32_t)(now - g_stick_candidate_since) >= 80)
        stick = g_stick_candidate;
    bool sedge = (stick != g_stick_dir);
    g_stick_dir = stick;

    int dir = 0;
    bool fresh = false;
    if (kdir) { dir = kdir; fresh = kedge; }
    else if (dpad) { dir = dpad; fresh = dedge; }
    else if (stick) { dir = stick; fresh = sedge; }

    if (dir && fresh)
        taiji_debug_log("source kbd=%d dpad=%d stick=%d dir=%s",
                        kdir ? 1 : 0, dpad ? 1 : 0, stick ? 1 : 0,
                        dir_name(dir));
    if (stick && dir == stick) {
        float t = (g_stick_mag - 0.30f) / 0.70f;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        /* Capped repeat rate: fast sticks must not outrun the frame budget. */
        uint32_t rep = (uint32_t)(150.0f - 40.0f * t);
        if (rep < 110) rep = 110;
        nav_step(b, dir, now, fresh, 320, rep);
    } else {
        nav_step(b, dir, now, fresh, 340, 130);
    }
    if (g_nav_present) {
        g_nav_present = false;
        lv_refr_now(NULL);
        backend_present(b);
    }

    memcpy(g_btn_prev, g_btn_cur, sizeof(g_btn_prev));
}

static void backend_apply_size(Backend *b, int w, int h);

/* ── SDL events ────────────────────────────────────────────────────────────── */

static void handle_key(Backend *b, SDL_Keycode key, bool down)
{
    if (!down) return;
    switch (key) {
        case SDLK_RETURN:
        case SDLK_KP_ENTER: emit(b, IN_CONFIRM, NULL); break;
        case SDLK_ESCAPE: emit(b, IN_CANCEL, NULL); break;
        case SDLK_BACKSPACE: emit(b, IN_BACKSPACE, NULL); break;
        case SDLK_F11: emit(b, IN_FULLSCREEN, NULL); break;
        case SDLK_F5: emit(b, IN_SCAN, NULL); break;
        case SDLK_VOLUMEUP: emit(b, IN_VOLUME_UP, NULL); break;
        case SDLK_VOLUMEDOWN: emit(b, IN_VOLUME_DOWN, NULL); break;
        case SDLK_AUDIOMUTE:
        case SDLK_MUTE: emit(b, IN_VOLUME_MUTE, NULL); break;
        case SDLK_q:
            if (SDL_GetModState() & KMOD_CTRL) emit(b, IN_QUIT, NULL);
            break;
        case SDLK_x: emit(b, IN_X, NULL); break;
        case SDLK_y: emit(b, IN_Y, NULL); break;
        case SDLK_TAB: emit(b, (SDL_GetModState() & KMOD_SHIFT) ? IN_LB : IN_RB, NULL); break;
        case SDLK_PAGEUP: emit(b, IN_LT, NULL); break;
        case SDLK_PAGEDOWN: emit(b, IN_RT, NULL); break;
        case SDLK_F1: emit(b, IN_SELECT, NULL); break;
        default: break;
    }
}

static void handle_touch(Backend *b, const SDL_TouchFingerEvent *f,
                        bool down, bool up)
{
    if (!b || !f) return;
    int w = b->width > 0 ? b->width : 1;
    int h = b->height > 0 ? b->height : 1;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(b->window, &ww, &wh);
    int x, y;
    if (b->renderer && ww > 0 && wh > 0) {
        int wx = (int)lroundf(f->x * (float)ww);
        int wy = (int)lroundf(f->y * (float)wh);
        float lx = 0, ly = 0;
        SDL_RenderWindowToLogical(b->renderer, wx, wy, &lx, &ly);
        x = (int)lroundf(lx);
        y = (int)lroundf(ly);
    } else {
        x = (int)lroundf(f->x * (float)w);
        y = (int)lroundf(f->y * (float)h);
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= w) x = w - 1;
    if (y >= h) y = h - 1;
    b->mouse_x = x;
    b->mouse_y = y;
    b->mouse_last = SDL_GetTicks();
    b->mouse_seen = true;
    if (down) {
        b->mouse_down = true;
        b->mouse_pressed = true;
    } else if (up) {
        b->mouse_down = false;
        b->mouse_released = true;
    }
}

static void map_mouse_to_render(Backend *b, int x, int y, int *rx, int *ry)
{
    int ww = 0, wh = 0;
    SDL_GetWindowSize(b->window, &ww, &wh);
    if (ww > 0 && wh > 0 && b->width > 0 && b->height > 0 &&
        (ww != b->width || wh != b->height)) {
        *rx = (int)((long long)x * b->width / ww);
        *ry = (int)((long long)y * b->height / wh);
    } else {
        *rx = x;
        *ry = y;
    }
}

void backend_poll(Backend *b)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
            case SDL_QUIT:
                b->running = false;
                emit(b, IN_QUIT, NULL);
                break;
            case SDL_WINDOWEVENT:
                if (getenv("TAIJI_MOUSE_DEBUG") &&
                    (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                     e.window.event == SDL_WINDOWEVENT_FOCUS_LOST)) {
                    fprintf(stderr, "[mouse] focus %s\n",
                            e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED
                                ? "gained" : "lost");
                }
                if (e.window.event == SDL_WINDOWEVENT_CLOSE) {
                    b->running = false;
                } else if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                           e.window.event == SDL_WINDOWEVENT_RESIZED) {
                    int nw = 0, nh = 0;
                    backend_output_size(b, &nw, &nh);
                    if (nw > 0 && nh > 0) backend_apply_size(b, nw, nh);
                }
                break;
            case SDL_KEYDOWN:
                handle_key(b, e.key.keysym.sym, true);
                break;
            case SDL_TEXTINPUT:
                if (e.text.text[0]) emit(b, IN_TEXT, e.text.text);
                break;
            case SDL_MOUSEMOTION:
                if (e.motion.which == SDL_TOUCH_MOUSEID) break;
                /* The GL path has no SDL_Renderer logical size; map window
                 * coordinates into the (possibly reduced) render target. */
                { int mx, my; map_mouse_to_render(b, e.motion.x, e.motion.y, &mx, &my);
                  b->mouse_x = mx; b->mouse_y = my; }
                b->mouse_last = SDL_GetTicks();
                b->mouse_seen = true;
                if (getenv("TAIJI_MOUSE_DEBUG"))
                    fprintf(stderr, "[mouse] move %d,%d\n", e.motion.x, e.motion.y);
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.which == SDL_TOUCH_MOUSEID) break;
                if (e.button.button == SDL_BUTTON_LEFT) {
                    int mx, my;
                    map_mouse_to_render(b, e.button.x, e.button.y, &mx, &my);
                    b->mouse_x = mx;
                    b->mouse_y = my;
                    b->mouse_down = true;
                    b->mouse_pressed = true;
                    if (getenv("TAIJI_MOUSE_DEBUG"))
                        fprintf(stderr, "[mouse] down %d,%d\n", e.button.x, e.button.y);
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (e.button.which == SDL_TOUCH_MOUSEID) break;
                if (e.button.button == SDL_BUTTON_LEFT) {
                    int mx, my;
                    map_mouse_to_render(b, e.button.x, e.button.y, &mx, &my);
                    b->mouse_x = mx;
                    b->mouse_y = my;
                    b->mouse_down = false;
                    b->mouse_released = true;
                    if (getenv("TAIJI_MOUSE_DEBUG"))
                        fprintf(stderr, "[mouse] up %d,%d\n", e.button.x, e.button.y);
                }
                break;
            case SDL_MOUSEWHEEL:
                if (e.wheel.y > 0) emit(b, IN_SCROLL_UP, NULL);
                else if (e.wheel.y < 0) emit(b, IN_SCROLL_DOWN, NULL);
                break;
            case SDL_FINGERDOWN:
                handle_touch(b, &e.tfinger, true, false);
                break;
            case SDL_FINGERMOTION:
                handle_touch(b, &e.tfinger, false, false);
                break;
            case SDL_FINGERUP:
                handle_touch(b, &e.tfinger, false, true);
                break;
            case SDL_CONTROLLERAXISMOTION:
                if (e.caxis.which != b->controller_id) break;
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX)
                    g_axis_x = (float)e.caxis.value / 32767.0f;
                else if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)
                    g_axis_y = (float)e.caxis.value / 32767.0f;
                else if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT)
                    g_trig_lt = e.caxis.value;
                else if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
                    g_trig_rt = e.caxis.value;
                break;
            case SDL_CONTROLLERDEVICEADDED:
                open_controller(b, e.cdevice.which);
                break;
            case SDL_CONTROLLERDEVICEREMOVED:
                close_controller(b, e.cdevice.which);
                break;
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP: {
                if (e.cbutton.which != b->controller_id) break;
                int btn = e.cbutton.button;
                if (btn >= 0 && btn < NAV_BTN_COUNT)
                    g_btn_cur[btn] = e.type == SDL_CONTROLLERBUTTONDOWN;
                break;
            }
            default: break;
        }
    }

    process_gamepad(b);
}

void backend_text_input(bool enabled)
{
    if (enabled) SDL_StartTextInput();
    else SDL_StopTextInput();
}

/* ── Init / present / shutdown ─────────────────────────────────────────────── */

static float g_render_scale = 1.0f;

static void scale_size(int *w, int *h)
{
    float s = g_render_scale;
    int sw = (int)((float)*w * s) & ~1;
    int sh = (int)((float)*h * s) & ~1;
    if (sw < 640) sw = 640;
    if (sh < 360) sh = 360;
    *w = sw;
    *h = sh;
}

bool backend_init(Backend *b, int width, int height, BackendInputCb cb, void *userdata)
{
    memset(b, 0, sizeof(*b));
    b->width = width;
    b->height = height;
    b->running = true;
    b->input_cb = cb;
    b->input_userdata = userdata;
    b->controller_id = -1;
    b->controller_family = 0;

    {
        const char *rs = getenv("TAJI_RENDER_SCALE");
        if (rs && *rs) {
            float v = (float)atof(rs);
            if (v >= 0.5f && v <= 1.0f) g_render_scale = v;
        }
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_AUDIO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[taiji] SDL_Init failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_StopTextInput();
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    int win_w = width, win_h = height;
    const char *win_env = getenv("TAIJI_WINDOW");
    if (win_env && *win_env) {
        int ew = 0, eh = 0;
        if (sscanf(win_env, "%dx%d", &ew, &eh) == 2 && ew >= 320 && eh >= 240) {
            win_w = ew;
            win_h = eh;
        }
    }
    b->window = SDL_CreateWindow("太极 / Taiji",
                                 SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 win_w, win_h,
                                 SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                                     SDL_WINDOW_SHOWN | SDL_WINDOW_OPENGL);
    if (!b->window) {
        fprintf(stderr, "[taiji] SDL_CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }
    {
        SDL_DisplayMode dm;
        int di = SDL_GetWindowDisplayIndex(b->window);
        g_refresh_detected = 60;
        if (di >= 0 && SDL_GetCurrentDisplayMode(di, &dm) == 0 &&
            dm.refresh_rate > 0)
            g_refresh_detected = dm.refresh_rate;
        g_refresh_effective = g_refresh_limit > 0 ? g_refresh_limit
                                                  : g_refresh_detected;
        fprintf(stderr, "[taiji] display refresh: %d Hz (limit %d)\n",
                g_refresh_detected, g_refresh_limit);
    }
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SDL_SetWindowGrab(b->window, SDL_FALSE);

    int ui_w = width, ui_h = height;
    backend_output_size(b, &ui_w, &ui_h);
    if (ui_w < 320) ui_w = 320;
    if (ui_h < 240) ui_h = 240;
    int draw_w = ui_w, draw_h = ui_h;
    scale_size(&draw_w, &draw_h);
    if (draw_w < 320) draw_w = 320;
    if (draw_h < 240) draw_h = 240;
    b->width = ui_w;
    b->height = ui_h;
    b->render_width = draw_w;
    b->render_height = draw_h;
    b->mouse_x = ui_w / 2;
    b->mouse_y = ui_h / 2;

    {
        const char *mum_data = getenv("TAIJI_MUM_DATA");
        if (!mum_data || !*mum_data) mum_data = "/usr/share/taiji/taiji-mum";
        char err[256] = "";
        b->mum = taiji_mum_create(b->window, b->render_width, b->render_height, mum_data,
                                  err, sizeof(err));
        if (!b->mum) {
            fprintf(stderr, "[taiji] taiji-mum init failed: %s\n",
                    err[0] ? err : "unknown");
            return false;
        }
        fprintf(stderr, "[taiji] 3D backend: %s\n",
                taiji_mum_gpu_name((TaijiMum *)b->mum));
        const char *show_picker = getenv("TAIJI_MUM_PICKER");
        if (show_picker && *show_picker == '1')
            taiji_mum_set_enabled((TaijiMum *)b->mum, true);
    }
    SDL_GL_SetSwapInterval(1);
    g_renderer_vsync = true;

    size_t fb_bytes = (size_t)b->width * (size_t)b->height * 4u;
    b->framebuffer = (uint32_t *)malloc(fb_bytes);
    if (!b->framebuffer) return false;
    memset(b->framebuffer, 0, fb_bytes);

    lv_init();
    lv_tick_set_cb(tick_cb);
    b->display = lv_display_create(b->width, b->height);
    lv_display_set_user_data(b->display, b);
    lv_display_set_color_format(b->display, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(b->display, b->framebuffer, NULL, fb_bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(b->display, flush_cb);
    lv_display_set_default(b->display);
    lv_obj_t *scr = lv_screen_active();
    if (scr)
        lv_obj_set_style_bg_opa(scr, LV_OPA_TRANSP, 0);
    {
        lv_timer_t *rt = lv_display_get_refr_timer(b->display);
        if (rt && g_refresh_effective > 0)
            lv_timer_set_period(rt, (uint32_t)(1000 / g_refresh_effective));
    }
    b->pointer = lv_indev_create();
    lv_indev_set_type(b->pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(b->pointer, pointer_read_cb);
    lv_indev_set_user_data(b->pointer, b);
    /* Android-like touch slop: a finger tap wobbles a few pixels.  Keep it a
     * click instead of turning it into a scroll. */
    lv_indev_set_scroll_limit(b->pointer, 20);

    /* Open already connected controllers. */
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) { open_controller(b, i); break; }
    }
    return true;
}

static void backend_apply_size(Backend *b, int w, int h)
{
    /* w/h are the full logical UI size.  Render scale only affects the 3D
     * scene target; the UI keeps its layout and pixel size, so lowering the
     * render resolution changes sharpness, not element size. */
    if (w < 320) w = 320;
    if (h < 240) h = 240;
    int rw = w, rh = h;
    scale_size(&rw, &rh);
    if (rw < 320) rw = 320;
    if (rh < 240) rh = 240;

    bool ui_changed = (w != b->width || h != b->height);
    if (ui_changed) {
        /* A new framebuffer is all zeros: the overlay texture must be replaced
         * completely on the next present. */
        b->overlay_full = true;
        b->overlay_dirty = true;
        b->dirty_x1 = 0;
        b->dirty_y1 = 0;
        b->dirty_x2 = w - 1;
        b->dirty_y2 = h - 1;
        size_t fb_bytes = (size_t)w * (size_t)h * 4u;
        uint32_t *fb = (uint32_t *)malloc(fb_bytes);
        if (!fb) return;
        memset(fb, 0, fb_bytes);
        uint32_t *old = b->framebuffer;
        b->framebuffer = fb;
        b->width = w;
        b->height = h;
        if (b->display) {
            lv_display_set_resolution(b->display, w, h);
            lv_display_set_buffers(b->display, b->framebuffer, NULL, fb_bytes,
                                   LV_DISPLAY_RENDER_MODE_DIRECT);
        }
        free(old);
    }
    bool render_changed = (rw != b->render_width || rh != b->render_height);
    if (render_changed) {
        b->render_width = rw;
        b->render_height = rh;
        if (b->mum) taiji_mum_resize((TaijiMum *)b->mum, rw, rh);
    }
    if (!ui_changed && !render_changed) return;
    b->needs_present = true;
    b->resized = true;
    fprintf(stderr, "[taiji] display size: %dx%d (render %dx%d)\n", w, h, rw, rh);
}

void backend_refresh_size(Backend *b)
{
    if (!b->window) return;
    int w = 0, h = 0;
    backend_output_size(b, &w, &h);
    if (w > 0 && h > 0) backend_apply_size(b, w, h);
}

void backend_museum_set(Backend *b, int mode, int index)
{
    if (!b || !b->mum) return;
    TaijiMum *m = (TaijiMum *)b->mum;
    b->museum_mode = mode;
    b->museum_index = index;
    if (mode <= 0) {
        taiji_mum_set_enabled(m, false);
        return;
    }
    taiji_mum_set_theme_accent(m, PAL.accent, PAL.accent2, PAL.bg, PAL.bg_bottom);
    taiji_mum_set_enabled(m, true);
    taiji_mum_set_picker(m, mode == 1, index);
    if (mode == 2) {
        /* Hall: exhibit-only camera, the selected platform's first game. */
        taiji_mum_set_hall(m, index);
    }
}

int backend_museum_game_count(Backend *b)
{
    return b && b->mum ? taiji_mum_game_count((TaijiMum *)b->mum) : 0;
}

bool backend_museum_game_info(Backend *b, int index, char *title, size_t title_size,
                              int *year, char *genre, size_t genre_size)
{
    return b && b->mum &&
           taiji_mum_game_info((TaijiMum *)b->mum, index, title, title_size,
                               year, genre, genre_size);
}

void backend_museum_select(Backend *b, int index)
{
    if (b && b->mum) taiji_mum_select_game((TaijiMum *)b->mum, index);
}

void backend_museum_spin(Backend *b, float radians)
{
    if (b && b->mum) taiji_mum_spin((TaijiMum *)b->mum, radians);
}

void backend_museum_reset_view(Backend *b)
{
    if (b && b->mum) taiji_mum_reset_view((TaijiMum *)b->mum);
}

void backend_museum_set_layout(Backend *b, int mode)
{
    if (b && b->mum) taiji_mum_set_layout((TaijiMum *)b->mum, mode);
}

bool backend_museum_game_meta(Backend *b, int index, char *publisher, size_t publisher_size,
                              char *series, size_t series_size)
{
    return b && b->mum &&
           taiji_mum_game_meta((TaijiMum *)b->mum, index, publisher, publisher_size,
                               series, series_size);
}

void backend_museum_game_title_latin(Backend *b, int index, char *out, size_t out_size)
{
    if (out && out_size) out[0] = '\0';
    if (b && b->mum)
        taiji_mum_game_title_latin((TaijiMum *)b->mum, index, out, out_size);
}

bool backend_museum_game_detail(Backend *b, int index, MuseumGameDetail *out)
{
    if (out) memset(out, 0, sizeof(*out));
    return b && b->mum && taiji_mum_game_detail((TaijiMum *)b->mum, index, out);
}

int backend_museum_version_count(Backend *b, int index)
{
    return b && b->mum ? taiji_mum_version_count((TaijiMum *)b->mum, index) : 0;
}

bool backend_museum_version_info(Backend *b, int index, int version,
                                 char *region, size_t region_size, int *rev,
                                 char *note, size_t note_size,
                                 char *filename, size_t filename_size)
{
    return b && b->mum &&
           taiji_mum_version_info((TaijiMum *)b->mum, index, version, region,
                                  region_size, rev, note, note_size, filename,
                                  filename_size);
}

int backend_museum_version(Backend *b)
{
    return b && b->mum ? taiji_mum_version((TaijiMum *)b->mum) : 0;
}

void backend_museum_set_version(Backend *b, int version)
{
    if (b && b->mum) taiji_mum_set_version((TaijiMum *)b->mum, version);
}

int backend_museum_cycle_version(Backend *b, int index, int dir)
{
    return b && b->mum
               ? taiji_mum_cycle_version((TaijiMum *)b->mum, index, dir)
               : 0;
}

bool backend_museum_series_meta(Backend *b, const char *series_zh, int lang,
                                char *name, size_t name_size,
                                char *summary, size_t summary_size)
{
    if (name && name_size) name[0] = '\0';
    if (summary && summary_size) summary[0] = '\0';
    return b && b->mum &&
           taiji_mum_series_meta((TaijiMum *)b->mum, series_zh, lang, name, name_size,
                                 summary, summary_size);
}

void backend_museum_set_favorites_file(Backend *b, const char *path)
{
    if (b && b->mum) taiji_mum_set_favorites_file((TaijiMum *)b->mum, path);
}

bool backend_museum_game_is_favorite(Backend *b, int index)
{
    return b && b->mum && taiji_mum_game_is_favorite((TaijiMum *)b->mum, index);
}

int backend_museum_game_toggle_favorite(Backend *b, int index)
{
    return b && b->mum ? taiji_mum_game_toggle_favorite((TaijiMum *)b->mum, index) : -1;
}


void backend_museum_game_stats(Backend *b, int *games, int *genres, int *publishers)
{
    if (b && b->mum) taiji_mum_game_stats((TaijiMum *)b->mum, games, genres, publishers);
}

unsigned char *backend_museum_game_thumb(Backend *b, int index, int bw, int bh,
                                         int *out_w, int *out_h)
{
    return b && b->mum ? taiji_mum_game_thumb((TaijiMum *)b->mum, index, bw, bh,
                                              out_w, out_h)
                       : NULL;
}

unsigned char *backend_museum_game_art(Backend *b, int index, int kind, int bw, int bh,
                                       int *out_w, int *out_h)
{
    return b && b->mum ? taiji_mum_game_art((TaijiMum *)b->mum, index, kind, bw, bh,
                                            out_w, out_h)
                       : NULL;
}

int backend_museum_game_media_mask(Backend *b, int index)
{
    return b && b->mum ? taiji_mum_game_media_mask((TaijiMum *)b->mum, index) : 0;
}

int backend_museum_series_count(Backend *b, const char *series)
{
    return b && b->mum ? taiji_mum_series_count((TaijiMum *)b->mum, series) : 0;
}

bool backend_museum_series_info(Backend *b, const char *series, int index, char *title,
                                size_t title_size, int *year, char *genre,
                                size_t genre_size)
{
    return b && b->mum ? taiji_mum_series_info((TaijiMum *)b->mum, series, index, title,
                                               title_size, year, genre, genre_size)
                       : false;
}

unsigned char *backend_museum_series_thumb(Backend *b, const char *series, int index,
                                           int bw, int bh, int *out_w, int *out_h)
{
    return b && b->mum ? taiji_mum_series_thumb((TaijiMum *)b->mum, series, index,
                                                bw, bh, out_w, out_h)
                       : NULL;
}

int backend_museum_publisher_count(Backend *b, const char *publisher)
{
    return b && b->mum ? taiji_mum_publisher_count((TaijiMum *)b->mum, publisher) : 0;
}

unsigned char *backend_museum_publisher_thumb(Backend *b, const char *publisher, int index,
                                              int bw, int bh, int *out_w, int *out_h)
{
    return b && b->mum ? taiji_mum_publisher_thumb((TaijiMum *)b->mum, publisher, index,
                                                   bw, bh, out_w, out_h)
                       : NULL;
}

void backend_museum_publisher_latin(Backend *b, const char *publisher, char *out,
                                    size_t out_size)
{
    if (out && out_size) out[0] = '\0';
    if (b && b->mum)
        taiji_mum_publisher_latin((TaijiMum *)b->mum, publisher, out, out_size);
}

void backend_museum_set_filter(Backend *b, int mode, const char *value)
{
    if (b && b->mum) taiji_mum_set_filter((TaijiMum *)b->mum, mode, value);
}

int backend_museum_filter_mode(Backend *b)
{
    return b && b->mum ? taiji_mum_filter_mode((TaijiMum *)b->mum) : 0;
}

const char *backend_museum_filter_value(Backend *b)
{
    return b && b->mum ? taiji_mum_filter_value((TaijiMum *)b->mum) : "";
}

int backend_museum_filter_value_count(Backend *b, int mode)
{
    return b && b->mum ? taiji_mum_filter_value_count((TaijiMum *)b->mum, mode) : 0;
}

bool backend_museum_filter_value_at(Backend *b, int mode, int index,
                                    char *value, size_t value_size, int *count)
{
    return b && b->mum && taiji_mum_filter_value_at((TaijiMum *)b->mum, mode, index,
                                                    value, value_size, count);
}

void backend_museum_set_settings_mode(Backend *b, bool on)
{
    if (b && b->mum) taiji_mum_set_settings_mode((TaijiMum *)b->mum, on);
}

const char *backend_museum_gpu_name(Backend *b)
{
    if (!b || !b->mum) return "";
    return taiji_mum_gpu_name((TaijiMum *)b->mum);
}

void backend_museum_set_side_dim(Backend *b, float amount)
{
    if (b && b->mum) taiji_mum_set_side_dim((TaijiMum *)b->mum, amount);
}

void backend_museum_set_hide_satellites(Backend *b, bool on)
{
    if (b && b->mum) taiji_mum_set_hide_satellites((TaijiMum *)b->mum, on);
}

void backend_museum_set_shelf_mode(Backend *b, bool on)
{
    if (b && b->mum) taiji_mum_set_shelf_mode((TaijiMum *)b->mum, on);
}

void backend_museum_set_shelf_empty(Backend *b, bool on)
{
    if (b && b->mum) taiji_mum_set_shelf_empty((TaijiMum *)b->mum, on);
}

void backend_museum_set_accent(Backend *b, uint32_t accent, uint32_t accent2)
{
    if (b && b->mum)
        taiji_mum_set_theme_accent((TaijiMum *)b->mum, accent, accent2,
                                   PAL.bg, PAL.bg_bottom);
}

void backend_museum_set_shelf_slot(Backend *b, int slot, const unsigned char *rgba,
                                   int w, int h)
{
    if (b && b->mum) taiji_mum_set_shelf_slot((TaijiMum *)b->mum, slot, rgba, w, h);
}

void backend_museum_set_series_row(Backend *b, bool on, int count)
{
    if (b && b->mum) taiji_mum_set_series_row((TaijiMum *)b->mum, on, count);
}

void backend_museum_set_series_slot(Backend *b, int slot, const unsigned char *rgba,
                                    int w, int h)
{
    if (b && b->mum) taiji_mum_set_series_slot((TaijiMum *)b->mum, slot, rgba, w, h);
}

void backend_museum_set_genre_row(Backend *b, bool on, const char *emblem,
                                  const char *initial, int count)
{
    if (b && b->mum)
        taiji_mum_set_genre_row((TaijiMum *)b->mum, on, emblem, initial, count);
}

void backend_museum_set_genre_slot(Backend *b, int slot, const unsigned char *rgba,
                                   int w, int h)
{
    if (b && b->mum) taiji_mum_set_genre_slot((TaijiMum *)b->mum, slot, rgba, w, h);
}

void backend_museum_set_publisher_row(Backend *b, bool on, int count)
{
    if (b && b->mum) taiji_mum_set_publisher_row((TaijiMum *)b->mum, on, count);
}

void backend_museum_set_publisher_rack(Backend *b, int slot, const unsigned char *rgba,
                                       int w, int h)
{
    if (b && b->mum)
        taiji_mum_set_publisher_rack((TaijiMum *)b->mum, slot, rgba, w, h);
}

void backend_museum_set_media(Backend *b, const char *dir)
{
    if (b && b->mum) taiji_mum_set_media_root((TaijiMum *)b->mum, dir);
}

void backend_museum_shelf_swap(Backend *b, int dir)
{
    if (b && b->mum) taiji_mum_shelf_swap((TaijiMum *)b->mum, dir);
}

void backend_museum_shelf_bring_on(Backend *b)
{
    if (b && b->mum) taiji_mum_shelf_bring_on((TaijiMum *)b->mum);
}

void backend_museum_shelf_move(Backend *b, int dir)
{
    if (b && b->mum) taiji_mum_shelf_move((TaijiMum *)b->mum, dir);
}

void backend_museum_shelf_motion(Backend *b, bool on)
{
    if (b && b->mum) taiji_mum_shelf_motion((TaijiMum *)b->mum, on);
}

void backend_present(Backend *b)
{
    if (!b) return;

    /* Always commit one frame per loop iteration. Sparse commits make the
     * 120 Hz compositor schedule frames badly on this panel (the UI visibly
     * "jumps" / redraws at random), so the cadence stays fixed. The savings
     * come from what a frame costs, not from skipping frames:
     *   - only the damaged overlay rect is uploaded;
     *   - flat data pages skip the bloom chain. */
    b->needs_present = false;
    if (b->mum) {
        static uint32_t last_mum_ms;
        uint32_t now = SDL_GetTicks();
        double dt = last_mum_ms ? (double)(now - last_mum_ms) / 1000.0 : 0.016;
        last_mum_ms = now;
        if (dt > 0.1) dt = 0.1;
        taiji_mum_update((TaijiMum *)b->mum, dt);
        /* Only hand the changed rect to the GPU. rw/rh == 0 means "the 3D
         * scene moved but the UI overlay did not", so skip the upload. */
        int x = 0, y = 0, rw = 0, rh = 0;
        if (b->overlay_full) {
            rw = b->width;
            rh = b->height;
        } else if (b->overlay_dirty) {
            x = b->dirty_x1;
            y = b->dirty_y1;
            rw = b->dirty_x2 - b->dirty_x1 + 1;
            rh = b->dirty_y2 - b->dirty_y1 + 1;
        }
        taiji_mum_present_region((TaijiMum *)b->mum, b->framebuffer, b->width,
                                 b->height, b->width, x, y, rw, rh);
    } else {
        SDL_GL_SwapWindow(b->window);
    }
    b->overlay_dirty = false;
    b->overlay_full = false;

    {
        const char *cap_env = getenv("TAJI_FPS_CAP");
        bool force_cap = cap_env && *cap_env;
        /* VSync already paces the renderer. Sleeping here adds another frame
         * of input latency in Auto mode. Only cap when the user picked an
         * explicit refresh limit or the renderer has no vsync. */
        if (force_cap || g_refresh_limit > 0 || !g_renderer_vsync) {
            int cap = force_cap ? atoi(cap_env) : g_refresh_effective;
            if (cap > 0) {
                static uint32_t last_present;
                uint32_t interval = 1000u / (uint32_t)cap;
                uint32_t now = SDL_GetTicks();
                if (last_present &&
                    (int32_t)(now - last_present) < (int32_t)interval)
                    SDL_Delay(interval - (now - last_present));
                last_present = SDL_GetTicks();
            }
        }
    }
}

void backend_set_render_scale(Backend *b, int percent)
{
    if (percent < 50) percent = 50;
    if (percent > 100) percent = 100;
    g_render_scale = (float)percent / 100.0f;
    if (b) backend_refresh_size(b);
    fprintf(stderr, "[taiji] render scale: %d%%\n", percent);
}

int backend_render_scale_percent(Backend *b)
{
    (void)b;
    return (int)(g_render_scale * 100.0f + 0.5f);
}

int backend_display_refresh_hz(Backend *b)
{
    (void)b;
    return g_refresh_detected;
}

void backend_set_refresh_limit(Backend *b, int hz)
{
    if (hz != 0 && hz != 60 && hz != 120) hz = 0;
    g_refresh_limit = hz;
    g_refresh_effective = g_refresh_limit > 0 ? g_refresh_limit
                                              : g_refresh_detected;
    if (b && b->display) {
        lv_timer_t *rt = lv_display_get_refr_timer(b->display);
        if (rt && g_refresh_effective > 0)
            lv_timer_set_period(rt, (uint32_t)(1000 / g_refresh_effective));
    }
    fprintf(stderr, "[taiji] refresh limit: %d Hz (effective %d)\n",
            g_refresh_limit, g_refresh_effective);
}

void backend_toggle_fullscreen(Backend *b)
{
    b->fullscreen = !b->fullscreen;
    SDL_SetWindowFullscreen(b->window, b->fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    backend_refresh_size(b);
    SDL_RenderSetLogicalSize(b->renderer, b->width, b->height);
}

void backend_set_title(Backend *b, const char *title)
{
    if (b->window) SDL_SetWindowTitle(b->window, title);
}

bool backend_controller_button(Backend *b, int button)
{
    if (!b || !b->controller) return false;
    return SDL_GameControllerGetButton(b->controller,
                                      (SDL_GameControllerButton)button) != 0;
}

int backend_controller_axis(Backend *b, int axis)
{
    if (!b || !b->controller) return 0;
    return SDL_GameControllerGetAxis(b->controller, (SDL_GameControllerAxis)axis);
}

const char *backend_controller_name(Backend *b)
{
    return b->controller ? b->controller_name : NULL;
}

const char *backend_shoulder_left_label(Backend *b)
{
    if (!b || !b->controller) return "L1";
    if (b->controller_family == 1) return "LB";
    if (b->controller_family == 3) return "L";
    return "L1";
}

const char *backend_shoulder_right_label(Backend *b)
{
    if (!b || !b->controller) return "R1";
    if (b->controller_family == 1) return "RB";
    if (b->controller_family == 3) return "R";
    return "R1";
}

const char *backend_trigger_left_label(Backend *b)
{
    if (!b || !b->controller) return "L2";
    if (b->controller_family == 1) return "LT";
    if (b->controller_family == 3) return "ZL";
    return "L2";
}

const char *backend_trigger_right_label(Backend *b)
{
    if (!b || !b->controller) return "R2";
    if (b->controller_family == 1) return "RT";
    if (b->controller_family == 3) return "ZR";
    return "R2";
}

static bool controller_is_ps(Backend *b)
{
    return b && b->controller && b->controller_family == 2;
}

static bool confirm_cancel_swapped(Backend *b)
{
    bool swapped = g_map.swap_ab;
    if (controller_is_ps(b) && g_map.swap_ps) swapped = !swapped;
    return swapped;
}

const char *backend_button_confirm_label(Backend *b)
{
    bool ps = controller_is_ps(b);
    if (confirm_cancel_swapped(b)) return ps ? "○" : "B";
    return ps ? "×" : "A";
}

const char *backend_button_cancel_label(Backend *b)
{
    bool ps = controller_is_ps(b);
    if (confirm_cancel_swapped(b)) return ps ? "×" : "A";
    return ps ? "○" : "B";
}

const char *backend_button_west_label(Backend *b)
{
    bool ps = controller_is_ps(b);
    if (g_map.swap_xy) return ps ? "△" : "Y";
    return ps ? "□" : "X";
}

const char *backend_button_north_label(Backend *b)
{
    bool ps = controller_is_ps(b);
    if (g_map.swap_xy) return ps ? "□" : "X";
    return ps ? "△" : "Y";
}

const char *backend_start_label(Backend *b)
{
    if (!b || !b->controller) return "Start";
    if (b->controller_family == 1) return "Menu";
    if (b->controller_family == 2) return "Options";
    if (b->controller_family == 3) return "Plus";
    return "Start";
}

const char *backend_back_label(Backend *b)
{
    if (!b || !b->controller) return "Back";
    if (b->controller_family == 1) return "View";
    if (b->controller_family == 2) return "Create";
    if (b->controller_family == 3) return "Minus";
    return "Back";
}

const char *backend_guide_label(Backend *b)
{
    if (!b || !b->controller) return "Guide";
    if (b->controller_family == 1) return "Guide";
    if (b->controller_family == 2) return "PS";
    if (b->controller_family == 3) return "Home";
    return "Guide";
}

const char *backend_layout_name(Backend *b)
{
    if (!b || !b->controller) return "标准布局";
    if (b->controller_family == 1) return "Xbox 布局";
    if (b->controller_family == 2) return "PlayStation 布局";
    if (b->controller_family == 3) return "Switch 布局";
    return "标准布局";
}

int backend_controller_battery(Backend *b)
{
    if (!b->controller) return -1;
    SDL_Joystick *js = SDL_GameControllerGetJoystick(b->controller);
    SDL_JoystickPowerLevel lvl = SDL_JoystickCurrentPowerLevel(js);
    switch (lvl) {
        case SDL_JOYSTICK_POWER_EMPTY: return 2;
        case SDL_JOYSTICK_POWER_LOW: return 15;
        case SDL_JOYSTICK_POWER_MEDIUM: return 50;
        case SDL_JOYSTICK_POWER_FULL: return 100;
        default: return -1;
    }
}

void backend_shutdown(Backend *b)
{
    if (b->controller) SDL_GameControllerClose(b->controller);
    if (b->mum) taiji_mum_destroy((TaijiMum *)b->mum);
    if (b->framebuffer) free(b->framebuffer);
    if (b->window) SDL_DestroyWindow(b->window);
    SDL_Quit();
    memset(b, 0, sizeof(*b));
}

bool backend_save_bmp(Backend *b, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    int row = b->width * 3;
    int pad = (4 - (row % 4)) % 4;
    int size = 54 + (row + pad) * b->height;
    unsigned char hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = (unsigned char)(size); hdr[3] = (unsigned char)(size >> 8);
    hdr[4] = (unsigned char)(size >> 16); hdr[5] = (unsigned char)(size >> 24);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (unsigned char)(b->width); hdr[19] = (unsigned char)(b->width >> 8);
    hdr[20] = (unsigned char)(b->width >> 16); hdr[21] = (unsigned char)(b->width >> 24);
    hdr[22] = (unsigned char)(b->height); hdr[23] = (unsigned char)(b->height >> 8);
    hdr[24] = (unsigned char)(b->height >> 16); hdr[25] = (unsigned char)(b->height >> 24);
    hdr[26] = 1; hdr[28] = 24;
    hdr[34] = (unsigned char)((row + pad) * b->height);
    hdr[35] = (unsigned char)(((row + pad) * b->height) >> 8);
    hdr[36] = (unsigned char)(((row + pad) * b->height) >> 16);
    hdr[37] = (unsigned char)(((row + pad) * b->height) >> 24);
    fwrite(hdr, 1, 54, f);
    unsigned char *line = malloc((size_t)row + 4);
    memset(line, 0, (size_t)row + 4);
    for (int y = b->height - 1; y >= 0; y--) {
        for (int x = 0; x < b->width; x++) {
            uint32_t c = b->framebuffer[y * b->width + x];
            line[x * 3 + 0] = (unsigned char)(c & 0xFF);
            line[x * 3 + 1] = (unsigned char)((c >> 8) & 0xFF);
            line[x * 3 + 2] = (unsigned char)((c >> 16) & 0xFF);
        }
        fwrite(line, 1, (size_t)row + pad, f);
    }
    free(line);
    fclose(f);
    return true;
}
