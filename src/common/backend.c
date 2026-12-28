// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend.h"
#include <unistd.h>
#include <time.h>

/* GPU presenter bridge (src/main/present.cpp). */
extern bool present_create(SDL_Window *window, int width, int height,
                           char *error, size_t error_size);
extern void present_destroy(void);
extern const char *present_backend_name(void);
extern void present_resize(int width, int height);
extern void present_frame_regions(const uint32_t *fb, int width, int height,
                                  int stride, const int *rects, int count);
extern void present_set_focus_rect(int x, int y, int w, int h, int radius, int on);
extern bool present_focus_animating(void);
extern bool present_zoom_active(void);
extern bool present_slide_active(void);
extern bool present_page_slide_take_dirty(void);
static void note_activity(void);

#include "util.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* Provided by src/main/present.cpp: ask for SDL_WINDOW_VULKAN when the
 * configured presenter is Vulkan. */
extern bool present_wants_vulkan(void);
extern bool present_wants_software(void);

/* ── LVGL display plumbing ─────────────────────────────────────────────────── */

static uint32_t tick_cb(void)
{
    return SDL_GetTicks();
}

static int g_refresh_detected = 60;
static int g_refresh_limit;
static int g_refresh_effective = 60;
static bool g_renderer_vsync;
/* Environmental capture mode: render LVGL into the framebuffer without a GPU
 * presenter so TAIJI_SCREENSHOT works on machines with no usable GL/Vulkan
 * (CI, containers).  Never enabled in a normal user session. */
static bool g_headless_capture;

static void backend_add_dirty_rect(Backend *b, int x1, int y1, int x2, int y2)
{
    if (!b || b->overlay_full) return;
    for (int i = 0; i < b->dirty_rect_count; i++) {
        int *rc = b->dirty_rects[i];
        if (x1 <= rc[2] + 4 && x2 >= rc[0] - 4 &&
            y1 <= rc[3] + 4 && y2 >= rc[1] - 4) {
            if (x1 < rc[0]) rc[0] = x1;
            if (y1 < rc[1]) rc[1] = y1;
            if (x2 > rc[2]) rc[2] = x2;
            if (y2 > rc[3]) rc[3] = y2;
            /* Merge any other rects that now intersect the extended one. */
            for (int j = b->dirty_rect_count - 1; j >= 0 && j > i; j--) {
                int *o = b->dirty_rects[j];
                if (rc[0] <= o[2] + 4 && rc[2] >= o[0] - 4 &&
                    rc[1] <= o[3] + 4 && rc[3] >= o[1] - 4) {
                    if (o[0] < rc[0]) rc[0] = o[0];
                    if (o[1] < rc[1]) rc[1] = o[1];
                    if (o[2] > rc[2]) rc[2] = o[2];
                    if (o[3] > rc[3]) rc[3] = o[3];
                    if (j != b->dirty_rect_count - 1)
                        memcpy(b->dirty_rects[j],
                               b->dirty_rects[b->dirty_rect_count - 1],
                               sizeof(b->dirty_rects[0]));
                    b->dirty_rect_count--;
                    if (j < i) i--;
                }
            }
            return;
        }
    }
    if (b->dirty_rect_count < 8) {
        int *rc = b->dirty_rects[b->dirty_rect_count++];
        rc[0] = x1; rc[1] = y1; rc[2] = x2; rc[3] = y2;
        return;
    }
    /* More than 8 disjoint areas: merge into the last slot. */
    int *rc = b->dirty_rects[7];
    if (x1 < rc[0]) rc[0] = x1;
    if (y1 < rc[1]) rc[1] = y1;
    if (x2 > rc[2]) rc[2] = x2;
    if (y2 > rc[3]) rc[3] = y2;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    Backend *b = lv_display_get_user_data(disp);
    (void)px_map;
    if (!b) {
        lv_display_flush_ready(disp);
        return;
    }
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
            backend_add_dirty_rect(b, x1, y1, x2, y2);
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
        SDL_GetWindowSizeInPixels(b->window, &raw_w, &raw_h);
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
    if (!b) {
        data->point.x = 0;
        data->point.y = 0;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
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
/* Trigger axes as buttons.  Some pads (the Odin3's built-in Switch Pro clone
 * in particular) have no analog trigger axes at all; SDL synthesises them from
 * the ZL/ZR buttons and the very first report reads them as fully pressed.
 * That phantom edge used to open the control centre on every start.  An axis
 * that is already high at connect is marked stuck and cannot emit until it has
 * been seen released; real presses also have to hold for a few frames. */
static uint32_t g_lt_down_ms, g_rt_down_ms;
static bool g_lt_stuck, g_rt_stuck;
static bool g_trig_grace_pending;
static bool g_trig_grace_logged;
static uint32_t g_trig_grace_until;
static int g_trig_dbg_lt = -1, g_trig_dbg_rt = -1;
#define TRIG_DOWN 18000
#define TRIG_UP   14000
#define TRIG_HOLD_MS 90
/* Some pads take over a second after SDL opens them before the first real
 * HID report arrives (the initial poll reads 0, then a phantom all-pressed
 * report); cover that whole window. */
#define TRIG_GRACE_MS 2500
static int g_nav_dir;
static uint32_t g_nav_next;
static int g_stick_dir;
static int g_stick_axis;
static float g_stick_mag;
static int g_stick_candidate;
static uint32_t g_stick_candidate_since;
static int g_kbd_dir;

static void emit(Backend *b, InputAction a, const char *text)
{
    taiji_debug_log("emit action=%d text=%s", (int)a, text ? text : "");
    if (b->input_cb) b->input_cb(b->input_userdata, a, text);
}

static void open_controller(Backend *b, int index)
{
    if (b->controller) return;
    if (!SDL_IsGameController(index)) return;
    b->controller = SDL_GameControllerOpen(index);
    if (!b->controller) return;
    SDL_Joystick *js = SDL_GameControllerGetJoystick(b->controller);
    if (!js) {
        SDL_GameControllerClose(b->controller);
        b->controller = NULL;
        return;
    }
    b->controller_id = SDL_JoystickInstanceID(js);
    const char *name = SDL_GameControllerName(b->controller);
    snprintf(b->controller_name, sizeof(b->controller_name), "%s", name ? name : "Gamepad");
    b->controller_family = 0;
#if SDL_VERSION_ATLEAST(2, 0, 12)
    Uint16 vendor = SDL_GameControllerGetVendor(b->controller);
    if (vendor == 0x045e) b->controller_family = 1;
    else if (vendor == 0x054c) b->controller_family = 2;
    else if (vendor == 0x057e) b->controller_family = 3;
    /* SDL's built-in Switch Pro mapping expects a capture button in the raw
     * evdev button list, but the kernel exposes capture as KEY_RECORD (below
     * BTN_MISC) so SDL skips it and every later button is shifted by one:
     * L->L3, ZL->R, ZR->ZL, Minus->ZR, Plus->Minus, Home->Plus, etc.
     * Install the exact evdev layout for the Nintendo Switch Pro controller
     * (we force evdev for all apps so hotkeyd's EVIOCGRAB works). */
    Uint16 product = SDL_GameControllerGetProduct(b->controller);
    if (vendor == 0x057e && product == 0x2009) {
        SDL_GUID guid = SDL_GetGamepadGUIDForID(b->controller_id);
        char gs[64] = {0};
        SDL_GUIDToString(guid, gs, sizeof(gs));
        char map[768];
        snprintf(map, sizeof(map),
                 "%s,Nintendo Switch Pro Controller,"
                 "a:b0,b:b1,x:b3,y:b2,back:b8,start:b9,guide:b10,"
                 "leftshoulder:b4,rightshoulder:b5,"
                 "lefttrigger:b6,righttrigger:b7,"
                 "leftstick:b11,rightstick:b12,"
                 "leftx:a0,lefty:a1,rightx:a2,righty:a3,"
                 "dpup:h0.1,dpleft:h0.8,dpdown:h0.4,dpright:h0.2",
                 gs);
        if (!SDL_SetGamepadMapping(b->controller_id, map))
            fprintf(stderr, "[taiji] switch pro mapping override failed: %s\n",
                    SDL_GetError());
    }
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
    /* Verification-only override: render another family's hint set even when
     * the connected pad is a Switch Pro.  It changes labels/badges only; the
     * physical SDL button mapping stays untouched. */
    {
        const char *pk = getenv("TAIJI_PAD_KIND");
        if (pk && *pk) {
            if (strcmp(pk, "xbox") == 0) b->controller_family = 1;
            else if (strcmp(pk, "ps") == 0) b->controller_family = 2;
            else if (strcmp(pk, "switch") == 0) b->controller_family = 3;
            else if (strcmp(pk, "generic") == 0) b->controller_family = 0;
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
    b->lock_raw_lt_down = g_trig_lt > TRIG_DOWN;
    b->lock_raw_rt_down = g_trig_rt > TRIG_DOWN;
    g_lt_held = g_rt_held = false;
    g_lt_down_ms = g_rt_down_ms = 0;
    g_lt_stuck = g_rt_stuck = false;
    g_trig_grace_pending = true;
    g_trig_grace_logged = false;
    g_nav_dir = 0;
    g_stick_dir = 0;
    g_stick_axis = 0;
    g_stick_mag = 0;
    g_stick_candidate = 0;
    g_stick_candidate_since = 0;
    g_kbd_dir = 0;
    SDL_SetGamepadEventsEnabled(true);
    fprintf(stderr, "[taiji] controller connected: %s\n", b->controller_name);
}

static void close_controller(Backend *b, SDL_JoystickID id)
{
    if (!b || !b->controller) return;
    if (b->controller_id == id) {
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
        b->lock_raw_lt_down = false;
        b->lock_raw_rt_down = false;
        g_lt_held = g_rt_held = false;
        g_nav_dir = 0;
        g_stick_dir = 0;
        g_stick_axis = 0;
        g_stick_mag = 0;
        g_stick_candidate = 0;
        g_stick_candidate_since = 0;
        g_kbd_dir = 0;
    }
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
    /* SDL3's positional gamepad labels are mirrored on the Switch Pro
     * controller: its printed A/B and X/Y are opposite the SDL positions. */
    if (b->controller_family == 3) {
        if (button == SDL_CONTROLLER_BUTTON_A) button = SDL_CONTROLLER_BUTTON_B;
        else if (button == SDL_CONTROLLER_BUTTON_B) button = SDL_CONTROLLER_BUTTON_A;
        else if (button == SDL_CONTROLLER_BUTTON_X) button = SDL_CONTROLLER_BUTTON_Y;
        else if (button == SDL_CONTROLLER_BUTTON_Y) button = SDL_CONTROLLER_BUTTON_X;
    }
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
        return;
    }
    if ((int32_t)(now - g_nav_next) >= 0) {
        g_nav_next = now + repeat_ms;
        taiji_debug_log("nav %s (repeat)", dir_name(dir));
        emit(b, (InputAction)dir, NULL);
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

    /* Triggers (L2/R2).  A press must hold for TRIG_HOLD_MS, and an axis that
     * was already high at connect stays ignored until it is released once. */
    if (g_trig_lt != g_trig_dbg_lt || g_trig_rt != g_trig_dbg_rt) {
        g_trig_dbg_lt = g_trig_lt;
        g_trig_dbg_rt = g_trig_rt;
        taiji_debug_log("trigger raw lt=%d rt=%d", g_trig_lt, g_trig_rt);
    }
    /* Right after a pad starts reporting, some pads (Odin3's built-in Switch
     * Pro clone) send an axis state that is already fully pressed and stays
     * that way.  Watch the first TRIG_GRACE_MS from the first report: an axis
     * still high when the window ends is latched as stuck and ignored until
     * it is seen released, so the phantom burst never opens the control
     * centre while real presses still work after a release. */
    if (g_trig_grace_pending) {
        g_trig_grace_pending = false;
        g_trig_grace_until = now + TRIG_GRACE_MS;
    }
    if ((int32_t)(now - g_trig_grace_until) < 0) {
        g_lt_stuck = g_trig_lt > TRIG_UP;
        g_rt_stuck = g_trig_rt > TRIG_UP;
        g_lt_held = g_trig_lt > TRIG_UP;
        g_rt_held = g_trig_rt > TRIG_UP;
        g_lt_down_ms = g_rt_down_ms = 0;
        if ((g_lt_stuck || g_rt_stuck) && !g_trig_grace_logged) {
            g_trig_grace_logged = true;
            taiji_debug_log("trigger stuck at connect lt=%d rt=%d",
                            g_trig_lt, g_trig_rt);
        }
    } else {
        if (g_trig_lt < TRIG_UP) {
            g_lt_held = false;
            g_lt_down_ms = 0;
            if (g_lt_stuck) { g_lt_stuck = false; taiji_debug_log("trigger LT armed"); }
        } else if (g_trig_lt > TRIG_DOWN && !g_lt_stuck) {
            if (!g_lt_down_ms) g_lt_down_ms = now ? now : 1;
            if (!g_lt_held && now - g_lt_down_ms >= TRIG_HOLD_MS) {
                taiji_debug_log("trigger LT");
                emit(b, IN_LT, NULL);
                g_lt_held = true;
            }
        }
        if (g_trig_rt < TRIG_UP) {
            g_rt_held = false;
            g_rt_down_ms = 0;
            if (g_rt_stuck) { g_rt_stuck = false; taiji_debug_log("trigger RT armed"); }
        } else if (g_trig_rt > TRIG_DOWN && !g_rt_stuck) {
            if (!g_rt_down_ms) g_rt_down_ms = now ? now : 1;
            if (!g_rt_held && now - g_rt_down_ms >= TRIG_HOLD_MS) {
                taiji_debug_log("trigger RT");
                emit(b, IN_RT, NULL);
                g_rt_held = true;
            }
        }
    }

    /* Physical B / Circle (or printed B on a Nintendo pad).  Emit this
     * before the mapped face-button action.  The positional label mapping
     * below already handles the Odin's Switch-profile virtual pad. */
    int phys_back_btn = b->controller_family == 3
                            ? SDL_CONTROLLER_BUTTON_A
                            : SDL_CONTROLLER_BUTTON_B;
    if (button_edge(phys_back_btn)) emit(b, IN_PAD_BACK, NULL);

    /* Menu/action buttons: one action per physical press.  The physical back
     * button already emitted IN_PAD_BACK above; emitting its mapped action too
     * sent a second cancel (or, with swap_ab, a confirm) for the same press,
     * so one B closed the dialog and the next went to the page underneath. */
    int face_btns[4] = {
        SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B,
        SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y
    };
    for (int i = 0; i < 4; i++) {
        if (face_btns[i] == phys_back_btn) continue;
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
    const bool *ks = SDL_GetKeyboardState(NULL);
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
        case SDLK_AUDIOMUTE: emit(b, IN_VOLUME_MUTE, NULL); break;
        case SDLK_q:
            if (SDL_GetModState() & KMOD_CTRL) emit(b, IN_QUIT, NULL);
            break;
        case SDLK_x: emit(b, IN_X, NULL); break;
        case SDLK_y: emit(b, IN_Y, NULL); break;
        case SDLK_TAB: emit(b, (SDL_GetModState() & KMOD_SHIFT) ? IN_LB : IN_RB, NULL); break;
        case SDLK_LEFTBRACKET: emit(b, IN_LB, NULL); break;
        case SDLK_RIGHTBRACKET: emit(b, IN_RB, NULL); break;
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
    if (!b) return;
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        note_activity();
        switch (e.type) {
            case SDL_EVENT_QUIT:
                b->running = false;
                emit(b, IN_QUIT, NULL);
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                b->running = false;
                break;
            case SDL_EVENT_WINDOW_RESIZED:
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
                int nw = 0, nh = 0;
                backend_output_size(b, &nw, &nh);
                if (nw > 0 && nh > 0) backend_apply_size(b, nw, nh);
                break;
            }
            case SDL_EVENT_KEY_DOWN:
                handle_key(b, e.key.key, true);
                break;
            case SDL_EVENT_TEXT_INPUT:
                if (e.text.text[0]) emit(b, IN_TEXT, e.text.text);
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (e.motion.which == SDL_TOUCH_MOUSEID) break;
                /* The GL path has no SDL_Renderer logical size; map window
                 * coordinates into the (possibly reduced) render target. */
                { int mx, my; map_mouse_to_render(b, (int)e.motion.x, (int)e.motion.y, &mx, &my);
                  b->mouse_x = mx; b->mouse_y = my; }
                b->mouse_last = SDL_GetTicks();
                b->mouse_seen = true;
                if (getenv("TAIJI_MOUSE_DEBUG"))
                    fprintf(stderr, "[mouse] move %d,%d\n", (int)e.motion.x, (int)e.motion.y);
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (e.button.which == SDL_TOUCH_MOUSEID) break;
                if (e.button.button == SDL_BUTTON_LEFT) {
                    int mx, my;
                    map_mouse_to_render(b, (int)e.button.x, (int)e.button.y, &mx, &my);
                    b->mouse_x = mx;
                    b->mouse_y = my;
                    b->mouse_down = true;
                    b->mouse_pressed = true;
                    if (getenv("TAIJI_MOUSE_DEBUG"))
                        fprintf(stderr, "[mouse] down %d,%d\n", (int)e.button.x, (int)e.button.y);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.which == SDL_TOUCH_MOUSEID) break;
                if (e.button.button == SDL_BUTTON_LEFT) {
                    int mx, my;
                    map_mouse_to_render(b, (int)e.button.x, (int)e.button.y, &mx, &my);
                    b->mouse_x = mx;
                    b->mouse_y = my;
                    b->mouse_down = false;
                    b->mouse_released = true;
                    if (getenv("TAIJI_MOUSE_DEBUG"))
                        fprintf(stderr, "[mouse] up %d,%d\n", (int)e.button.x, (int)e.button.y);
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (e.wheel.y > 0) emit(b, IN_SCROLL_UP, NULL);
                else if (e.wheel.y < 0) emit(b, IN_SCROLL_DOWN, NULL);
                break;
            case SDL_EVENT_FINGER_DOWN:
                handle_touch(b, &e.tfinger, true, false);
                break;
            case SDL_EVENT_FINGER_MOTION:
                handle_touch(b, &e.tfinger, false, false);
                break;
            case SDL_EVENT_FINGER_UP:
                handle_touch(b, &e.tfinger, false, true);
                break;
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                if (e.gaxis.which != b->controller_id) break;
                if (e.gaxis.axis == SDL_CONTROLLER_AXIS_LEFTX)
                    g_axis_x = (float)e.gaxis.value / 32767.0f;
                else if (e.gaxis.axis == SDL_CONTROLLER_AXIS_LEFTY)
                    g_axis_y = (float)e.gaxis.value / 32767.0f;
                else if (e.gaxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
                    g_trig_lt = e.gaxis.value;
                    if (b->lock_input_cb) {
                        bool down = b->lock_raw_lt_down;
                        if (g_trig_lt > TRIG_DOWN) down = true;
                        else if (g_trig_lt < TRIG_UP) down = false;
                        if (down != b->lock_raw_lt_down) {
                            b->lock_raw_lt_down = down;
                            b->lock_input_cb(b->lock_input_userdata,
                                             BACKEND_RAW_BTN_LT, down);
                        }
                    }
                } else if (e.gaxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
                    g_trig_rt = e.gaxis.value;
                    if (b->lock_input_cb) {
                        bool down = b->lock_raw_rt_down;
                        if (g_trig_rt > TRIG_DOWN) down = true;
                        else if (g_trig_rt < TRIG_UP) down = false;
                        if (down != b->lock_raw_rt_down) {
                            b->lock_raw_rt_down = down;
                            b->lock_input_cb(b->lock_input_userdata,
                                             BACKEND_RAW_BTN_RT, down);
                        }
                    }
                }
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                open_controller(b, e.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                close_controller(b, e.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            case SDL_EVENT_GAMEPAD_BUTTON_UP: {
                if (e.gbutton.which != b->controller_id) break;
                int btn = e.gbutton.button;
                bool btn_down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                if (btn >= 0 && btn < NAV_BTN_COUNT)
                    g_btn_cur[btn] = btn_down;
                if (b->lock_input_cb && btn >= 0)
                    b->lock_input_cb(b->lock_input_userdata, btn, btn_down);
                break;
            }
            default: break;
        }
    }

    process_gamepad(b);
}

void backend_text_input(bool enabled)
{
    if (enabled) SDL_StartTextInput(SDL_GetKeyboardFocus());
    else SDL_StopTextInput(SDL_GetKeyboardFocus());
}

/* ── Init / present / shutdown ─────────────────────────────────────────────── */

static float g_render_scale = 1.0f;
static bool g_focus_on;
static uint32_t g_active_until;
static void note_activity(void) { g_active_until = SDL_GetTicks() + 1500u; }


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
    /* Controller input must stay on evdev: taiji-hotkeyd grabs the evdev node
     * during capture-hold brightness adjustment, and SDL's HIDAPI backend
     * would bypass the grab via hidraw. */
    setenv("SDL_JOYSTICK_HIDAPI", "0", 1);
    {
        bool sdl_ok = false;
        for (int attempt = 0; attempt < 40; attempt++) {
            if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER |
                         SDL_INIT_EVENTS)) {
                sdl_ok = true;
                break;
            }
            SDL_Delay(100);
        }
        if (!sdl_ok) {
            fprintf(stderr, "[taiji] SDL_Init failed: %s\n", SDL_GetError());
            return false;
        }
    }
    SDL_StopTextInput(SDL_GetKeyboardFocus());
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
    {
        const char *hc = getenv("TGD_CAPTURE_HEADLESS");
        g_headless_capture = hc && *hc == '1';
    }
    SDL_WindowFlags wflags = SDL_WINDOW_TRANSPARENT | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (g_headless_capture) wflags |= SDL_WINDOW_HIDDEN;
    else {
        wflags |= SDL_WINDOW_RESIZABLE;
        if (present_wants_vulkan()) wflags |= SDL_WINDOW_VULKAN;
        else if (!present_wants_software()) wflags |= SDL_WINDOW_OPENGL;
    }
    b->window = SDL_CreateWindow("太极 / Taiji", win_w, win_h, wflags);
    if (!b->window) {
        fprintf(stderr, "[taiji] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return false;
    }
    {
        int di = SDL_GetWindowDisplayIndex(b->window);
        g_refresh_detected = 60;
        const SDL_DisplayMode *dm = di >= 0 ? SDL_GetCurrentDisplayMode(di) : NULL;
        if (dm && dm->refresh_rate > 0) g_refresh_detected = (int)dm->refresh_rate;
        g_refresh_effective = g_refresh_limit > 0 ? g_refresh_limit
                                                  : g_refresh_detected;
        fprintf(stderr, "[taiji] display refresh: %d Hz (limit %d)\n",
                g_refresh_detected, g_refresh_limit);
    }
    SDL_SetWindowRelativeMouseMode(b->window, false);
    SDL_SetWindowMouseGrab(b->window, false);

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

    if (!g_headless_capture) {
        char err[256] = "";
        if (!present_create(b->window, b->render_width, b->render_height,
                            err, sizeof(err))) {
            fprintf(stderr, "[taiji] presenter init failed: %s\n",
                    err[0] ? err : "unknown");
            SDL_DestroyWindow(b->window);
            b->window = NULL;
            SDL_Quit();
            return false;
        }
        fprintf(stderr, "[taiji] GPU presenter: %s\n", present_backend_name());
    }
    SDL_GL_SetSwapInterval(1);
    g_renderer_vsync = true;

    size_t fb_bytes = (size_t)b->width * (size_t)b->height * 4u;
    b->framebuffer = (uint32_t *)malloc(fb_bytes);
    if (!b->framebuffer) {
        fprintf(stderr, "[taiji] framebuffer allocation failed\n");
        if (!g_headless_capture) present_destroy();
        if (b->window) SDL_DestroyWindow(b->window);
        b->window = NULL;
        SDL_Quit();
        return false;
    }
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
    /* Poll the pointer at display rate (120 Hz), not LVGL's default 30 Hz
     * timer, so drags track the finger every frame like Android/iOS. */
    if (g_refresh_effective > 0) {
        lv_timer_t *pt = lv_indev_get_read_timer(b->pointer);
        if (pt) lv_timer_set_period(pt, (uint32_t)(1000 / g_refresh_effective));
    }
    /* Android-like touch slop: a finger tap wobbles a few pixels.  Keep it a
     * click instead of turning it into a scroll. */
    lv_indev_set_scroll_limit(b->pointer, 10);
    /* Exponential fling deceleration tuned for 8 ms polling (~0.25%/ms like
     * the normal iOS/mobile scroll curve). */
    lv_indev_set_scroll_throw(b->pointer, 3);

    /* Open already connected controllers. */
    {
        int njs = 0;
        SDL_JoystickID *ids = SDL_GetJoysticks(&njs);
        for (int i = 0; i < njs; i++)
            if (SDL_IsGamepad(ids[i])) { open_controller(b, ids[i]); break; }
        SDL_free(ids);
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
        size_t fb_bytes = (size_t)w * (size_t)h * 4u;
        uint32_t *fb = (uint32_t *)malloc(fb_bytes);
        if (!fb) return;
        memset(fb, 0, fb_bytes);
        uint32_t *old = b->framebuffer;
        b->framebuffer = fb;
        b->width = w;
        b->height = h;
        /* A new framebuffer is all zeros: the overlay texture must be replaced
         * completely on the next present. */
        b->overlay_full = true;
        b->overlay_dirty = true;
        b->dirty_rect_count = 0;
        b->dirty_x1 = 0;
        b->dirty_y1 = 0;
        b->dirty_x2 = w - 1;
        b->dirty_y2 = h - 1;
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
        if (!g_headless_capture) present_resize(rw, rh);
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

void backend_set_focus_rect(Backend *b, int x, int y, int w, int h, int radius, bool on)
{
    /* ui_tick pushes the same focus rect every frame; only a real change
     * needs a new present so an idle page can drop to zero frames. */
    static int lx = -99999, ly = -99999, lw = -1, lh = -1, lr = -1;
    static bool lon;
    if (x == lx && y == ly && w == lw && h == lh && radius == lr && on == lon) {
        return;
    }
    lx = x; ly = y; lw = w; lh = h; lr = radius; lon = on;
    g_focus_on = on;
    note_activity();
    present_set_focus_rect(x, y, w, h, radius, on ? 1 : 0);
    if (b) b->needs_present = true;
}

void backend_request_full_redraw(Backend *b)
{
    if (!b || !b->framebuffer || b->width <= 0 || b->height <= 0) return;
    b->overlay_full = true;
    b->overlay_dirty = true;
    b->dirty_rect_count = 0;
    b->dirty_x1 = 0;
    b->dirty_y1 = 0;
    b->dirty_x2 = b->width - 1;
    b->dirty_y2 = b->height - 1;
    b->needs_present = true;
}

/* Transparent screens never repaint their background, so widgets from the
 * previous screen survive in the framebuffer and show through the new page.
 * Clear it before a full page rebuild. */
void backend_clear_frame(Backend *b)
{
    if (!b || !b->framebuffer || b->width <= 0 || b->height <= 0) return;
    memset(b->framebuffer, 0,
           (size_t)b->width * (size_t)b->height * sizeof(uint32_t));
    backend_request_full_redraw(b);
}

void backend_set_lock_input(Backend *b, BackendLockInputCb cb, void *userdata)
{
    if (!b) return;
    b->lock_input_cb = cb;
    b->lock_input_userdata = userdata;
}

void backend_set_pre_present(Backend *b, BackendPrePresentCb cb, void *userdata)
{
    if (!b) return;
    b->pre_present_cb = cb;
    b->pre_present_userdata = userdata;
}

void backend_present(Backend *b)
{
    if (!b) return;
    if (!b->framebuffer || b->width <= 0 || b->height <= 0) return;
    /* Presenter glass quads are consumed once per frame by the presenter.
     * Any present outside the main loop (navigation/paging immediate
     * presents) must push the current quad list again, otherwise that frame
     * is drawn with no glass and the panels blink out. */
    if (b->pre_present_cb) b->pre_present_cb(b->pre_present_userdata);

    /* Always commit one frame per loop iteration. Sparse commits make the
     * 120 Hz compositor schedule frames badly on this panel (the UI visibly
     * "jumps" / redraws at random), so the cadence stays fixed. The savings
     * come from what a frame costs, not from skipping frames:
     *   - only the damaged overlay rect is uploaded;
     *   - flat data pages skip the bloom chain. */
    /* The rainbow focus ring is drawn by the presenter; keep it flowing at
     * ~30 fps while a focus exists (smooth enough for a 2.4 s hue cycle) and
     * drop to zero frames when no focus is shown. */
    static uint32_t last_ring_present;
    static uint32_t last_zoom_present;
    bool ring = false;
    uint32_t now_ms = SDL_GetTicks();
    bool zoom = present_zoom_active() || present_slide_active();
    /* Match the control-centre frame pacing while the focus frame is sliding;
     * idle ring updates stay at ~30 fps.  The presenter-drawn zoom quad runs
     * at the same 120 Hz cadence without any LVGL redraw. */
    uint32_t ring_interval = (present_focus_animating() || zoom) ? 8u : 33u;
    if (g_focus_on && now_ms - last_ring_present >= ring_interval) {
        last_ring_present = now_ms;
        ring = true;
    }
    bool zoom_frame = false;
    if (zoom && (!last_zoom_present || now_ms - last_zoom_present >= 8u)) {
        last_zoom_present = now_ms;
        zoom_frame = true;
    }
    bool page_slide_frame = present_page_slide_take_dirty();
    bool visual = b->needs_present || b->overlay_full || b->overlay_dirty ||
                  ring || zoom_frame || page_slide_frame;
    b->needs_present = false;
    if (!g_headless_capture) {
        /* Upload only the damaged rect; rw/rh == 0 means nothing changed.
         * A fully static page presents no frame at all, so the compositor and
         * panel can idle (adaptive refresh) instead of burning 120 fps. */
        int rects[8 * 4];
        int nrects = 0;
        if (b->overlay_full) {
            rects[0] = 0; rects[1] = 0;
            rects[2] = b->width; rects[3] = b->height;
            nrects = 1;
        } else if (b->overlay_dirty) {
            if (b->dirty_rect_count > 0) {
                for (int i = 0; i < b->dirty_rect_count; i++) {
                    int *rc = b->dirty_rects[i];
                    rects[nrects * 4 + 0] = rc[0];
                    rects[nrects * 4 + 1] = rc[1];
                    rects[nrects * 4 + 2] = rc[2] - rc[0] + 1;
                    rects[nrects * 4 + 3] = rc[3] - rc[1] + 1;
                    nrects++;
                }
            } else {
                rects[0] = b->dirty_x1;
                rects[1] = b->dirty_y1;
                rects[2] = b->dirty_x2 - b->dirty_x1 + 1;
                rects[3] = b->dirty_y2 - b->dirty_y1 + 1;
                nrects = 1;
            }
        }
        if (visual) {
            /* Keep continuous presentation at the panel refresh cadence even
             * when SDL/EGL swap returns early after a short frame; otherwise
             * two commits can land in one refresh and the next one misses a
             * whole vblank (visible 12-17 ms judder). */
            static uint64_t pacer_last_ns;
            int pacer_hz = g_refresh_limit > 0 ? g_refresh_limit
                                               : g_refresh_detected;
            if (pacer_hz > 0 && pacer_hz <= 500 &&
                g_refresh_limit == 0) {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                uint64_t now_ns =
                    (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
                uint64_t interval_ns = 1000000000ull / (uint64_t)pacer_hz;
                if (pacer_last_ns && now_ns > pacer_last_ns) {
                    uint64_t elapsed = now_ns - pacer_last_ns;
                    if (elapsed < interval_ns) {
                        uint64_t wait_ns = interval_ns - elapsed;
                        if (wait_ns > 120000ull) {
                            struct timespec ws = {
                                (time_t)(wait_ns / 1000000000ull),
                                (long)(wait_ns % 1000000000ull)
                            };
                            while (nanosleep(&ws, &ws) != 0) {}
                            clock_gettime(CLOCK_MONOTONIC, &ts);
                            now_ns = (uint64_t)ts.tv_sec * 1000000000ull +
                                     (uint64_t)ts.tv_nsec;
                        }
                    }
                }
                pacer_last_ns = now_ns;
            }
            present_frame_regions(b->framebuffer, b->width, b->height,
                                  b->width, rects, nrects);
            if (getenv("TAJI_FRAME_DEBUG")) {
                static uint32_t pc;
                pc++;
                static uint32_t pl;
                uint32_t pn = SDL_GetTicks();
                if (pl == 0) pl = pn;
                else if (pn - pl >= 1000) {
                    fprintf(stderr, "[present] %u fps\n", pc * 1000u / (pn - pl));
                    pc = 0; pl = pn;
                }
            }
        } else {
            /* Nothing changed: pace the loop without touching the GPU. */
            SDL_Delay(4);
        }
    }
    b->overlay_dirty = false;
    b->overlay_full = false;
    b->dirty_rect_count = 0;
    if (getenv("TAJI_FRAME_DEBUG")) {
        static uint32_t dbg_last, dbg_frames;
        uint32_t now = SDL_GetTicks();
        dbg_frames++;
        if (dbg_last == 0) dbg_last = now;
        else if (now - dbg_last >= 1000) {
            fprintf(stderr, "[frame] %u fps (%.1f ms)\n",
                    dbg_frames * 1000u / (now - dbg_last),
                    (double)(now - dbg_last) / (double)dbg_frames);
            dbg_last = now;
            dbg_frames = 0;
        }
    }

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
    if (hz < 0 || hz > 500) hz = 0;
    g_refresh_limit = hz;
    g_refresh_effective = g_refresh_limit > 0 ? g_refresh_limit
                                              : g_refresh_detected;
    if (b && b->display) {
        lv_timer_t *rt = lv_display_get_refr_timer(b->display);
        if (rt && g_refresh_effective > 0)
            lv_timer_set_period(rt, (uint32_t)(1000 / g_refresh_effective));
    }
    if (b && b->pointer && g_refresh_effective > 0) {
        lv_timer_t *pt = lv_indev_get_read_timer(b->pointer);
        if (pt) lv_timer_set_period(pt, (uint32_t)(1000 / g_refresh_effective));
    }
    fprintf(stderr, "[taiji] refresh limit: %d Hz (effective %d)\n",
            g_refresh_limit, g_refresh_effective);
}

void backend_toggle_fullscreen(Backend *b)
{
    if (!b || !b->window) return;
    b->fullscreen = !b->fullscreen;
    SDL_SetWindowFullscreen(b->window, b->fullscreen ? SDL_WINDOW_FULLSCREEN : 0);
    backend_refresh_size(b);
    if (b->renderer)
        SDL_SetRenderLogicalPresentation(b->renderer, b->width, b->height, SDL_LOGICAL_PRESENTATION_LETTERBOX);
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
    return (b && b->controller) ? b->controller_name : NULL;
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
    if (b->controller_family == 3) return "+";
    return "Start";
}

const char *backend_back_label(Backend *b)
{
    if (!b || !b->controller) return "Back";
    if (b->controller_family == 1) return "View";
    if (b->controller_family == 2) return "Create";
    if (b->controller_family == 3) return "-";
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
    if (!b || !b->controller) return -1;
    SDL_Joystick *js = SDL_GameControllerGetJoystick(b->controller);
    if (!js) return -1;
    int pct = -1;
    SDL_GetJoystickPowerInfo(js, &pct);
    return pct;
}

void backend_shutdown(Backend *b)
{
    if (!b) return;
    /* Idempotent: a failed/partial init must not tear down the presenter or
     * SDL twice. */
    if (!b->window && !b->framebuffer) return;
    if (b->controller) SDL_GameControllerClose(b->controller);
    b->controller = NULL;
    if (!g_headless_capture) present_destroy();
    if (b->framebuffer) free(b->framebuffer);
    b->framebuffer = NULL;
    if (b->window) SDL_DestroyWindow(b->window);
    b->window = NULL;
    SDL_Quit();
    memset(b, 0, sizeof(*b));
}

bool backend_save_bmp(Backend *b, const char *path)
{
    if (!b || !path || !b->framebuffer || b->width <= 0 || b->height <= 0)
        return false;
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
    if (!line) {
        fclose(f);
        return false;
    }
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
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}
