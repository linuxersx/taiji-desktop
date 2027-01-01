// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include <stdarg.h>
#ifdef __linux__
#include <malloc.h>
#endif
#include "pad_hints.h"
#include "app.h"
#include "present_glass.h"
#include "glass_backend.h"
#include "ui_glass_backdrop.h"
#include "layout.h"
#include "layout_home_util.h"
#include "external_osk.h"
#include "editor.h"
#include "smb_share.h"
#include "catalog.h"
#include "desktop.h"
#include "desktop_watch.h"
#include "theme.h"
#include "i18n.h"
#include "system_locale.h"
#include "system_brightness.h"
#include "theme_auto.h"
#include "libretro.h"
#include "user_avatar.h"
#include "power_lock_client.h"
#include "screen_power.h"
#include "gamepad_profile.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>

static void modal_app_input(App *app, InputAction action);
static void launch_external_entry(App *app, AppEntry *entry);
static void app_ssh_service_start(App *app);
static void app_auto_off_note_activity(App *app);
static void app_auto_screen_off_begin(App *app);
static void app_auto_screen_off_tick(App *app);
static void test_idle_expire_cb(lv_timer_t *t);
static void control_volume_pane_input(App *app, InputAction action);
static void app_control_set_fan(App *app, int pct);
static void app_control_toggle_fan(App *app);
static void app_control_toggle_fan_persist(App *app);
static bool app_layout_is_iisu(void);
static bool app_layout_is_switch(void);

/* Move the app-grid focus one row up/down by geometry: pick the card in the
 * next row whose horizontal centre is closest to the current one.  Independent
 * of how many columns the layout ended up with. */
static int app_focus_vertical(App *app, int dir)
{
    int n = app->ui.app_card_count;
    if (n <= 0 || app->app_focus < 0 || app->app_focus >= n) return -1;
    lv_obj_t *cur = app->ui.app_cards[app->app_focus];
    if (!cur) return -1;
    lv_area_t ca;
    lv_obj_get_coords(cur, &ca);
    int cx = (ca.x1 + ca.x2) / 2;
    int best = -1, best_dy = 0, best_dx = 0;
    for (int i = 0; i < n; i++) {
        lv_obj_t *c = app->ui.app_cards[i];
        if (!c || i == app->app_focus) continue;
        lv_area_t oa;
        lv_obj_get_coords(c, &oa);
        int dy = dir > 0 ? (oa.y1 - ca.y1) : (ca.y1 - oa.y1);
        if (dy <= 2) continue;
        int dx = (oa.x1 + oa.x2) / 2 - cx;
        if (dx < 0) dx = -dx;
        if (best < 0 || dy < best_dy || (dy == best_dy && dx < best_dx)) {
            best = i; best_dy = dy; best_dx = dx;
        }
    }
    return best;
}

static void input_apps(App *app, InputAction action);
static void app_home_clamp(App *app);
static void preview_side_page(App *app, int index);
static void side_preview_cancel(void);
static void spawn_detached(const char *const argv[]);
static void control_light_pane_input(App *app, InputAction action);
static void control_light_open_settings(App *app);
static int nav_index_for_screen(App *app);
static Screen nav_screen_at(App *app, int index);
static const int k_ui_scale_steps[] = {
    100, 125, 150, 175, 200, 225, 250, 275, 300
};
#define UI_SCALE_STEP_COUNT ((int)(sizeof(k_ui_scale_steps) / sizeof(k_ui_scale_steps[0])))

int app_ui_scale_values(int *out, int cap, int max)
{
    int n = 0;
    for (int i = 0; i < UI_SCALE_STEP_COUNT; i++) {
        if (k_ui_scale_steps[i] > max) break;
        if (out && n < cap) out[n] = k_ui_scale_steps[i];
        n++;
    }
    if (out && n > cap) n = cap;
    return n;
}

static void app_apply_system_scale(App *app);
static void app_desktop_scan_start(App *app, bool notify);
static void volume_osd_hide(void);
static int app_tasks_scan(App *app, char *oldest_id, size_t oldest_size);

/* Async-signal-safe volume requests from the sway/global hotkey binding. */
static volatile sig_atomic_t g_volume_signal = 0;

static void on_volume_signal(int sig)
{
    if (sig == SIGUSR1) g_volume_signal = 1;
    else if (sig == SIGUSR2) g_volume_signal = 2;
    else if (sig == SIGHUP) g_volume_signal = 3;
}

/* Cache the current Taiji frame before a new app covers it.  This is what the
 * "Taiji" card in the multitask overview shows later. */
static void app_capture_self_preview(void)
{
    const char *env = getenv("TAIJI_CAPTURE_HELPER");
    char *path = env && *env ? xstrdup(env)
                             : xstrdup("/usr/libexec/taiji/taiji-capture");
    if (access(path, X_OK) != 0) {
        free(path);
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl(path, path, "--self", (char *)NULL);
        _exit(127);
    }
    free(path);
    if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
}

/* Non-blocking variant used when the Guide button goes down before the long
 * press threshold: the compositor snapshot finishes long before the overview
 * opens, so the shrink transition always starts from the current screen. */
static void app_capture_self_preview_async(void)
{
    const char *env = getenv("TAIJI_CAPTURE_HELPER");
    char *path = env && *env ? xstrdup(env)
                             : xstrdup("/usr/libexec/taiji/taiji-capture");
    if (access(path, X_OK) != 0) {
        free(path);
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl(path, path, "--self", (char *)NULL);
        _exit(127);
    }
    free(path);
}

static uint32_t g_last_input_ms;
static int64_t g_modal_cancel_guard_ms;
static bool g_input_fresh;
static bool input_recent(uint32_t ms)
{
    return g_last_input_ms && (uint32_t)(lv_tick_get() - g_last_input_ms) < ms;
}

static void on_backend_input(void *userdata, InputAction action, const char *text)
{
    App *app = (App *)userdata;
    if (action == IN_NONE) return;
    bool locked = app && lock_screen_is_active(app);
    if (locked && app->modal != MODAL_POWER &&
        action != IN_VOLUME_UP && action != IN_VOLUME_DOWN &&
        action != IN_VOLUME_MUTE)
        return;
    g_last_input_ms = lv_tick_get();
    g_input_fresh = true;
    if (!locked) ui_glass_home_note_activity();
    app_input(app, action, text);
}

static void on_backend_lock_input(void *userdata, int raw_button, bool down)
{
    App *app = (App *)userdata;
    if (!app) return;
    /* Local fallback without powerd: the first press after auto screen-off
     * wakes the panel without counting toward the unlock gesture.  With
     * powerd running user.slice is frozen here, so only power key events can
     * reach the woken UI through the Resumed/wake hook. */
    if (down && lock_screen_ui_visible(app) && screen_power_is_blanked()) {
        lock_screen_wake(app);
        return;
    }
    lock_screen_handle_raw_button(app, raw_button, down);
}

static int game_columns(App *app)
{
    return app->layout.game_cols > 0 ? app->layout.game_cols : 4;
}

static int game_page_size(App *app)
{
    return app->layout.game_page > 0 ? app->layout.game_page : 8;
}

static const char *screen_collection(App *app)
{
    if (app->screen == SCREEN_FAVORITES) return "favorites";
    if (app->screen == SCREEN_RECENT) return "recent";
    if (app->screen == SCREEN_GAMES) return app->collection_id;
    return "all";
}

void app_apply_gamepad_config(App *app)
{
    /* Custom button mapping was removed from the UI; ignore and clear any
     * legacy values so an old config cannot keep a hidden mapping active. */
    app->config.custom_mapping = false;
    app->config.map_confirm = app->config.map_cancel = -1;
    app->config.map_menu1 = app->config.map_menu2 = -1;
    backend_configure_gamepad(app->config.swap_ab, app->config.swap_xy,
                              app->config.swap_ps, false, -1, -1, -1, -1);
}

static void app_apply_focus_style(App *app)
{
    static const uint32_t c1[5] = {0x63D8FF, 0xFF4FD8, 0xFFB84C, 0x4DE3A2, 0xFFFFFF};
    static const uint32_t c2[5] = {0xB27BFF, 0x45D7FF, 0xFF5C8A, 0x4DB8FF, 0xFFFFFF};
    int i = app ? app->config.focus_gradient : 4;
    if (i < 0 || i > 4) i = 4;
    present_set_focus_style(c1[i], c2[i], i == 4);
}

void app_save_settings(App *app)
{
    /* The OOBE keeps its choices in memory and writes one config at the end,
     * so an interrupted first-run setup is offered again next boot. */
    if (app->oobe && !app->oobe_finishing) return;
    config_save(&app->config);
    app_apply_gamepad_config(app);
    audio_set_enabled(app->config.sound);
    audio_set_volume(app->config.volume);
    present_set_reduce_motion(app->config.reduce_motion);
    app_apply_focus_style(app);
}

static const char *const COMMON_TIMEZONES[] = {
    "Asia/Shanghai", "Asia/Hong_Kong", "Asia/Taipei", "Asia/Tokyo",
    "Asia/Seoul", "Asia/Singapore", "Asia/Bangkok", "Asia/Kolkata",
    "Asia/Dubai", "Asia/Jakarta", "Asia/Manila", "Asia/Kuala_Lumpur",
    "Europe/London", "Europe/Paris", "Europe/Berlin", "Europe/Moscow",
    "Europe/Rome", "Europe/Madrid",
    "America/New_York", "America/Chicago", "America/Denver",
    "America/Los_Angeles", "America/Vancouver", "America/Sao_Paulo",
    "Australia/Sydney", "Australia/Melbourne", "Pacific/Auckland",
    "UTC",
};

static int timezone_current_index(App *app)
{
    char current[128] = "";
    system_timezone_get(current, sizeof(current));
    int n = (int)(sizeof(COMMON_TIMEZONES) / sizeof(COMMON_TIMEZONES[0]));
    for (int i = 0; i < n; i++) {
        if (strcmp(current, COMMON_TIMEZONES[i]) == 0) return i;
    }
    return -1;
}

int app_timezone_option_count(App *app)
{
    int n = (int)(sizeof(COMMON_TIMEZONES) / sizeof(COMMON_TIMEZONES[0]));
    return timezone_current_index(app) >= 0 ? n : n + 1;
}

const char *app_timezone_option_id(App *app, int index)
{
    int n = (int)(sizeof(COMMON_TIMEZONES) / sizeof(COMMON_TIMEZONES[0]));
    if (index >= 0 && index < n) return COMMON_TIMEZONES[index];
    static char current[128];
    system_timezone_get(current, sizeof(current));
    return current[0] ? current : "UTC";
}

const char *app_timezone_option_label(App *app, int index)
{
    return app_timezone_option_id(app, index);
}

int app_timezone_current_option(App *app)
{
    int idx = timezone_current_index(app);
    if (idx >= 0) return idx;
    return app_timezone_option_count(app) - 1;
}

void app_set_language(App *app, int lang)
{
    lang = lang == 1 ? 1 : 0;
    app->config.language = lang;
    i18n_set_language(lang);
    char error[256] = {0};
    int scope = system_language_apply(lang, error, sizeof(error));
    app_save_settings(app);
    app_rebuild(app);

    char msg[320];
    if (lang == 1) {
        if (scope == 2)
            snprintf(msg, sizeof(msg),
                     "Language: English. System locale updated; relogin for all apps.");
        else if (scope == 1)
            snprintf(msg, sizeof(msg),
                     "Language: English. Taiji and newly launched apps use English.");
        else if (error[0] && strstr(error, "locale-gen"))
            snprintf(msg, sizeof(msg), "无法切换到英文：%s", error);
        else
            snprintf(msg, sizeof(msg), "Language: English (system locale failed: %s)",
                     error[0] ? error : "unknown");
    } else {
        if (scope == 2)
            snprintf(msg, sizeof(msg),
                     "语言已切换为中文，系统语言环境已更新；重新登录后全部应用生效。");
        else if (scope == 1)
            snprintf(msg, sizeof(msg),
                     "语言已切换为中文，太极和新启动的应用已生效。");
        else if (error[0] && strstr(error, "locale-gen"))
            snprintf(msg, sizeof(msg), "无法切换到中文：%s", error);
        else
            snprintf(msg, sizeof(msg), "语言已切换为中文（系统语言环境设置失败：%s）",
                     error[0] ? error : "未知错误");
    }
    ui_toast(app, msg);
}

/* ── User avatar (Linux AccountsService / ~/.face compatible) ─────────────── */

void app_sync_avatar_path(App *app)
{
    if (!app) return;
    const char *p = user_avatar_ui_path();
    snprintf(app->avatar_path, sizeof(app->avatar_path), "%s", p ? p : "");
}

static void avatar_display_basename(const char *path, char *out, size_t n)
{
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!path || !*path) return;
    const char *base = strrchr(path, '/');
    base = base && base[1] ? base + 1 : path;
    snprintf(out, n, "%s", base);
}

static bool avatar_is_builtin_path(const char *path, char *label, size_t n)
{
    if (!path || !*path) return false;
    if (user_avatar_builtin_count() <= 0) user_avatar_builtin_rescan();
    int nb = user_avatar_builtin_count();
    for (int i = 0; i < nb; i++) {
        const char *bp = user_avatar_builtin_path(i);
        if (!bp) continue;
        if (strcmp(path, bp) == 0) {
            const char *bl = user_avatar_builtin_label(i);
            if (label && n) snprintf(label, n, "%s", bl ? bl : "");
            return true;
        }
    }
    return false;
}

static bool avatar_pixels_match(const char *a, const char *b)
{
    if (!a || !b) return false;
    uint32_t *pa = lh_image_decode_cover_square(a, 64);
    uint32_t *pb = lh_image_decode_cover_square(b, 64);
    bool same = false;
    if (pa && pb) {
        int bad = 0;
        for (int i = 0; i < 64 * 64; i++) {
            uint32_t x = pa[i], y = pb[i];
            if (((x >> 24) & 0xFF) != ((y >> 24) & 0xFF)) { bad++; continue; }
            int dr = abs((int)((x >> 16) & 0xFF) - (int)((y >> 16) & 0xFF));
            int dg = abs((int)((x >> 8) & 0xFF) - (int)((y >> 8) & 0xFF));
            int db = abs((int)(x & 0xFF) - (int)(y & 0xFF));
            if (dr > 12 || dg > 12 || db > 12) bad++;
        }
        same = bad <= 20;
    }
    free(pa);
    free(pb);
    return same;
}

/* Human-readable avatar name for Settings: built-in label, custom image
 * filename, or the default label.  Older configs without avatar_source are
 * matched against the built-in avatars by pixel content as a fallback. */
static void app_avatar_display_name(App *app, char *out, size_t n)
{
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!app || !app->avatar_path[0]) {
        snprintf(out, n, "%s", "默认");
        return;
    }
    const char *src = app->config.avatar_source;
    if (src && *src) {
        char label[128];
        if (avatar_is_builtin_path(src, label, sizeof(label))) {
            snprintf(out, n, "%s", label);
            return;
        }
        avatar_display_basename(src, out, n);
        return;
    }
    static char cached_key[PATH_MAX];
    static char cached_label[160];
    if (strcmp(cached_key, app->avatar_path) == 0 && cached_label[0]) {
        snprintf(out, n, "%s", cached_label);
        return;
    }
    if (user_avatar_builtin_count() <= 0) user_avatar_builtin_rescan();
    int nb = user_avatar_builtin_count();
    for (int i = 0; i < nb; i++) {
        const char *bp = user_avatar_builtin_path(i);
        if (!bp) continue;
        if (avatar_pixels_match(app->avatar_path, bp)) {
            const char *bl = user_avatar_builtin_label(i);
            snprintf(cached_key, sizeof(cached_key), "%s", app->avatar_path);
            snprintf(cached_label, sizeof(cached_label), "%s", bl ? bl : "");
            snprintf(out, n, "%s", cached_label);
            return;
        }
    }
    snprintf(out, n, "%s", "已自定义");
}

static void app_avatar_refresh_ui(App *app)
{
    app_sync_avatar_path(app);
    ui_invalidate_all();
    if (!lock_screen_is_active(app) && !app->ui_suspended)
        app_rebuild(app);
}

void app_open_avatar_picker(App *app)
{
    if (!app) return;
    user_avatar_builtin_rescan();
    app_open_choice(app, CHOICE_AVATAR, "选择用户头像");
}

void app_open_avatar_picker_file(App *app)
{
    if (!app) return;
    app->menu_bar_focus = false;
    app->side_nav = false;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->text_purpose = TEXT_AVATAR_PICK;
    app->input_buf[0] = '\0';
    app->input_cursor = 0;
    if (!app_files_pick_supported(app)) {
        app_open_text(app, TEXT_AVATAR, 0, "选择头像图片", "",
                      "输入图片路径，例如 ~/Pictures/avatar.png；支持 PNG/JPG/WebP/BMP。");
        return;
    }
    app_files_pick_start(app);
}

void app_apply_avatar_file(App *app, const char *path)
{
    if (!app) return;
    char err[192] = "";
    if (!user_avatar_set_file(path, err, sizeof(err))) {
        ui_toast(app, err[0] ? err : "头像更新失败");
        return;
    }
    free(app->config.avatar_source);
    app->config.avatar_source = xstrdup(path ? path : "");
    app_save_settings(app);
    app_avatar_refresh_ui(app);
    ui_toast(app, "头像已更新");
}

void app_reset_avatar(App *app)
{
    if (!app) return;
    char err[192] = "";
    if (!user_avatar_reset(err, sizeof(err))) {
        ui_toast(app, err[0] ? err : "头像更新失败");
        return;
    }
    free(app->config.avatar_source);
    app->config.avatar_source = xstrdup("");
    app_save_settings(app);
    app_avatar_refresh_ui(app);
    ui_toast(app, "已恢复默认头像");
}

void app_update_pad_labels(App *app)
{
    static int last_family = -2;
    int family = app->backend.controller ? app->backend.controller_family : -1;
    bool family_changed = family != last_family;
    last_family = family;
    if (family_changed) pad_hints_write_family(family);

    const char *l = backend_trigger_left_label(&app->backend);
    const char *r = backend_trigger_right_label(&app->backend);
    bool labels_changed = strcmp(app->pad_left_label, l) != 0 ||
                          strcmp(app->pad_right_label, r) != 0;
    if (!family_changed && !labels_changed) return;
    snprintf(app->pad_left_label, sizeof(app->pad_left_label), "%s", l);
    snprintf(app->pad_right_label, sizeof(app->pad_right_label), "%s", r);
    if (app->modal == MODAL_GAMEPAD) {
        ui_build_modal(app);
        return;
    }
    if (app->modal == MODAL_NONE && !app->ui_suspended &&
        !app->shot_preview_active && !lock_screen_is_active(app))
        app_rebuild(app);
}

void app_init(App *app)
{
    memset(app, 0, sizeof(*app));
    app->ext_osk_fd = -1;
    app->overview_close_pending = -1;
    app->pending_input_action = 0;
    app->pending_overview_focus = -1;
    app->pending_overview_activate = -1;
    /* The shelf opens on 全部, matching the reference page. */
    ui_set_external_osk_mode(external_osk_available());
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_volume_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    config_init(&app->config);
    {
        char cfg_path[4096];
        snprintf(cfg_path, sizeof(cfg_path), "%s/config.ini", taiji_config_dir());
        struct stat cfg_st;
        bool missing = stat(cfg_path, &cfg_st) != 0 || cfg_st.st_size == 0;
        if (!missing) {
            /* 只有注释/空白的配置等同于空配置：仍然进入初始设置。 */
            char *data = read_file(cfg_path, NULL);
            missing = !data || !config_text_has_settings(data);
            free(data);
        }
        app->config_missing = missing;
    }
    config_load(&app->config);
    app_jl_init(app);
    app->files_show_hidden = true;
    if (app->config.language < 0 || app->config.language > 1)
        app->config.language = 0;
    i18n_set_language(app->config.language);
    system_language_export(app->config.language);
    {
        const char *skip_oobe = getenv("TAIJI_SKIP_OOBE");
        const char *force_oobe = getenv("TAIJI_OOBE");
        if ((force_oobe && *force_oobe == '1') ||
            (!(skip_oobe && *skip_oobe == '1') && app->config_missing)) {
            app->oobe = true;
            app->oobe_step = OOBE_STEP_WELCOME;
            app->oobe_focus = 0;
            app->oobe_finishing = false;
            app->oobe_rom[0] = '\0';
            if (app->config_missing) {
                /* 首次启动默认使用自动主题；强制重跑 OOBE 时保留用户主题。 */
                app->config.theme_auto = true;
                app->config.auto_dark_min = -1;
                app->config.auto_light_min = -1;
            }
            app->oobe_tz = app_timezone_current_option(app);
        }
    }
    library_init(&app->library);
    apps_init(&app->apps);
    apps_load(&app->apps);
#ifdef __linux__
    desktop_import_auto(&app->apps);
#endif
    apps_runtime_read(&app->runtime);
    app->sys.wifi = -1;
    app->sys.battery = -1;
    app->sys.charging = false;
    app->sys.plugged = false;
    app->sys.full = false;
    app->sys.battery_health = -1;
    app->sys.battery_health_label[0] = '\0';
    perf_init(&app->perf);
    gpu_init(&app->gpu);
    fan_init(&app->fan);
    app->power_module = 0;
    app->power_row = 0;
    app->power_adv_open = false;
    app->adv_focus = -1;
    system_volume_init(&app->sysvol);
    memset(&app->wifi, 0, sizeof(app->wifi));
    app->control_focus = 0;
    app->control_row = 0;
    app->control_radio = 0;
    app->control_subview = false;
    app->restore_focus_after_modal = false;
    app->choice_top = 0;
    app->vol_out_open = false;
    app->vol_in_open = false;
    app->vol_apps_open = false;
    app->desk_home = true;
    app->home_section = 0;
    app->control_view = STATUS_WIFI;
    app->control_closing = false;
    app->status_on_bar = false;
    app->status_focus = 0;
    app->nav_on_bar = false;
    app->nav_focus = 0;
    app->control_opened_at = 0;
    app->wifi_connect_ssid[0] = '\0';
    launcher_init(&app->launcher);
    ui_init(&app->ui);
    app->screen = SCREEN_HOME;
    app->modal = MODAL_NONE;
    app->sort_mode = SORT_NAME;
    app->filter_mode = FILTER_ALL;
    app->grid_columns = app->config.grid_columns;
    app->settings_cat = 0;
    app->settings_adjust_row = -1;
    app->settings_submenu = -1;
    app->settings_on_rail = true;
    app->app_focus = 0;
    app->app_page = 0;
    snprintf(app->app_cat, sizeof(app->app_cat), "all");
    app->app_cat_focus = 0;
    app->app_on_categories = false;
    app_filter_apps(app);
    app->app_edit_index = -1;
    app->app_edit_row = 0;
    app->app_edit_page = 0;
    app->app_edit_from_home = false;
    app->ui_suspended = false;
    app->external_paused = false;
    app->toast_until = 0;
    snprintf(app->collection_id, sizeof(app->collection_id), "%s",
             app->config.last_platform && *app->config.last_platform ? app->config.last_platform : "all");
    snprintf(app->selected_game_id, sizeof(app->selected_game_id), "%s",
             app->config.last_game ? app->config.last_game : "");
}

static void clamp_after_scan(App *app)
{
    if (app->screen == SCREEN_HOME ||
        ((app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES) &&
         app_layout_is_iisu())) {
        app_home_clamp(app);
        return;
    }
    if (app->screen == SCREEN_APPS &&
        (app_layout_is_iisu() || app_layout_is_switch())) {
        app_filter_apps(app);
        if (app->app_filter_count > 0) {
            if (app->app_focus < 0) app->app_focus = 0;
            if (app->app_focus >= app->app_filter_count)
                app->app_focus = app->app_filter_count - 1;
        } else {
            app->app_focus = 0;
        }
        return;
    }
    if (app->screen == SCREEN_GALLERY && app_layout_is_iisu()) {
        int total = gallery_shot_total();
        int f = gallery_focus_index();
        if (total <= 0) f = 0;
        else {
            if (f < 0) f = 0;
            if (f >= total) f = total - 1;
        }
        gallery_set_focus_index(f);
        return;
    }
    {
        Collection cols[128];
        int n = app_collections(app, cols, 128);
        if (app->home_focus >= n) app->home_focus = n > 0 ? n - 1 : 0;
        if (app->home_focus < 0) app->home_focus = 0;
    }
    int games = 0;
    GameList list = library_query(&app->library, screen_collection(app),
                                  (SortMode)app->sort_mode, (FilterMode)app->filter_mode, NULL);
    games = list.count;
    game_list_free(&list);
    if (app->game_focus >= games) app->game_focus = games > 0 ? games - 1 : 0;
    if (app->game_focus < 0) app->game_focus = 0;
}





/* Series / genre / publisher tabs always show one facet value: fall back to
 * the most common one when the tab is entered for the first time or the
 * picker's "all" entry is chosen. */

/* Called once per frame: finishes the swap when SWAP_OUT has run. */

void app_rebuild(App *app)
{
    int64_t t0 = lv_tick_get();
    app_filter_apps(app);
    clamp_after_scan(app);
    ui_build(app);
    lv_obj_invalidate(lv_screen_active());
    app->dirty = false;
    int64_t ms = lv_tick_get() - t0;
    if (getenv("TAIJI_PROFILE_BUILD") && ms > 30)
        fprintf(stderr, "[perf] rebuild screen=%d %lldms\n",
                (int)app->screen, (long long)ms);
}

static int app_theme_preset(const App *app)
{
    int allowed = theme_allowed_count();
    if (app->config.theme_auto) {
        int want = theme_auto_is_dark(app->config.auto_dark_min,
                                      app->config.auto_light_min) ? 0 : 1;
        return allowed > 0 ? theme_allowed_preset_for(want) : want;
    }
    if (app->config.theme_name[0]) {
        int named = theme_find(app->config.theme_name);
        if (named >= 0) return allowed > 0 ? theme_allowed_preset_for(named) : named;
    }
    int preset = app->config.theme;
    if (preset < 0 || preset >= theme_preset_count()) preset = 0;
    if (allowed > 0) preset = theme_allowed_preset_for(preset);
    return preset;
}

void app_apply_theme_style(App *app)
{
    /* OOBE is a fixed Game Desktop liquid-glass flow: selecting a theme or
     * home layout inside OOBE only records the choice for after setup. */
    if (app && app->oobe) {
        app->active_theme = 0;
        theme_set_preset(0);
        ui_invalidate_all();
        return;
    }
    app->active_theme = app_theme_preset(app);
    theme_set_preset(app->active_theme);
    ui_invalidate_all();
    if (app->config.layout_name[0] && !theme_layout_valid(app->config.layout_name))
        app->config.layout_name[0] = '\0';
    const char *lname = app->config.layout_name;
    if (lname[0]) theme_apply_layout(lname);
    /* The active layout may restrict the colour themes it offers. */
    if (theme_allowed_count() > 0) {
        int cur = app->config.theme;
        if (app->config.theme_name[0]) {
            int named = theme_find(app->config.theme_name);
            if (named >= 0) cur = named;
        }
        int fixed = theme_allowed_preset_for(cur);
        bool auto_ok = app->config.theme_auto &&
                       theme_allowed_index_of(0) >= 0 &&
                       theme_allowed_index_of(1) >= 0;
        bool dirty = false;
        if (app->config.theme_auto && !auto_ok) {
            app->config.theme_auto = false;
            app->config.theme = fixed;
            dirty = true;
        } else if (!app->config.theme_auto &&
                   (fixed != app->config.theme || app->config.theme_name[0])) {
            app->config.theme = fixed;
            dirty = true;
        }
        app->config.theme_name[0] = '\0';
        if (dirty) app_save_settings(app);
        int actual = app_theme_preset(app);
        if (actual != app->active_theme) {
            app->active_theme = actual;
            theme_set_preset(actual);
            if (lname[0]) theme_apply_layout(lname);
        }
    }
}

void app_sync_apply_settings(App *app)
{
    if (!app) return;
    app_apply_theme_style(app);
    i18n_set_language(app->config.language);
    app_save_settings(app);
    app_rebuild(app);
}

void app_sync_apply_favorites(App *app, const char *ids)
{
    if (!app || !ids) return;
    char *copy = xstrdup(ids);
    if (!copy) return;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line;
         line = strtok_r(NULL, "\r\n", &save)) {
        Game *g = library_find_game(&app->library, line);
        if (g) g->favorite = true;
    }
    free(copy);
    library_save_cache(&app->library);
}

static void app_apply_theme(App *app, bool rebuild)
{
    int preset = app_theme_preset(app);
    bool changed = preset != app->active_theme;
    app_apply_theme_style(app);
    if (rebuild && changed) app_rebuild(app);
}

void app_refresh(App *app)
{
    ui_update(app);
}


/* Enter the page's content from the left rails, always starting at the first
 * item (pressing RIGHT used to advance the grid by one, so it landed on the
 * second card). */
static void app_enter_content(App *app)
{
    switch (app->screen) {
        case SCREEN_APPS:
            app->app_focus = 0;
            app->app_focus_want = 0;
            app->app_on_categories = false;
            ui_update_apps(app);
            lv_refr_now(NULL);
            backend_present(&app->backend);
            break;
        case SCREEN_GAMES:
        case SCREEN_FAVORITES:
        case SCREEN_RECENT:
            /* Leaving sidebar preview mode: rebuild so the focus frame moves
             * from the rail back to the page content (first card or the empty
             * "add folder" button). */
            app->menu_bar_focus = false;
            app->side_nav = false;
            app_rebuild(app);
            break;
        case SCREEN_FILES:
            /* Second level first: the location rail. */
            app->files_on_sidebar = true;
            app->files_focus = 0;
            app_rebuild(app);
            break;
        case SCREEN_STORE:
            app->store_on_sidebar = false;
            app->store_focus = 0;
            app_rebuild(app);
            break;
        case SCREEN_SETTINGS:
            app->settings_on_rail = true;
            app->settings_row = 0;
            ui_update_settings(app);
            break;
        case SCREEN_GALLERY:
            if (app_layout_is_iisu()) {
                gallery_set_focus_index(0);
                app_rebuild(app);
            } else {
                gallery_focus_first(app);
            }
            break;
        default:
            break;
    }
}

static bool g_side_preview_active;

void app_goto_screen(App *app, Screen screen)
{
    if (app->screen == SCREEN_GALLERY && screen != SCREEN_GALLERY)
        gallery_reset_overlays();
    app->side_nav = false;
    if (app->modal != MODAL_NONE) {
        if (app->modal != MODAL_CONTROL && app->modal != MODAL_GAMEPAD)
            dialog_overlay_send("hide");
        app->modal = MODAL_NONE;
        ui_set_input_active(false);
        ui_close_modal_visual(app);
    }
    app->screen = screen;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    if (screen == SCREEN_FAVORITES) {
        snprintf(app->collection_id, sizeof(app->collection_id), "favorites");
        snprintf(app->collection_name, sizeof(app->collection_name), "我的收藏");
        app->game_focus = 0;
        app->game_page = 0;
    } else if (screen == SCREEN_RECENT) {
        snprintf(app->collection_id, sizeof(app->collection_id), "recent");
        snprintf(app->collection_name, sizeof(app->collection_name), "最近游玩");
        app->game_focus = 0;
        app->game_page = 0;
    } else if (screen == SCREEN_HOME) {
        app_home_clamp(app);
        /* Entering Home starts in the content grid, not the sidebar.  The
         * sidebar tier is entered with LEFT/B; inheriting desk_on_side from
         * the previous page made the first D-pad press move the rail instead
         * of the visible focus frame (and on an empty Home it moved nothing
         * until B was pressed). */
        app->desk_on_side = false;
        app->menu_bar_focus = false;
    } else if (screen == SCREEN_APPS) {
        app->app_badge = false;
        app->apps_refresh_pending = false;
        /* Only the first visit starts at "all" / the first app. Switching away
         * with L/R and coming back must keep the category and focus, otherwise
         * the page appears to spring back. */
        if (!app->apps_visited) {
            app->apps_visited = true;
            snprintf(app->app_cat, sizeof(app->app_cat), "all");
            app->app_cat_focus = 0;
            app->app_focus = 0;
            app->app_focus_want = 0;
            app->app_page = 0;
            app->app_reset_focus = true;
        }
#ifdef __linux__
        app_desktop_scan_start(app, false);
#endif
        app_filter_apps(app);
        app->app_on_categories = false;
        apps_runtime_read(&app->runtime);
    } else if (screen == SCREEN_STORE) {
        /* Old Taiji behaviour: entering a page keeps the focus on its left
         * rail; RIGHT moves into the content. */
        app->store_on_sidebar = true;
        app->store_view_row = 0;
    } else if (screen == SCREEN_FILES) {
        /* Previewing the rail must not block on a filesystem/mount rescan
         * every step.  The cached listing is good enough for the preview;
         * opening the page or pressing refresh reloads it. */
        if (!g_side_preview_active || !app->files_loaded)
            app_files_enter(app);
        /* Directory/file picker opens with focus in the file list, not the
         * location rail, so A enters folders and Y/选此目录 accepts directly. */
        app->files_on_sidebar = app->files_pick == FILES_PICK_NONE;
    } else if (screen == SCREEN_SETTINGS) {
        app->settings_on_rail = true;
        app->settings_about = false;
        app->settings_license = false;
        app->settings_cat = 5;
        app->settings_row = 0;
        app->settings_page = 0;
        app->settings_adjust_row = -1;
        app->settings_submenu = -1;
    }
    /* This rebuild is a navigation, not a data change: the target page's
     * cached view can be shown as-is.  The directory picker is the exception:
     * its cached Files page was built in normal file-manager mode (rail focus,
     * old rows/state), so restoring it showed a stale focus ring and listing.
     * Always build a fresh picker page. */
    /* Settings resets to the System category on every entry; never restore a
     * cached settings tree from a previous category/row or the visible page
     * would disagree with the actual settings_cat state. */
    app->ui_reuse = !((screen == SCREEN_FILES &&
                       app->files_pick != FILES_PICK_NONE) ||
                      screen == SCREEN_SETTINGS ||
                      ((screen == SCREEN_HOME ||
                        screen == SCREEN_GAMES ||
                        screen == SCREEN_APPS ||
                        screen == SCREEN_FAVORITES ||
                        screen == SCREEN_GALLERY) &&
                       app_layout_is_iisu()) ||
                      (app_layout_is_switch() &&
                       (screen == SCREEN_HOME || screen == SCREEN_APPS)));
    app_rebuild(app);
}

int app_collections(App *app, Collection *out, int max)
{
    int n = 0;
    if (app->library.game_count <= 0) return 0;
    if (n < max) {
        Collection *c = &out[n++];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "all");
        snprintf(c->name, sizeof(c->name), "全部游戏");
        snprintf(c->short_name, sizeof(c->short_name), "ALL GAMES");
        char *logo = catalog_logo_path("all");
        snprintf(c->logo, sizeof(c->logo), "%s", logo);
        free(logo);
        c->count = app->library.game_count;
        c->accent = PAL.accent;
        for (int i = 0; i < app->library.game_count; i++) {
            const char *cp = app->library.games[i].cover_path;
            if (cp && cp[0]) {
                snprintf(c->cover, sizeof(c->cover), "%s", cp);
                break;
            }
        }
    }
    int recent = 0, favs = 0;
    const char *recent_cover = NULL, *fav_cover = NULL;
    int64_t latest = 0;
    for (int i = 0; i < app->library.game_count; i++) {
        Game *g = &app->library.games[i];
        if (g->last_played > 0) {
            recent++;
            if (g->last_played >= latest) { latest = g->last_played; recent_cover = g->cover_path; }
        }
        if (g->favorite) {
            favs++;
            if (!fav_cover && g->cover_path && g->cover_path[0]) fav_cover = g->cover_path;
        }
    }
    if (recent > 0 && n < max) {
        Collection *c = &out[n++];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "recent");
        snprintf(c->name, sizeof(c->name), "最近游玩");
        snprintf(c->short_name, sizeof(c->short_name), "RECENTLY PLAYED");
        c->count = recent;
        c->accent = PAL.accent2;
        if (recent_cover) snprintf(c->cover, sizeof(c->cover), "%s", recent_cover);
    }
    if (favs > 0 && n < max) {
        Collection *c = &out[n++];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "favorites");
        snprintf(c->name, sizeof(c->name), "我的收藏");
        snprintf(c->short_name, sizeof(c->short_name), "FAVORITES");
        c->count = favs;
        c->accent = 0xFFFF6B9A;
        if (fav_cover) snprintf(c->cover, sizeof(c->cover), "%s", fav_cover);
    }
    for (int i = 0; i < app->library.platform_count && n < max; i++) {
        Platform *p = &app->library.platforms[i];
        if (p->game_count <= 0) continue;
        Collection *c = &out[n++];
        memset(c, 0, sizeof(*c));
        snprintf(c->id, sizeof(c->id), "%s", p->id);
        snprintf(c->name, sizeof(c->name), "%s", catalog_zh_name(p->id));
        const PlatformDef *def = catalog_by_id(p->id);
        snprintf(c->short_name, sizeof(c->short_name), "%s", def ? def->short_name : "");
        if (p->logo) snprintf(c->logo, sizeof(c->logo), "%s", p->logo);
        if (p->cover_path) snprintf(c->cover, sizeof(c->cover), "%s", p->cover_path);
        c->count = p->game_count;
        c->accent = platform_accent(p->id);
    }
    return n;
}

int app_total_collections(App *app)
{
    Collection cols[128];
    return app_collections(app, cols, 128);
}

bool app_current_collection(App *app, Collection *out)
{
    Collection cols[128];
    int n = app_collections(app, cols, 128);
    const char *id = screen_collection(app);
    for (int i = 0; i < n; i++) {
        if (strcmp(cols[i].id, id) == 0) { *out = cols[i]; return true; }
    }
    return false;
}

Game *app_selected_game(App *app)
{
    GameList list = library_query(&app->library, screen_collection(app),
                                  (SortMode)app->sort_mode, (FilterMode)app->filter_mode, NULL);
    if (list.count == 0) { game_list_free(&list); return NULL; }
    int idx = app->game_focus;
    if (idx < 0) idx = 0;
    if (idx >= list.count) idx = list.count - 1;
    Game *g = list.items[idx];
    game_list_free(&list);
    return g;
}

void app_enter_collection(App *app, const char *id)
{
    if (!id) return;
    if (strcmp(id, "favorites") == 0) { app_goto_screen(app, SCREEN_FAVORITES); return; }
    if (strcmp(id, "recent") == 0) { app_goto_screen(app, SCREEN_RECENT); return; }
    app->screen = SCREEN_GAMES;
    snprintf(app->collection_id, sizeof(app->collection_id), "%s", id);
    Platform *p = library_find_platform(&app->library, id);
    if (p) snprintf(app->collection_name, sizeof(app->collection_name), "%s", catalog_zh_name(p->id));
    else if (strcmp(id, "all") == 0) snprintf(app->collection_name, sizeof(app->collection_name), "全部游戏");
    app->game_focus = 0;
    app->game_page = 0;
    free(app->config.last_platform);
    app->config.last_platform = xstrdup(id);
    config_save(&app->config);
    app_rebuild(app);
}

void app_open_game(App *app, const char *game_id)
{
    Game *g = library_find_game(&app->library, game_id);
    if (!g) return;
    snprintf(app->collection_id, sizeof(app->collection_id), "%s", g->platform_id);
    app->screen = SCREEN_GAMES;
    Platform *p = library_find_platform(&app->library, g->platform_id);
    if (p) snprintf(app->collection_name, sizeof(app->collection_name), "%s", catalog_zh_name(p->id));
    GameList list = library_query(&app->library, g->platform_id,
                                  (SortMode)app->sort_mode, (FilterMode)app->filter_mode, NULL);
    app->game_focus = 0;
    for (int i = 0; i < list.count; i++) {
        if (strcmp(list.items[i]->id, game_id) == 0) { app->game_focus = i; break; }
    }
    game_list_free(&list);
    app->game_page = app->game_focus / game_page_size(app);
    snprintf(app->selected_game_id, sizeof(app->selected_game_id), "%s", game_id);
    app->modal = MODAL_NONE;
    ui_close_modal_visual(app);
    app_rebuild(app);
}

void app_filter_apps(App *app)
{
    app->app_filter_count = 0;
    if (!app->app_cat[0]) snprintf(app->app_cat, sizeof(app->app_cat), "all");
    for (int i = 0; i < app->apps.count; i++) {
        if (apps_category_matches(&app->apps.apps[i], app->app_cat)) {
            app->app_filter[app->app_filter_count++] = i;
        }
    }
    /* Keep the focus across an empty category. Clamping it to 0 here made
     * L2/R2 return to the first app when a category had no entries. */
    if (app->app_filter_count > 0 && app->app_focus >= app->app_filter_count)
        app->app_focus = app->app_filter_count - 1;
    if (app->app_filter_count == 0) app->app_focus = 0;
    if (app->app_focus < 0) app->app_focus = 0;
}

int app_selected_app_index(App *app)
{
    if (app->app_focus < 0 || app->app_focus >= app->app_filter_count) return -1;
    return app->app_filter[app->app_focus];
}

AppEntry *app_selected_entry(App *app)
{
    int idx = app_selected_app_index(app);
    if (idx < 0 || idx >= app->apps.count) return NULL;
    return &app->apps.apps[idx];
}

void app_set_app_category(App *app, const char *id)
{
    snprintf(app->app_cat, sizeof(app->app_cat), "%s", id && *id ? id : "all");
    app->app_cat_focus = apps_category_index(app->app_cat);
    /* app_focus_want is never clamped by a smaller category, so returning to
     * a larger one restores the position the user left. */
    int want = app->app_focus_want;
    app_filter_apps(app);
    if (app->app_filter_count > 0) {
        app->app_focus = want < app->app_filter_count
                             ? want : app->app_filter_count - 1;
    } else {
        app->app_focus = 0;
    }
    app->app_on_categories = false;
    taiji_debug_log("category=%s focus=%d want=%d count=%d", app->app_cat,
                    app->app_focus, app->app_focus_want,
                    app->app_filter_count);
    uint32_t _t0 = lv_tick_get();
    app_rebuild(app);
    if (getenv("TGD_TIMING"))
        fprintf(stderr, "[timing] category switch rebuild %u ms\n",
                (unsigned)(lv_tick_get() - _t0));
}

/* ── Launching ────────────────────────────────────────────────────────────── */

static int core_item_add(App *app, CoreItemKind kind, const char *label,
                         const char *core, const char *path, bool compatible)
{
    if (app->core_item_count >= 64) return -1;
    CoreChoiceItem *it = &app->core_items[app->core_item_count];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    snprintf(it->label, sizeof(it->label), "%s", label ? label : "");
    if (core) snprintf(it->core, sizeof(it->core), "%s", core);
    if (path) snprintf(it->path, sizeof(it->path), "%s", path);
    it->compatible = compatible;
    return app->core_item_count++;
}

static void command_core_name(const char *cmd, char *out, size_t out_size)
{
    out[0] = '\0';
    char path[512];
    if (!cmd || !*cmd || !libretro_command_core(cmd, path, sizeof(path))) return;
    const char *base = path_basename(path);
    size_t len = strlen(base);
    static const char suffix[] = "_libretro.so";
    size_t suffix_len = sizeof(suffix) - 1;
    if (len > suffix_len && strcmp(base + len - suffix_len, suffix) == 0)
        len -= suffix_len;
    snprintf(out, out_size, "%.*s", (int)len, base);
}

static int core_find_name(App *app, const char *name)
{
    if (!name || !*name) return -1;
    for (int i = 0; i < app->core_item_count; i++) {
        if (app->core_items[i].kind == CORE_ITEM_CORE &&
            strcmp(app->core_items[i].core, name) == 0)
            return i;
    }
    return -1;
}

static void core_items_build(App *app, bool all)
{
    app->core_item_count = 0;
    app->core_picker_all = all;

    LibretroCore cores[64];
    if (all) {
        int n = libretro_scan(cores, 64);
        LibretroCore comp[64];
        int nc = libretro_compatible(app->core_platform_id, comp, 64);
        if (n == 0) {
            core_item_add(app, CORE_ITEM_MANUAL, "手动输入命令…", NULL, NULL, false);
            core_item_add(app, CORE_ITEM_BACK, "返回兼容核心列表", NULL, NULL, false);
            return;
        }
        for (int i = 0; i < n; i++) {
            bool compat = false;
            bool rec = false;
            for (int j = 0; j < nc; j++) {
                if (strcmp(comp[j].name, cores[i].name) != 0) continue;
                compat = true;
                rec = comp[j].recommended;
                break;
            }
            char label[160];
            if (rec)
                snprintf(label, sizeof(label), "%s（推荐）", cores[i].label);
            else if (compat)
                snprintf(label, sizeof(label), "%s（兼容）", cores[i].label);
            else
                snprintf(label, sizeof(label), "%s（未验证）", cores[i].label);
            core_item_add(app, CORE_ITEM_CORE, label, cores[i].name,
                          cores[i].path, compat);
        }
        core_item_add(app, CORE_ITEM_BACK, "返回兼容核心列表", NULL, NULL, false);
        return;
    }

    int n = libretro_compatible(app->core_platform_id, cores, 64);
    if (n == 0) {
        core_item_add(app, CORE_ITEM_ALL, "选择其他核心…", NULL, NULL, false);
        core_item_add(app, CORE_ITEM_MANUAL, "手动输入命令…", NULL, NULL, false);
        return;
    }

    char label[192];
    snprintf(label, sizeof(label), "自动（推荐：%s）", cores[0].label);
    core_item_add(app, CORE_ITEM_AUTO, label, NULL, NULL, true);
    for (int i = 0; i < n; i++) {
        if (cores[i].recommended)
            snprintf(label, sizeof(label), "%s（推荐）", cores[i].label);
        else
            snprintf(label, sizeof(label), "%s", cores[i].label);
        core_item_add(app, CORE_ITEM_CORE, label, cores[i].name,
                      cores[i].path, true);
    }
    core_item_add(app, CORE_ITEM_ALL, "全部已安装核心…", NULL, NULL, false);
    if (!app->core_picker_launch)
        core_item_add(app, CORE_ITEM_MANUAL, "手动输入命令…", NULL, NULL, false);
}

static int core_focus_for_current(App *app)
{
    const char *cmd = config_command_for(&app->config, app->core_platform_id);
    char cur[64];
    command_core_name(cmd, cur, sizeof(cur));
    if (cur[0]) {
        int idx = core_find_name(app, cur);
        if (idx >= 0) return idx;
    }
    if (!app->core_picker_all) {
        if (!cmd || !*cmd) {
            for (int i = 0; i < app->core_item_count; i++)
                if (app->core_items[i].kind == CORE_ITEM_AUTO) return i;
        } else if (!cur[0]) {
            for (int i = 0; i < app->core_item_count; i++)
                if (app->core_items[i].kind == CORE_ITEM_MANUAL) return i;
        }
    }
    for (int i = 0; i < app->core_item_count; i++)
        if (app->core_items[i].kind == CORE_ITEM_CORE) return i;
    return 0;
}

static void core_picker_set_title(App *app, const char *base)
{
    bool no_compat = !app->core_picker_all && app->core_item_count > 0 &&
                     app->core_items[0].kind == CORE_ITEM_ALL;
    snprintf(app->modal_title, sizeof(app->modal_title), "%s",
             no_compat ? "未找到兼容核心" : base);
}

static void app_open_core_picker(App *app, const char *platform_id,
                                 bool for_launch, const char *game_id)
{
    if (!platform_id || !*platform_id) return;
    app->modal = MODAL_CHOICE;
    app->choice_purpose = CHOICE_CORE;
    snprintf(app->core_platform_id, sizeof(app->core_platform_id), "%s", platform_id);
    app->core_picker_launch = for_launch && game_id && *game_id;
    snprintf(app->core_pending_game_id, sizeof(app->core_pending_game_id), "%s",
             app->core_picker_launch ? game_id : "");
    /* Pick up cores installed since Taiji started. */
    libretro_refresh();
    core_items_build(app, false);
    app->choice_focus = core_focus_for_current(app);
    core_picker_set_title(app, "选择启动核心");
    app->modal_hint[0] = '\0';
    ui_build_modal(app);
}

static void core_picker_show_all(App *app)
{
    core_items_build(app, true);
    app->choice_focus = core_focus_for_current(app);
    snprintf(app->modal_title, sizeof(app->modal_title), "%s", "全部已安装核心");
    ui_refresh_modal(app);
}

static void core_picker_show_compatible(App *app)
{
    core_items_build(app, false);
    app->choice_focus = core_focus_for_current(app);
    core_picker_set_title(app, "选择启动核心");
    ui_refresh_modal(app);
}

static void app_launch_game_now(App *app, Game *g, const char *override_cmd)
{
    if (!g) return;
    if (app->launcher.active) {
        if (app->launcher.external && app->launcher.game_session &&
            strcmp(app->active_game_id, g->id) == 0) {
            apps_runtime_read(&app->runtime);
            if (strcmp(app->runtime.app_state, "paused") == 0 ||
                strcmp(app->runtime.foreground, "taiji") == 0) {
                app_resume_external(app);
                return;
            }
        }
        ui_toast(app, "已有游戏正在运行");
        return;
    }
    app_capture_self_preview();
    Platform *p = library_find_platform(&app->library, g->platform_id);
    char *error = NULL;
    bool session = launcher_session_available();
    bool use_app_launcher = session || (override_cmd && *override_cmd);
    if (use_app_launcher) {
        char *cmd;
        if (override_cmd && *override_cmd) {
            Game tmp = *g;
            tmp.command = (char *)override_cmd;
            cmd = launcher_build_command(&app->config, p, &tmp);
        } else {
            cmd = launcher_build_command(&app->config, p, g);
        }
        AppEntry tmp;
        memset(&tmp, 0, sizeof(tmp));
        snprintf(tmp.id, sizeof(tmp.id), "game:%s", g->id);
        snprintf(tmp.name, sizeof(tmp.name), "%s", g->name);
        snprintf(tmp.command, sizeof(tmp.command), "%s", cmd);
        free(cmd);
        tmp.mode = APP_MODE_RESIDENT;
        tmp.on_return = APP_ON_RETURN_PAUSE;
        tmp.heavy = true;
        if (!launcher_start_app(&app->launcher, &tmp, &error)) {
            ui_toast(app, error ? error : "启动失败");
            free(error);
            audio_play(SND_BACK);
            return;
        }
        app->launcher.game_session = true;
        if (session) app_set_ui_suspended(app, true);
    } else if (!launcher_start(&app->launcher, &app->config, p, g, &error)) {
        ui_toast(app, error ? error : "启动失败");
        free(error);
        audio_play(SND_BACK);
        return;
    }
    snprintf(app->active_game_id, sizeof(app->active_game_id), "%s", g->id);
    app->launch_started = (int64_t)time(NULL);
    free(app->config.last_game);
    app->config.last_game = xstrdup(g->id);
    config_save(&app->config);
    audio_play(SND_ENTER);
    char msg[512];
    snprintf(msg, sizeof(msg), "正在启动 %s", g->name);
    ui_toast(app, msg);
    if (!session) SDL_MinimizeWindow(app->backend.window);
}

void app_launch_game(App *app, Game *game)
{
    Game *g = game;
    if (!g) g = app_selected_game(app);
    if (!g) return;

#ifndef __APPLE__
    const char *saved_cmd = config_command_for(&app->config, g->platform_id);
    bool stale_core = false;
    if (saved_cmd && *saved_cmd) {
        char core_path[512];
        if (libretro_command_core(saved_cmd, core_path, sizeof(core_path))) {
            if (!file_exists(core_path)) stale_core = true;
        } else if (strstr(saved_cmd, "retroarch")) {
            /* A bare "retroarch %ROM%" cannot work with dynamic cores. */
            stale_core = true;
        }
    }
    bool auto_no_core = false;
    if (saved_cmd && !*saved_cmd) {
        char *def = catalog_default_command(g->platform_id, false);
        bool retroarch = def && (strncmp(def, "retroarch", 9) == 0 ||
                                 strncmp(def, "xdg-open", 8) == 0);
        free(def);
        if (retroarch) {
            LibretroCore probe[1];
            auto_no_core = libretro_compatible(g->platform_id, probe, 1) == 0;
        }
    }
    if (!app->launcher.active && (!g->command || !g->command[0]) &&
        (!saved_cmd || stale_core || auto_no_core)) {
        char *def = catalog_default_command(g->platform_id, false);
        bool retroarch = def && strncmp(def, "retroarch", 9) == 0;
        bool no_emulator = def && strncmp(def, "xdg-open", 8) == 0;
        free(def);
        if (stale_core && !retroarch && !no_emulator) {
            /* The saved core disappeared, but a standalone emulator is now
             * available. Drop the stale command and use the new default. */
            config_remove_command(&app->config, g->platform_id);
            config_save(&app->config);
            app_launch_game_now(app, g, NULL);
            return;
        }
        if (retroarch || no_emulator) {
            LibretroCore cores[64];
            int n = libretro_compatible(g->platform_id, cores, 64);
            if (n == 1) {
                char *quoted = shell_quote(cores[0].path);
                char *cmd = xasprintf("retroarch -L %s %%ROM%%", quoted);
                free(quoted);
                if (stale_core) {
                    config_set_command(&app->config, g->platform_id, cmd);
                    config_save(&app->config);
                }
                app_launch_game_now(app, g, cmd);
                free(cmd);
            } else {
                /* Zero compatible cores: explain and offer other cores/manual.
                 * Several: let the user choose before the first launch. */
                app_open_core_picker(app, g->platform_id, true, g->id);
            }
            return;
        }
    }
#endif

    app_launch_game_now(app, g, NULL);
}

bool app_favorite_contains(App *app, const char *id)
{
    if (!app || !id || !*id || !app->config.app_favorites[0]) return false;
    const char *p = app->config.app_favorites;
    size_t n = strlen(id);
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, id, n) == 0) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}

void app_favorite_toggle(App *app, const char *id)
{
    if (!app || !id || !*id) return;
    char out[1024] = {0};
    bool removed = false;
    const char *p = app->config.app_favorites;
    size_t n = strlen(id);
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, id, n) == 0) {
            removed = true;
        } else if (len > 0) {
            if (out[0]) strncat(out, ",", sizeof(out) - strlen(out) - 1);
            strncat(out, p, len);
        }
        if (!e) break;
        p = e + 1;
    }
    if (!removed) {
        if (out[0]) strncat(out, ",", sizeof(out) - strlen(out) - 1);
        strncat(out, id, sizeof(out) - strlen(out) - 1);
    }
    snprintf(app->config.app_favorites, sizeof(app->config.app_favorites), "%s", out);
    app_save_settings(app);
}

bool app_pinned_contains(App *app, const char *id)
{
    if (!app || !id || !*id || !app->config.app_pinned[0]) return false;
    const char *p = app->config.app_pinned;
    size_t n = strlen(id);
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, id, n) == 0) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}

void app_pinned_set(App *app, const char *id, bool pinned)
{
    if (!app || !id || !*id) return;
    char out[1024] = {0};
    bool found = false;
    const char *p = app->config.app_pinned;
    size_t n = strlen(id);
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, id, n) == 0) {
            found = true;
            if (pinned) {
                if (out[0]) strncat(out, ",", sizeof(out) - strlen(out) - 1);
                strncat(out, p, len);
            }
        } else if (len > 0) {
            if (out[0]) strncat(out, ",", sizeof(out) - strlen(out) - 1);
            strncat(out, p, len);
        }
        if (!e) break;
        p = e + 1;
    }
    if (pinned && !found) {
        if (out[0]) strncat(out, ",", sizeof(out) - strlen(out) - 1);
        strncat(out, id, sizeof(out) - strlen(out) - 1);
    }
    if (strcmp(out, app->config.app_pinned) != 0) {
        snprintf(app->config.app_pinned, sizeof(app->config.app_pinned), "%s", out);
        app_save_settings(app);
    }
}

void app_toggle_favorite(App *app, Game *game)
{
    if (!game) game = app_selected_game(app);
    if (!game) return;
    library_toggle_favorite(&app->library, game);
    ui_toast(app, game->favorite ? "已加入收藏" : "已取消收藏");
    audio_play(SND_NAV_STRONG);
    if (app->screen == SCREEN_FAVORITES) app_rebuild(app);
    else ui_update(app);
}

void app_toggle_fixed(App *app, Game *game)
{
    if (!game) game = app_selected_game(app);
    if (!game) return;
    bool pin = !game->fixed;
    if (!layout_home_ii_pin_item(app, false, game->id, pin)) {
        ui_toast(app, "主页最多固定 4 项");
        return;
    }
    ui_toast(app, pin ? "已固定到主页" : "已从主页移除");
    audio_play(SND_NAV_STRONG);
    if ((app->screen == SCREEN_HOME ||
         ((app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES) &&
          app_layout_is_iisu())) &&
        app->modal == MODAL_NONE)
        app_rebuild(app);
    else {
        if (app->screen == SCREEN_HOME) app->home_refresh_pending = true;
        ui_update(app);
    }
}

/* ── External app launch / foreground state ─────────────────────────────── */

static bool session_mode(void)
{
    const char *mode = getenv("TAIJI_SESSION_MODE");
    return mode && *mode;
}

static void app_notify_last_exit(App *app);

static void app_set_ui_suspended_ex(App *app, bool suspended, bool rebuild)
{
    if (app->ui_suspended == suspended) return;
    app->ui_suspended = suspended;
    fprintf(stderr, "[taiji] ui %s\n", suspended ? "suspended" : "resumed");
    if (suspended) {
        audio_shutdown();
        if (!session_mode()) SDL_MinimizeWindow(app->backend.window);
    } else {
        volume_osd_hide();
        audio_init();
        audio_set_enabled(app->config.sound);
        audio_set_volume(app->config.volume);
        if (!session_mode()) {
            SDL_RestoreWindow(app->backend.window);
            SDL_RaiseWindow(app->backend.window);
        }
        SDL_ShowCursor();
        backend_refresh_size(&app->backend);
        app->backend.resized = false;
        if (rebuild) app_rebuild(app);
        app_notify_last_exit(app);
    }
}

void app_set_ui_suspended(App *app, bool suspended)
{
    app_set_ui_suspended_ex(app, suspended, true);
}

void app_refresh_runtime(App *app)
{
    if (app->shot_preview_active || app->control_app_overlay_active) return;
    if (lock_screen_is_active(app)) return;
    char *path = apps_runtime_path();
    bool has_state = file_exists(path);
    free(path);
    if (!has_state) return;
    apps_runtime_read(&app->runtime);
    if (strcmp(app->runtime.foreground, "taiji") == 0) {
        if (app->ui_suspended) app_set_ui_suspended(app, false);
    } else if (strcmp(app->runtime.foreground, "app") == 0 ||
               strcmp(app->runtime.foreground, "music") == 0) {
        if (!app->ui_suspended) app_set_ui_suspended(app, true);
    }
}

static char *runtime_file(const char *name)
{
    char *state = apps_runtime_path();
    char *dir = path_dirname_dup(state);
    mkdir_p(dir);
    char *path = path_join(dir, name);
    free(state);
    free(dir);
    return path;
}

static void app_notify_last_exit(App *app)
{
    if (!app) return;
    char *ep = runtime_file("last_exit");
    char *np = runtime_file("last_exit_name");
    char *tp = runtime_file("last_exit_time");
    char *edata = read_file(ep, NULL);
    char *ndata = read_file(np, NULL);
    char *tdata = read_file(tp, NULL);
    int code = edata ? atoi(edata) : 0;
    long stamp = tdata ? atol(tdata) : 0;
    char *name = ndata ? str_trim(ndata) : NULL;
    bool fresh = stamp == 0 || labs((long)time(NULL) - stamp) <= 30;
    if (code > 0 && code < 128 && fresh) {
        char msg[256];
        snprintf(msg, sizeof(msg), "%s 启动失败（退出码 %d）",
                 (name && *name) ? name : "应用", code);
        ui_toast(app, msg);
    }
    if (ep) unlink(ep);
    if (np) unlink(np);
    if (tp) unlink(tp);
    free(ep); free(np); free(tp);
    free(edata); free(ndata); free(tdata);
}

static bool request_handoff(App *app, AppEntry *entry)
{
    char *helper = getenv("TAIJI_APP_HELPER");
    char *hpath = helper && *helper ? xstrdup(helper) : xstrdup("/usr/libexec/taiji/taiji-run-app");
    if (access(hpath, X_OK) != 0) {
        free(hpath);
        return false;
    }
    char *qid = shell_quote(entry->id);
    char *qret = shell_quote(apps_return_name(entry->on_return));
    char *qcmd = shell_quote(entry->command);
    char *script = xasprintf("#!/bin/sh\nexec %s %s handoff %s %s\n",
                             hpath, qid, qret, qcmd);
    char *pending = runtime_file("handoff");
    bool ok = write_file_atomic(pending, script, strlen(script));
    if (ok) chmod(pending, 0700);
    free(pending);
    free(script);
    free(qid); free(qret); free(qcmd); free(hpath);
    if (!ok) return false;

    char *resume = runtime_file("resume_screen");
    const char *screen = app->screen == SCREEN_APPS ? "apps" :
                         app->screen == SCREEN_SETTINGS ? "settings" : "home";
    write_file_atomic(resume, screen, strlen(screen));
    free(resume);

    app->exit_code = 77;
    app->backend.running = false;
    return true;
}

static void launch_external_entry(App *app, AppEntry *entry)
{
    app_capture_self_preview();
    bool handoff = entry->mode == APP_MODE_HANDOFF && !entry->background;
    if (entry->mode == APP_MODE_AUTO && !entry->background) {
        if (app->config.app_mode == 2) handoff = true;
        else if (app->config.app_mode == 1) handoff = false;
        else handoff = app->config.low_power && entry->heavy;
    }
    if (handoff && session_mode() && launcher_session_available()) {
        if (request_handoff(app, entry)) {
            entry->last_run = (long long)time(NULL);
            apps_save(&app->apps);
            audio_play(SND_ENTER);
            return;
        }
        ui_toast(app, "接管模式启动失败，改为常驻模式");
    }

    char *error = NULL;
    if (!launcher_start_app(&app->launcher, entry, &error)) {
        ui_toast(app, error ? error : "启动失败");
        free(error);
        audio_play(SND_BACK);
        return;
    }
    entry->last_run = (long long)time(NULL);
    apps_save(&app->apps);
    snprintf(app->active_app_id, sizeof(app->active_app_id), "%s", entry->id);
    app->launch_started = (int64_t)time(NULL);
    audio_play(SND_ENTER);
    char msg[512];
    if (entry->background) {
        snprintf(msg, sizeof(msg), "已后台启动 %s", entry->name);
        ui_toast(app, msg);
        return;
    }
    /* Commit one coherent frame (focus ring + footer name) before the window is
     * minimized, otherwise the compositor keeps showing a half-updated frame
     * with the old selection in the footer. */
    ui_update_apps(app);
    lv_refr_now(NULL);
    backend_present(&app->backend);
    app_set_ui_suspended(app, true);
    snprintf(msg, sizeof(msg), "正在启动 %s", entry->name);
    ui_toast(app, msg);
}

static int64_t ssh_mono_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t g_ssh_state_checked_ms;
static bool g_ssh_state_active;

static void ssh_service_cache_set(bool active)
{
    g_ssh_state_active = active;
    g_ssh_state_checked_ms = ssh_mono_ms();
    if (g_ssh_state_checked_ms == 0) g_ssh_state_checked_ms = 1;
}

static bool ssh_service_query_active(void)
{
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > 2) close(nullfd);
        }
        execl("/usr/bin/systemctl", "systemctl", "is-active", "--quiet",
              "sshd.service", (char *)NULL);
        _exit(127);
    }
    int status = 0;
    pid_t wr;
    do {
        wr = waitpid(pid, &status, 0);
    } while (wr < 0 && errno == EINTR);
    return wr == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool ssh_service_active(bool force)
{
    /* Querying systemctl forks a child; only do it on category entry, after
     * start/stop, or when the cache is still empty.  row_info is called on
     * every redraw and must not spawn a process periodically. */
    if (force || g_ssh_state_checked_ms == 0)
        ssh_service_cache_set(ssh_service_query_active());
    return g_ssh_state_active;
}

static const char *default_ssh_user(void)
{
    struct passwd *pw = getpwuid(getuid());
    return (pw && pw->pw_name && pw->pw_name[0]) ? pw->pw_name : "armdeck";
}

static bool ssh_user_valid(const char *user)
{
    if (!user || !*user || strlen(user) > 32) return false;
    if (user[0] == '-') return false;
    for (const unsigned char *p = (const unsigned char *)user; *p; p++) {
        unsigned char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static void app_ssh_service_start(App *app)
{
    if (!app) return;
    char user[64];
    snprintf(user, sizeof(user), "%s",
             app->config.ssh_user[0] ? app->config.ssh_user
                                     : default_ssh_user());
    struct passwd *pw = getpwnam(user);
    if (!ssh_user_valid(user) || !pw) {
        ui_toast(app, "SSH 用户不存在，请重新设置");
        return;
    }
    if (pw->pw_uid != geteuid()) {
        ui_toast(app, "SSH 用户只能使用当前用户");
        return;
    }
    if (app->config.ssh_password[0] &&
        strpbrk(app->config.ssh_password, "\n\r:")) {
        ui_toast(app, "SSH 密码包含不支持的字符，请重新设置");
        return;
    }
    int port = app->config.ssh_port;
    if (port < 1 || port > 65535) port = 22;
    char err[256] = "";
    if (!hwctl_ssh_service(user, app->config.ssh_password, port,
                           err, sizeof(err))) {
        ui_toast(app, err[0] ? err : "启动 SSH 服务失败");
        return;
    }
    ssh_service_cache_set(true);
    char msg[192];
    if (i18n_language() == 1)
        snprintf(msg, sizeof(msg), "SSH service started (user %s, port %d)",
                 user, port);
    else
        snprintf(msg, sizeof(msg), "SSH 服务已启动（用户 %s，端口 %d）",
                 user, port);
    ui_toast(app, msg);
    ui_update_settings(app);
}

static void app_ssh_service_stop(App *app)
{
    if (!app) return;
    char err[256] = "";
    if (!hwctl_ssh_stop(err, sizeof(err))) {
        ui_toast(app, err[0] ? err : "停止 SSH 服务失败");
        ssh_service_cache_set(ssh_service_query_active());
        return;
    }
    ssh_service_cache_set(false);
    ui_toast(app, "SSH 服务已停止");
    ui_update_settings(app);
}

void app_launch_external(App *app)
{
    if (app->apps.count == 0) {
        char hint[64];
        ui_button_hint(app, hint, sizeof(hint), "还没有应用，按 {Y} 添加");
        ui_toast(app, hint);
        return;
    }
    AppEntry *entry = app_selected_entry(app);
    if (!entry) return;

    char task_state[32];
    if (session_mode() && app_task_state(app, entry->id, task_state, sizeof(task_state))) {
        app_resume_app(app, entry->id);
        return;
    }

    apps_runtime_read(&app->runtime);
    if (!session_mode()) {
        if (app->launcher.active && app->launcher.external &&
            strcmp(app->launcher.game_id ? app->launcher.game_id : "", entry->id) == 0) {
            if (strcmp(app->runtime.app_state, "paused") == 0 ||
                strcmp(app->runtime.foreground, "taiji") == 0) {
                app_resume_external(app);
            } else {
                ui_toast(app, "应用已经在前台");
            }
            return;
        }
        if (app->launcher.active) {
            ui_toast(app, "已有程序正在运行，请先返回太极");
            return;
        }
    } else {
        if (app->launcher.active && app->launcher.game_session) {
            ui_toast(app, "游戏正在运行，请先返回太极");
            return;
        }
        int max = app->config.max_paused_apps;
        if (max < 1) max = 1;
        if (max > 6) max = 6;
        char oldest[80] = {0};
        int count = app_tasks_scan(app, oldest, sizeof(oldest));
        if (count >= max) {
            snprintf(app->pending_app_id, sizeof(app->pending_app_id), "%s", entry->id);
            snprintf(app->pending_evict_id, sizeof(app->pending_evict_id), "%s",
                     oldest[0] ? oldest : "");
            char body[512];
            snprintf(body, sizeof(body),
                     "最多暂停 %d 个应用。\n是否关闭最久未使用的应用并继续启动「%s」？",
                     max, entry->name);
            app_open_confirm(app, CONFIRM_PAUSE_LIMIT, 0,
                             "暂停应用已达上限", body);
            return;
        }
    }

    launch_external_entry(app, entry);
}

void app_launch_app_entry(App *app, int app_index)
{
    if (!app || app_index < 0 || app_index >= app->apps.count) return;
    char saved_cat[32];
    snprintf(saved_cat, sizeof(saved_cat), "%s", app->app_cat);
    int saved_focus = app->app_focus;
    snprintf(app->app_cat, sizeof(app->app_cat), "%s", "all");
    app_filter_apps(app);
    int pos = -1;
    for (int i = 0; i < app->app_filter_count; i++) {
        if (app->app_filter[i] == app_index) { pos = i; break; }
    }
    if (pos >= 0) {
        app->app_focus = pos;
        app_launch_external(app);
    }
    snprintf(app->app_cat, sizeof(app->app_cat), "%s", saved_cat);
    app_filter_apps(app);
    if (saved_focus >= 0 && saved_focus < app->app_filter_count)
        app->app_focus = saved_focus;
    else if (app->app_filter_count > 0)
        app->app_focus = app->app_filter_count - 1;
    else
        app->app_focus = 0;
}

void app_resume_app(App *app, const char *id)
{
    if (!id || !*id) return;
    AppEntry *rent = apps_find(&app->apps, id);
    if (rent) {
        rent->last_run = (long long)time(NULL);
        apps_save(&app->apps);
    }
    const char *helper = getenv("TAIJI_RESUME_HELPER");
    char *path = helper && *helper ? xstrdup(helper)
                                   : xstrdup("/usr/libexec/taiji/taiji-resume");
    if (access(path, X_OK) != 0) {
        free(path);
        ui_toast(app, "恢复脚本未安装");
        return;
    }
    const char *argv[] = {path, id, NULL};
    spawn_detached(argv);
    free(path);
    app_set_ui_suspended(app, true);
    ui_toast(app, "正在恢复应用");
}

void app_resume_external(App *app)
{
    apps_runtime_read(&app->runtime);
    if (!app->runtime.app_id[0]) {
        ui_toast(app, "没有可恢复的应用");
        return;
    }
    app_resume_app(app, app->runtime.app_id);
}

void app_open_app_editor(App *app, int index)
{
    if (index < 0 || index >= app->apps.count) return;
    bool from_home = (app->screen == SCREEN_HOME && app_layout_is_iisu());
    /* The editor belongs to the app library: if X was pressed from a cached
     * or sidebar-previewed page, pin the real screen so closing B cannot
     * reveal the game library instead.  From Home it stays over Home and
     * gains the extra "移动图标" action row. */
    if (!from_home && app->screen != SCREEN_APPS) app->screen = SCREEN_APPS;
    app->app_edit_from_home = from_home;
    app->desk_on_side = false;
    app->menu_bar_focus = false;
    app->app_edit_index = index;
    app->app_edit_row = 0;
    app->app_edit_page = 0;
    app->modal = MODAL_APP;
    ui_set_input_active(false);
    ui_build_modal(app);
}

/* ── Control center ──────────────────────────────────────────────────────── */

static void app_do_wifi_connect(App *app, const char *ssid, const char *password)
{
    bool to_settings = app->wifi_connect_to_settings;
    app->wifi_connect_to_settings = false;
    char error[256] = {0};
    bool ok = network_wifi_connect(ssid, password, error, sizeof(error));
    network_wifi_scan_async(false);
    backend_set_refresh_limit(&app->backend, app->config.refresh_hz);
    backend_set_render_scale(&app->backend, app->config.render_scale);
    system_status_poll(&app->sys);
    ui_update_status(app);
    app->control_focus = 0;
    if (to_settings && app->screen == SCREEN_SETTINGS) {
        app->modal = MODAL_NONE;
        ui_update_settings(app);
    } else {
        app->modal = MODAL_CONTROL;
        ui_build_modal(app);
    }
    if (ok) {
        char msg[256];
        snprintf(msg, sizeof(msg), "已连接 Wi-Fi：%s", ssid);
        ui_toast(app, msg);
    } else {
        ui_toast(app, error[0] ? error : "Wi-Fi 连接失败");
    }
}

static int mode_index_of(const bool modes[3], int mode)
{
    int idx = 0;
    for (int i = 0; i < 3; i++) {
        if (!modes[i]) continue;
        if (i == mode) return idx;
        idx++;
    }
    return 0;
}

static void app_control_open_section_state(App *app, int row);

static void app_open_control_center_view_full(App *app, int view)
{
    app->scx.pane = 0;
    app->control_return_status = false;
    app->control_osd = false;

    /* The R2 control centre is the single home for connectivity, power and
     * volume.  The old battery/volume entry points now select their row in
     * this panel instead of opening separate dialogs. */
    bool main_view = view == STATUS_WIFI || view == STATUS_BATTERY ||
                     view == STATUS_VOLUME || view == STATUS_PAD;
    if (main_view) {
        /* Use the cached radio state updated by the periodic status poll so
         * opening the control centre never waits on nmcli/bluetoothctl. */
        if (!app->bt.available) bluetooth_radio(&app->bt);
        if (app->wifi.count == 0) {
            snprintf(app->wifi.message, sizeof(app->wifi.message), "正在扫描 Wi-Fi...");
        }
        if (app->bt.count == 0) {
            snprintf(app->bt.message, sizeof(app->bt.message), "正在扫描蓝牙...");
        }
        network_wifi_scan_async(false);
        /* 只有列表为空时才真正 discovery；否则先显示 BlueZ 缓存，避免每次
         * 打开面板都等待 7 秒扫描。 */
        bluetooth_scan_async(app->bt.count == 0);
        app->control_view = STATUS_WIFI;
        app->control_row = view == STATUS_BATTERY ? 2 :
                           view == STATUS_VOLUME ? 3 :
                           view == STATUS_PAD ? 4 : 0;
        app->control_radio = 0;
        app->control_col = 0;
        app->control_focus = 0;
        app->control_expanded = true;
        app->control_subview = false;
        if (view == STATUS_VOLUME && !app->sysvol.available)
            system_volume_poll(&app->sysvol);
        gamepad_profile_refresh_if_stale(2000);
    } else {
        app->control_view = view;
        app->control_focus = 0;
    }
    app->status_on_bar = false;
    app->control_opened_at = lv_tick_get();
    app_jl_refresh(app, false);
    app->modal = MODAL_CONTROL;
    ui_set_input_active(false);
    ui_build_modal(app);
}

void app_open_control_center_view(App *app, int view)
{
    if (!app || app->ui_suspended) return;
    app_open_control_center_view_full(app, view);
}

/* Open the control centre above a fullscreen app without switching back to
 * Taiji.  The foreground process is paused while the control layer is up so
 * controller input cannot leak into the game; Taiji's window stays hidden and
 * the compositor layer blurs the live app frame behind the panel. */
static void app_open_control_center_overlay(App *app)
{
    if (!app || app->oobe || app->shot_preview_active ||
        app->control_app_overlay_active || gallery_preview_active())
        return;
    apps_runtime_read(&app->runtime);
    bool fg_app = strcmp(app->runtime.foreground, "app") == 0 ||
                  strcmp(app->runtime.foreground, "music") == 0;
    if (!fg_app) {
        if (!app->ui_suspended && app->modal == MODAL_NONE) {
            app_open_control_center_view(app, STATUS_WIFI);
            audio_play(SND_ENTER);
        }
        return;
    }
    if (app->modal != MODAL_NONE) return;
    pid_t stop_target = 0;
    bool stopped = false;
    pid_t pid = (pid_t)app->runtime.pid;
    pid_t pgid = (pid_t)app->runtime.pgid;
    if (pgid > 0 && kill(-pgid, SIGSTOP) == 0) {
        stopped = true;
        stop_target = -pgid;
    } else if (pid > 0 && kill(pid, SIGSTOP) == 0) {
        stopped = true;
        stop_target = pid;
    }
    app->control_app_overlay_active = true;
    app->control_overlay_paused = true;
    app->control_overlay_stopped = stopped;
    app->control_overlay_stop_target = (int)stop_target;
    if (app->ui_suspended)
        app_set_ui_suspended_ex(app, false, false);
    app_open_control_center_view_full(app, STATUS_WIFI);
    audio_play(SND_ENTER);
}

static void spawn_power_action(const char *action)
{
    const char *helper = getenv("TAIJI_POWER_HELPER");
    char *path = helper && *helper ? xstrdup(helper)
                                   : xstrdup("/usr/libexec/taiji/taiji-power");
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (access(path, X_OK) == 0)
            execl(path, path, action, (char *)NULL);
#ifdef __APPLE__
        const char *cmd = NULL;
        if (strcmp(action, "sleep") == 0) cmd = "pmset sleepnow";
        else if (strcmp(action, "reboot") == 0)
            cmd = "osascript -e 'tell application \"System Events\" to restart'";
        else if (strcmp(action, "poweroff") == 0)
            cmd = "osascript -e 'tell application \"System Events\" to shut down'";
        else if (strcmp(action, "logout") == 0)
            cmd = "osascript -e 'tell application \"System Events\" to log out'";
#else
        const char *cmd = NULL;
        if (strcmp(action, "sleep") == 0) cmd = "loginctl suspend || systemctl suspend";
        else if (strcmp(action, "reboot") == 0) cmd = "systemctl reboot";
        else if (strcmp(action, "poweroff") == 0) cmd = "systemctl poweroff";
        else if (strcmp(action, "logout") == 0)
            cmd = "loginctl terminate-session \"${XDG_SESSION_ID:-}\" || systemctl --user exit";
#endif
        if (cmd) execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    free(path);
}

static bool app_reboot_target_available(void)
{
    return access("/usr/local/bin/armdeck-reboot-target", X_OK) == 0 ||
           access("/bin/armdeck-reboot-target", X_OK) == 0;
}

bool app_reboot_platform_is_qcom(void)
{
    static const char *const paths[] = {
        "/proc/device-tree/compatible",
        "/sys/firmware/devicetree/base/compatible",
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        char buf[2048];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        if (n == 0) continue;
        for (size_t j = 0; j < n; j++)
            if (buf[j] == '\0') buf[j] = ' ';
        buf[n] = '\0';
        return strstr(buf, "qcom,") != NULL;
    }
    return false;
}

void app_open_power_menu(App *app)
{
    /* Long-press power keeps the system dialog: sleep / reboot / power off /
     * log out.  The control-centre power pane is only for tuning. */
    if (lock_screen_is_active(app)) {
        /* Wake the lock UI if it was CRT-dimmed and reset partial unlock
         * progress so D-pad presses inside the power menu cannot unlock. */
        lock_screen_wake(app);
    }
    if (app->modal != MODAL_NONE) app_close_modal(app);
    app->power_focus = 0;
    app->power_submenu = 0;
    app->modal = MODAL_POWER;
    ui_build_modal(app);
}

void app_power_menu_activate(App *app, int index)
{
    if (!app) return;
    if (app->power_submenu == 0) {
        if (index < 0 || index > 3) return;
        if (index == 1 && app_reboot_target_available()) {
            app->power_submenu = 1;
            app->power_focus = 0;
            ui_build_modal(app);
            return;
        }
        app_power_action(app, index);
        return;
    }
    if (index < 0 || index > 2) return;
    if (index == 0) app_power_action(app, 1);          /* direct reboot */
    else if (index == 1) app_power_action(app, 4);     /* reboot to Android */
    else app_power_action(app, 5);                     /* LK on MTK / ABL on QCOM */
}

void app_power_action(App *app, int action)
{
    static const char *names[4] = {"sleep", "reboot", "poweroff", "logout"};
    if (action >= 0 && action < 4) {
        app_close_modal(app);
        spawn_power_action(names[action]);
        return;
    }
    if (action == 4 || action == 5) {
        const char *target = action == 4 ? "android"
                            : (app_reboot_platform_is_qcom() ? "abl" : "lk");
        app_close_modal(app);
        if (!hwctl_reboot_target(target))
            ui_toast(app, "无法执行重启操作");
        return;
    }
}

/* ── Auto screen-off ────────────────────────────────────────────────────── */

static void app_auto_off_note_activity(App *app)
{
    if (!app) return;
    app->idle_last_activity_ms = lv_tick_get();
}

static void app_auto_screen_off_begin(App *app)
{
    if (!app || app->oobe || lock_screen_is_active(app) ||
        app->auto_off_pending)
        return;
    app->idle_last_activity_ms = lv_tick_get();
    app->auto_off_pending = true;
    app->auto_off_pending_since = lv_tick_get();
    if (!power_lock_request_lock(app, "idle")) {
        /* Local fallback (powerd unavailable) has already shown the lock
         * screen with epoch 0; play the same CRT collapse ourselves. */
        (void)lock_screen_start_crt(app);
    }
}

static void app_auto_screen_off_tick(App *app)
{
    if (!app) return;
    uint32_t now = lv_tick_get();
    /* Pointer/touch input updates backend.mouse_last directly instead of
     * going through app_input(), so mirror it into the idle timer here. */
    uint32_t mouse = app->backend.mouse_last;
    if (mouse != app->idle_last_mouse_ms) {
        app->idle_last_mouse_ms = mouse;
        if (mouse) app->idle_last_activity_ms = now;
    }

    if (app->auto_off_pending) {
        if (!lock_screen_ui_visible(app)) {
            /* Safety: if powerd never delivered the lock reply/signal, show
             * the local lock screen instead of waiting forever. */
            if ((uint32_t)(now - app->auto_off_pending_since) > 2500u) {
                app->auto_off_pending_since = now;
                lock_screen_enter_epoch(app, 0);
                (void)lock_screen_start_crt(app);
            }
            return;
        }
        if (lock_screen_crt_playing(app)) return;
        if (!app->lock.crt_hold) {
            if (lock_screen_start_crt(app)) return;
            /* CRT unavailable (reduced motion / no presenter): blank now. */
        }
        (void)screen_power_off();
        app->auto_off_pending = false;
        return;
    }

    bool suspend_timer = app->oobe || app->ui_suspended ||
                         lock_screen_is_active(app) ||
                         app->shot_preview_active ||
                         app->modal == MODAL_POWER;
    if (suspend_timer) {
        app->idle_last_activity_ms = now;
        return;
    }
    int timeout_sec = app->config.auto_screen_off_sec;
    if (timeout_sec <= 0) return;
    if (!app->idle_last_activity_ms) app->idle_last_activity_ms = now;
    if ((uint32_t)(now - app->idle_last_activity_ms) >=
        (uint32_t)timeout_sec * 1000u)
        app_auto_screen_off_begin(app);
}

static bool power_request_pending(char *path, size_t path_size)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime && *runtime)
        snprintf(path, path_size, "%s/taiji/power_request", runtime);
    else
        snprintf(path, path_size, "/tmp/taiji/power_request");
    return access(path, F_OK) == 0;
}

static void session_request_path(const char *name, bool targeted,
                                 char *path, size_t path_size)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const char *base = (runtime && *runtime) ? runtime : "/tmp";
    if (targeted)
        snprintf(path, path_size, "%s/taiji/%s.%ld", base, name, (long)getpid());
    else
        snprintf(path, path_size, "%s/taiji/%s", base, name);
}

static bool session_request_pending(const char *name, char *path, size_t path_size)
{
    /* Targeted request first: the session scripts address the Taiji window
     * they just focused, so a second instance cannot swallow the request. */
    session_request_path(name, true, path, path_size);
    if (access(path, F_OK) == 0) return true;
    session_request_path(name, false, path, path_size);
    return access(path, F_OK) == 0;
}

static void session_request_clear(const char *name)
{
    char path[512];
    session_request_path(name, true, path, sizeof(path));
    unlink(path);
    session_request_path(name, false, path, sizeof(path));
    unlink(path);
}

/* ── Multitask overview ──────────────────────────────────────────────────── */

static void spawn_detached(const char *const argv[])
{
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
}

/* ── External volume OSD ────────────────────────────────────────────────── */

static bool osd_socket_path(char *path, size_t size)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    snprintf(path, size, "%s/taiji/osd.sock", rt);
    return true;
}

static bool osd_send(const char *msg)
{
    char path[PATH_MAX];
    if (!osd_socket_path(path, sizeof(path))) return false;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(path);
    if (plen >= sizeof(addr.sun_path)) plen = sizeof(addr.sun_path) - 1;
    memcpy(addr.sun_path, path, plen);
    addr.sun_path[plen] = '\0';
    ssize_t n = sendto(fd, msg, strlen(msg), 0,
                       (struct sockaddr *)&addr, sizeof(addr));
    if (n < 0) fprintf(stderr, "[taiji] osd send failed: %s (%s)\n", path, strerror(errno));
    close(fd);
    return n == (ssize_t)strlen(msg);
}

static bool control_overlay_send(const char *msg)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/control.sock", rt);
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(path);
    if (plen >= sizeof(addr.sun_path)) plen = sizeof(addr.sun_path) - 1;
    memcpy(addr.sun_path, path, plen);
    addr.sun_path[plen] = '\0';
    ssize_t n = sendto(fd, msg, strlen(msg), 0,
                       (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return n == (ssize_t)strlen(msg);
}

/* One datagram to the dialog overlay: the compositor gives that layer the
 * live frosted backdrop, so the sheet refracts the real page (the same path
 * the control centre uses).  Field-separated with 0x1f. */
bool dialog_overlay_send(const char *msg)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/dialog.sock", rt);
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(path);
    if (plen >= sizeof(addr.sun_path)) plen = sizeof(addr.sun_path) - 1;
    memcpy(addr.sun_path, path, plen);
    addr.sun_path[plen] = '\0';
    ssize_t n = sendto(fd, msg, strlen(msg), 0,
                       (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return n == (ssize_t)strlen(msg);
}

static int control_overlay_connected_wifi(App *app)
{
    for (int i = 0; i < app->wifi.count; i++)
        if (app->wifi.items[i].active) return 1;
    return 0;
}

static int control_overlay_connected_bt(App *app)
{
    for (int i = 0; i < app->bt.count; i++)
        if (app->bt.items[i].connected) return 1;
    return 0;
}

/* Scans can return devices in a different order.  Keep the rows the user is
 * already looking at in place and append new devices at the end, so moving
 * the focus in the list does not silently select a different device. */
static void wifi_preserve_order(WifiState *next, const WifiState *prev)
{
    WifiNetwork out[64];
    bool used[64] = {false};
    int n = 0;
    for (int i = 0; i < prev->count && n < 64; i++) {
        for (int j = 0; j < next->count && j < 64; j++) {
            if (!used[j] && strcmp(prev->items[i].ssid, next->items[j].ssid) == 0) {
                out[n++] = next->items[j];
                used[j] = true;
                break;
            }
        }
    }
    for (int j = 0; j < next->count && j < 64 && n < 64; j++)
        if (!used[j]) out[n++] = next->items[j];
    memcpy(next->items, out, (size_t)n * sizeof(out[0]));
    next->count = n;
}

static void bt_preserve_order(BtState *next, const BtState *prev)
{
    BtDevice out[64];
    bool used[64] = {false};
    int n = 0;
    for (int i = 0; i < prev->count && n < 64; i++) {
        for (int j = 0; j < next->count && j < 64; j++) {
            if (!used[j] && strcmp(prev->items[i].address, next->items[j].address) == 0) {
                out[n++] = next->items[j];
                used[j] = true;
                break;
            }
        }
    }
    for (int j = 0; j < next->count && j < 64 && n < 64; j++)
        if (!used[j]) out[n++] = next->items[j];
    memcpy(next->items, out, (size_t)n * sizeof(out[0]));
    next->count = n;
}

bool g_control_overlay_active;

/* The overlay protocol is a single datagram.  Device names may contain the
 * separators we use, so scrub them on the way out; ASCII 0x1f separates the
 * fields of one item (name / flags / signal) and 0x1e separates items. */
#define OVERLAY_LIST_MAX 24

static void overlay_field(char *dst, size_t cap, const char *src)
{
    if (!src) src = "";
    size_t o = 0;
    for (; *src && o + 1 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == 0x1e || c == 0x1f || c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        dst[o++] = (char)c;
    }
    dst[o] = '\0';
}

static size_t overlay_append(char *buf, size_t cap, size_t off,
                             const char *fmt, ...)
{
    if (off >= cap) return off;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + off, cap - off, fmt, ap);
    va_end(ap);
    if (n < 0) return off;
    off += (size_t)n;
    if (off >= cap) off = cap - 1;
    return off;
}

static void overlay_add_volume_rows(App *app, char *msg, size_t cap, size_t *off)
{
    VolRow rows[64];
    int n = app_volume_rows(app, rows, 64);
    const AudioGraph *g = &app->audio;
    int def_src = 0;
    for (int i = 0; i < g->source_count; i++)
        if (g->sources[i].is_default) { def_src = i; break; }

    for (int i = 0; i < n; i++) {
        VolRow vr = rows[i];
        char label[96] = "";
        char value[96] = "";
        int pct = -1;
        int muted = 0, selected = 0, expandable = 0, expanded = 0;
        switch (vr.kind) {
        case VOL_ROW_MASTER:
            snprintf(label, sizeof(label), "主音量");
            pct = app->sysvol.percent;
            muted = app->sysvol.muted;
            break;
        case VOL_ROW_OUTPUT:
            snprintf(label, sizeof(label), "输出设备");
            if (g->sink_count == 0) {
                snprintf(value, sizeof(value), "无");
            } else {
                for (int k = 0; k < g->sink_count; k++)
                    if (g->sinks[k].is_default) {
                        snprintf(value, sizeof(value), "%s", g->sinks[k].name);
                        break;
                    }
            }
            expandable = g->sink_count > 0;
            expanded = app->vol_out_open;
            break;
        case VOL_ROW_SINK: {
            int si = vr.index;
            if (si >= 0 && si < g->sink_count) {
                snprintf(label, sizeof(label), "%s", g->sinks[si].name);
                pct = g->sinks[si].percent;
                muted = g->sinks[si].muted;
                selected = g->sinks[si].is_default;
            }
            break;
        }
        case VOL_ROW_INPUT:
            snprintf(label, sizeof(label), "输入设备");
            if (g->source_count == 0)
                snprintf(value, sizeof(value), "无");
            else
                snprintf(value, sizeof(value), "%s", g->sources[def_src].name);
            expandable = g->source_count > 0;
            expanded = app->vol_in_open;
            break;
        case VOL_ROW_SOURCE: {
            int si = vr.index;
            if (si >= 0 && si < g->source_count) {
                snprintf(label, sizeof(label), "%s", g->sources[si].name);
                pct = g->sources[si].percent;
                muted = g->sources[si].muted;
                selected = g->sources[si].is_default;
            }
            break;
        }
        case VOL_ROW_APPS:
            snprintf(label, sizeof(label), "应用程序");
            if (g->app_count == 0) snprintf(value, sizeof(value), "无");
            else snprintf(value, sizeof(value), "%d 个", g->app_count);
            expandable = g->app_count > 0;
            expanded = app->vol_apps_open;
            break;
        case VOL_ROW_APP: {
            int ai = vr.index;
            if (ai >= 0 && ai < g->app_count) {
                snprintf(label, sizeof(label), "%s", g->apps[ai].name);
                pct = g->apps[ai].percent;
                muted = g->apps[ai].muted;
            }
            break;
        }
        default:
            break;
        }
        char lfield[128], vfield[128];
        overlay_field(lfield, sizeof(lfield), label);
        overlay_field(vfield, sizeof(vfield), value);
        *off = overlay_append(msg, cap, *off,
            "V\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%s\x1f%s\n",
            (int)vr.kind, vr.index, pct, muted, selected, expandable,
            expanded, lfield, vfield);
    }
}

/* While the control centre layer is on screen the page underneath is fully
 * covered.  Pause LVGL's refresh timer so the kiosk stops re-rendering and
 * uploading a 1080p page every frame; the compositor then keeps the glass
 * backdrop static instead of rebuilding it at 60 Hz. */
static void control_overlay_pause_refresh(bool pause)
{
    lv_display_t *d = lv_display_get_default();
    if (!d) return;
    lv_timer_t *rt = lv_display_get_refr_timer(d);
    if (!rt) return;
    if (pause) lv_timer_pause(rt);
    else lv_timer_resume(rt);
}

void app_control_overlay_update(App *app)
{
    if (!app || app->modal != MODAL_CONTROL) return;
    /* During the close fade the modal is still MODAL_CONTROL; pushing another
     * show here would re-map the overlay after hide and leave the page paused
     * forever (the "back freezes the UI" bug). */
    if (app->modal_closing || app->control_closing) return;
    if (!g_control_overlay_active) {
        /* Building the hidden in-app control panel can leave the presenter
         * ring parked on one of its (invisible) rows, which then survives on
         * the page after the overlay closes.  Clear it as the overlay takes
         * over. */
        ui_focus_clear();
        backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
        control_overlay_pause_refresh(true);
        /* Remember where the page focus was so closing can put it back. */
        app->control_focus_saved = true;
        app->control_prev_desk_on_side = app->desk_on_side;
        app->control_prev_menu_bar = app->menu_bar_focus;
        app->control_prev_home_section = app->home_section;
        app->control_prev_home_focus = app->home_focus;
    }
    g_control_overlay_active = true;

    int total = 0;
    if (app->control_row == 0) total = app->wifi.count;
    else if (app->control_row == 1) total = app->bt.count;
    if (total < 0) total = 0;

    int first = 0;
    int count = total;
    if (count > OVERLAY_LIST_MAX) {
        count = OVERLAY_LIST_MAX;
        first = app->control_focus - count / 2;
        if (first < 0) first = 0;
        if (first > total - count) first = total - count;
    }
    if (app->control_focus >= 0 && app->control_focus < total &&
        (app->control_focus < first || app->control_focus >= first + count)) {
        first = app->control_focus - count / 2;
        if (first < 0) first = 0;
        if (first > total - count) first = total - count;
    }

    char wifi_ssid[128], bt_name[128];
    overlay_field(wifi_ssid, sizeof(wifi_ssid),
                  app->wifi.current_ssid[0] ? app->wifi.current_ssid : "");
    const char *bn = "";
    for (int i = 0; i < app->bt.count; i++)
        if (app->bt.items[i].connected) { bn = app->bt.items[i].name; break; }
    overlay_field(bt_name, sizeof(bt_name), bn);

    char health_label[64];
    overlay_field(health_label, sizeof(health_label),
                  app->sys.battery_health_label);

    scx_refresh_status(app);
    char scx_status[160], scx_warn[256];
    scx_status_text(app, scx_status, sizeof(scx_status),
                    scx_warn, sizeof(scx_warn));
    overlay_field(scx_status, sizeof(scx_status), scx_status);
    overlay_field(scx_warn, sizeof(scx_warn), scx_warn);
    int scx_phase_code = 4;
    if (strcmp(app->scx.phase, "disabled") == 0) scx_phase_code = 0;
    else if (strcmp(app->scx.phase, "enabling") == 0) scx_phase_code = 1;
    else if (strcmp(app->scx.phase, "enabled") == 0) scx_phase_code = 2;
    else if (strcmp(app->scx.phase, "disabling") == 0) scx_phase_code = 3;

    char gpad_status[192], gpad_msg[192];
    overlay_field(gpad_status, sizeof(gpad_status),
                  gamepad_profile_status_line());
    overlay_field(gpad_msg, sizeof(gpad_msg),
                  gamepad_profile_last_message());
    char jl_color_f[32], jl_effect_f[64], jl_mode_f[16], jl_dev_f[128];
    overlay_field(jl_color_f, sizeof(jl_color_f), app->config.jl_color);
    overlay_field(jl_effect_f, sizeof(jl_effect_f),
                  app_jl_effect_label(app->config.jl_effect));
    overlay_field(jl_mode_f, sizeof(jl_mode_f), app->config.jl_mode);
    overlay_field(jl_dev_f, sizeof(jl_dev_f),
                  app->jl.device_name[0] ? app->jl.device_name : "");
    char msg[32768];
    size_t off = 0;
    off = overlay_append(msg, sizeof(msg), off,
        "H\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d"
        "\x1f%d\x1f%d\x1f%s\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d"
        "\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d"
        "\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%s\x1f%s"
        "\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d"
        "\x1f%d\x1f%d\x1f%s\x1f%s\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d\x1f%d"
        "\x1f%d\x1f%d\x1f%s\x1f%s"
        "\x1f%d\x1f%d\x1f%d\x1f%s\x1f%s\x1f%s\x1f%s\n",
        app->control_row, app->control_col, app->control_focus,
        control_overlay_connected_wifi(app),
        control_overlay_connected_bt(app),
        app->sys.battery, app->sysvol.percent, first, count,
        app->sys.charging ? 1 : 0, app->sys.battery_health, health_label,
        system_brightness_get(), system_brightness_available() ? 1 : 0,
        app->fan.available ? 1 : 0, app->fan.manual ? 1 : 0,
        app->fan.percent, app->fan.temp_c, app->config.fan_persist ? 1 : 0,
        app->perf.available ? 1 : 0, app->perf.mode,
        perf_mode_count(&app->perf), app->gpu.available ? 1 : 0,
        app->gpu.mode, gpu_mode_count(&app->gpu),
        app->power_module, app->power_row, app->power_adv_open ? 1 : 0,
        app->adv_focus, app->config.freq_persist ? 1 : 0,
        app->sysvol.available ? 1 : 0, app->sysvol.muted ? 1 : 0,
        wifi_ssid, bt_name,
        app->scx.available ? 1 : 0, app->scx.pane,
        app->scx.sched_focus, app->scx.mode_focus,
        app->scx.saved_sched, app->scx.saved_mode,
        app->scx.actual_sched, app->scx.actual_mode,
        scx_phase_code, app->scx.running ? 1 : 0, app->scx.pane_sched,
        scx_status, scx_warn,
        network_wifi_scanning() ? 1 : 0,
        bluetooth_scanning() ? 1 : 0,
        app->wifi.available ? 1 : 0, app->wifi.enabled ? 1 : 0,
        app->bt.available ? 1 : 0, app->bt.enabled ? 1 : 0,
        gamepad_profile_current_id(), gamepad_profile_switching() ? 1 : 0,
        gpad_status, gpad_msg,
        app->jl.supported ? 1 : 0,
        app->jl.any_on ? 1 : 0,
        app->config.jl_brightness,
        jl_color_f, jl_effect_f, jl_mode_f, jl_dev_f);

    int sent = 0;
    for (int i = 0; i < count; i++) {
        int idx = first + i;
        char name[192];
        int flags = 0;
        int signal = 0;
        if (app->control_row == 0) {
            const WifiNetwork *nw = &app->wifi.items[idx];
            overlay_field(name, sizeof(name),
                          nw->ssid[0] ? nw->ssid : "(隐藏网络)");
            if (nw->active) flags |= 1;
            if (nw->secure) flags |= 2;
            signal = nw->signal;
        } else {
            const BtDevice *d = &app->bt.items[idx];
            const char *label = d->name[0] ? d->name :
                                (d->address[0] ? d->address : "未知设备");
            overlay_field(name, sizeof(name), label);
            if (d->connected) flags |= 1;
            if (d->paired) flags |= 2;
        }
        off = overlay_append(msg, sizeof(msg), off,
                             "I\x1f%s\x1f%d\x1f%d\n", name, flags, signal);
        sent++;
    }
    (void)sent;

    if (app->perf.available) {
        off = overlay_append(msg, sizeof(msg), off, "P\x1f" "cpu");
        int n = perf_mode_count(&app->perf);
        for (int i = 0; i < n; i++) {
            int mode = perf_mode_at(&app->perf, i);
            char lab[48];
            overlay_field(lab, sizeof(lab), perf_mode_label(mode));
            off = overlay_append(msg, sizeof(msg), off, "\x1f%s\x1f%d",
                                 lab, mode);
        }
        off = overlay_append(msg, sizeof(msg), off, "\n");
    }
    if (app->gpu.available) {
        off = overlay_append(msg, sizeof(msg), off, "P\x1fgpu");
        int n = gpu_mode_count(&app->gpu);
        for (int i = 0; i < n; i++) {
            int mode = gpu_mode_at(&app->gpu, i);
            char lab[48];
            overlay_field(lab, sizeof(lab), gpu_mode_label(mode));
            off = overlay_append(msg, sizeof(msg), off, "\x1f%s\x1f%d",
                                 lab, mode);
        }
        off = overlay_append(msg, sizeof(msg), off, "\n");
    }

    for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
        const PerfCluster *c = perf_cluster_at(&app->perf, i);
        if (!c || c->freq_count <= 0) continue;
        int cur = 0;
        for (int k = 0; k < c->freq_count; k++)
            if (c->freqs[k] <= c->max_freq) cur = k;
        char lab[48];
        overlay_field(lab, sizeof(lab), c->label);
        off = overlay_append(msg, sizeof(msg), off,
            "A\x1f" "0\x1f%d\x1f%s\x1f%d\x1f%d\x1f%ld\x1fmhz\n",
            i, lab, cur, c->freq_count - 1, c->max_freq / 1000);
    }
    if (gpu_has_freq_control(&app->gpu)) {
        int gc = gpu_freq_count(&app->gpu);
        int gidx = gpu_freq_current_index(&app->gpu);
        int disp;
        const char *unit;
        if (gpu_freq_is_level(&app->gpu)) {
            disp = gidx + 1;
            unit = "level";
        } else {
            disp = (int)(gpu_freq_at(&app->gpu, gidx) / 1000000);
            unit = "mhz";
        }
        off = overlay_append(msg, sizeof(msg), off,
            "A\x1f" "1\x1f" "0\x1f%s\x1f%d\x1f%d\x1f%d\x1f%s\n",
            "GPU 最高", gidx, gc - 1, disp, unit);
    }

    if (app->control_row == 3)
        overlay_add_volume_rows(app, msg, sizeof(msg), &off);

    for (int i = 0; i < scx_sched_count() && off < sizeof(msg) - 256; i++) {
        char label[64], note[128];
        overlay_field(label, sizeof(label), scx_sched_label(i));
        overlay_field(note, sizeof(note), scx_sched_note(i));
        off = overlay_append(msg, sizeof(msg), off,
                             "X\x1fS\x1f%d\x1f%s\x1f%s\x1f%d\n",
                             i, label, note,
                             app->scx.saved_sched == i ? 1 : 0);
    }
    if (app->scx.pane == 2 && app->scx.pane_sched > 0 &&
        off < sizeof(msg) - 256) {
        int mc = scx_sched_mode_count(app->scx.pane_sched);
        for (int i = 0; i < mc && off < sizeof(msg) - 256; i++) {
            char label[96];
            overlay_field(label, sizeof(label),
                          scx_mode_label(app->scx.pane_sched, i));
            int sel = (app->scx.saved_sched == app->scx.pane_sched &&
                       app->scx.saved_mode == i) ? 1 : 0;
            off = overlay_append(msg, sizeof(msg), off,
                                 "X\x1fM\x1f%d\x1f%s\x1f\x1f%d\n",
                                 i, label, sel);
        }
    }

    control_overlay_send(msg);
}

/* ── touch/pointer commands from the overlay ─────────────────────────────── */

static int g_control_cmd_fd = -1;

static void control_cmd_open(void)
{
    if (g_control_cmd_fd >= 0) return;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/taiji", rt);
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/control-cmd.sock", dir);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return;
    }
    chmod(path, 0600);
    g_control_cmd_fd = fd;
}

static void control_volume_set_row(App *app, VolRow row, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (row.kind == VOL_ROW_MASTER) {
        if (!app->sysvol.available) system_volume_poll(&app->sysvol);
        if (app->sysvol.available) system_volume_apply(&app->sysvol, pct);
        return;
    }
    int id = -1;
    if (row.kind == VOL_ROW_SINK && row.index >= 0 &&
        row.index < app->audio.sink_count)
        id = app->audio.sinks[row.index].id;
    else if (row.kind == VOL_ROW_SOURCE && row.index >= 0 &&
             row.index < app->audio.source_count)
        id = app->audio.sources[row.index].id;
    else if (row.kind == VOL_ROW_APP && row.index >= 0 &&
             row.index < app->audio.app_count)
        id = app->audio.apps[row.index].id;
    if (id >= 0 && audio_set_node_volume(id, pct))
        audio_graph_poll(&app->audio);
}

static void control_cmd_dispatch(App *app, char *cmd)
{
    if (!app || app->modal != MODAL_CONTROL) return;
    char word[32] = "";
    int a = -1, b = -1;
    if (strncmp(cmd, "lightcolor ", 11) == 0) {
        const char *arg = cmd + 11;
        char color[32];
        snprintf(color, sizeof(color), "%s", arg);
        char *c = str_trim(color);
        app->control_row = 5;
        app->control_col = 1;
        static const char *const quick_colors[6] = {
            "#ffffff", "#ff0000", "#00ff00", "#0000ff", "#ffff00", "#2be0d8"
        };
        int ci = 2;
        for (int i = 0; i < 6; i++) {
            if (strcasecmp(c, quick_colors[i]) == 0) { ci = 2 + i; break; }
        }
        app->control_focus = ci;
        bool ok = app_jl_set_color(app, 0, c);
        if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
        if (app->modal == MODAL_CONTROL) ui_refresh_control_modal(app);
        return;
    }
    if (strncmp(cmd, "lighteffect ", 12) == 0) {
        const char *arg = cmd + 12;
        char eff[64];
        snprintf(eff, sizeof(eff), "%s", arg);
        char *e = str_trim(eff);
        app->control_row = 5;
        app->control_col = 1;
        static const char *const quick_effects[4] = {
            "rainbow", "breath", "chase", "fire"
        };
        int ei = 8;
        for (int i = 0; i < 4; i++) {
            if (strcmp(e, quick_effects[i]) == 0) { ei = 8 + i; break; }
        }
        app->control_focus = ei;
        app_jl_set_effect_selection(app, e);
        bool ok = app_jl_apply_effect(app);
        if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
        if (app->modal == MODAL_CONTROL) ui_refresh_control_modal(app);
        return;
    }
    if (strcmp(cmd, "lightsettings") == 0) {
        control_light_open_settings(app);
        return;
    }
    if (sscanf(cmd, "%31s %d %d", word, &a, &b) < 1) return;

    if (strcmp(word, "lighttoggle") == 0) {
        app->control_row = 5;
        app->control_col = 1;
        app->control_focus = 0;
        if (!app->jl.supported) {
            ui_toast(app, "当前设备不支持摇杆灯");
        } else {
            bool ok = app_jl_toggle_power(app, !app->jl.any_on);
            if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
        }
    } else if (strcmp(word, "lightbright") == 0) {
        app->control_row = 5;
        app->control_col = 1;
        app->control_focus = 1;
        if (app->jl.supported) {
            bool ok = app_jl_set_brightness(app, a);
            if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
        }
    } else if (strcmp(word, "row") == 0 && a >= 0) {
        app_control_open_section(app, a);
    } else if (strcmp(word, "wifi") == 0) {
        app_control_connect(app, a);
    } else if (strcmp(word, "bt") == 0) {
        app_control_connect_bluetooth(app, a);
    } else if (strcmp(word, "cmode") == 0) {
        app->control_row = 2;
        app->control_col = 1;
        app->power_row = 0;
        app_control_set_perf(app, a);
    } else if (strcmp(word, "gmode") == 0) {
        app->control_row = 2;
        app->control_col = 1;
        app->power_row = 1;
        app_control_set_gpu(app, a);
    } else if (strcmp(word, "bright") == 0) {
        app_brightness_set(app, a);
    } else if (strcmp(word, "fan") == 0) {
        app_control_set_fan(app, a);
    } else if (strcmp(word, "fantoggle") == 0) {
        app_control_toggle_fan(app);
    } else if (strcmp(word, "fanpersist") == 0) {
        app_control_toggle_fan_persist(app);
    } else if (strcmp(word, "advtoggle") == 0) {
        app->power_adv_open = !app->power_adv_open;
        app->adv_focus = -1;
    } else if (strcmp(word, "advcpu") == 0 && a >= 0 && b >= 0) {
        const PerfCluster *c = perf_cluster_at(&app->perf, a);
        if (c && b >= 0 && b < c->freq_count) {
            char err[160] = {0};
            if (!perf_set_cluster_max(&app->perf, a, c->freqs[b],
                                      err, sizeof(err)) && err[0])
                ui_toast(app, err);
            if (app->config.freq_persist) app_save_tuning_config(app);
        }
    } else if (strcmp(word, "advgpu") == 0 && a >= 0) {
        char err[160] = {0};
        if (!gpu_set_max_freq(&app->gpu, a, err, sizeof(err)) && err[0])
            ui_toast(app, err);
        if (app->config.freq_persist) app_save_tuning_config(app);
    } else if (strcmp(word, "advrestore") == 0) {
        char err[160] = {0};
        bool ok = true;
        for (int i = 0; i < perf_cluster_count(&app->perf); i++)
            if (!perf_restore_cluster_max(&app->perf, i, err, sizeof(err)))
                ok = false;
        if (gpu_has_freq_control(&app->gpu))
            if (!gpu_restore_max_freq(&app->gpu, err, sizeof(err))) ok = false;
        if (!ok && err[0]) ui_toast(app, err);
        app->config.freq_limits[0] = '\0';
        if (app->config.freq_persist) app_save_tuning_config(app);
        else config_save(&app->config);
    } else if (strcmp(word, "freqpersist") == 0) {
        app->config.freq_persist = !app->config.freq_persist;
        if (app->config.freq_persist) app_save_tuning_config(app);
        else {
            app->config.freq_limits[0] = '\0';
            config_save(&app->config);
        }
    } else if (strcmp(word, "gprofile") == 0 && a >= 0) {
        if (a > 4) a = 4;
        app->control_row = 4;
        app->control_col = 1;
        app->control_view = STATUS_WIFI;
        app->control_focus = a;
        if (gamepad_profile_switching()) {
            ui_toast(app, "手柄预设正在切换中…");
        } else if (gamepad_profile_begin_switch(a)) {
            ui_toast(app, "正在切换手柄预设…");
        } else {
            ui_toast(app, "无法启动 armdeck-gamepad-profile");
        }
    } else if (strcmp(word, "gpadrefresh") == 0) {
        gamepad_profile_refresh_status();
    } else if (strcmp(word, "volact") == 0 && a >= 0) {
        app->control_row = 3;
        app->control_col = 1;
        app->control_focus = a;
        control_volume_pane_input(app, IN_CONFIRM);
    } else if (strcmp(word, "volset") == 0 && a >= 0 && b >= 0) {
        VolRow rows[64];
        int n = app_volume_rows(app, rows, 64);
        if (a >= 0 && a < n) {
            app->control_focus = a;
            control_volume_set_row(app, rows[a], b);
        }
    } else if (strcmp(word, "scxopen") == 0) {
        scx_control_open(app);
    } else if (strcmp(word, "scxback") == 0) {
        scx_control_back(app);
    } else if (strcmp(word, "scxsched") == 0 && a >= 0) {
        scx_control_choose_sched(app, a);
    } else if (strcmp(word, "scxmode") == 0 && a >= 0) {
        scx_control_choose_mode(app, a);
    } else if (strcmp(word, "close") == 0) {
        app_close_modal(app);
        return;
    } else {
        return;
    }

    /* Opening a password/confirm dialog changes the modal type; do not
     * rebuild the control centre over that child modal. */
    if (app->modal == MODAL_CONTROL) ui_refresh_control_modal(app);
}

static void control_cmd_poll(App *app)
{
    if (g_control_cmd_fd < 0) return;
    for (;;) {
        char buf[256];
        ssize_t n = recv(g_control_cmd_fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        buf[n] = 0;
        control_cmd_dispatch(app, buf);
    }
}

void app_control_overlay_hide(void)
{
    if (g_control_overlay_active) control_overlay_pause_refresh(false);
    g_control_overlay_active = false;
    control_overlay_send("hide");
}

/* Match the taiji-control layer geometry (output-fraction panel anchored to
 * the top-right) so a tap outside its sheet can dismiss the control centre. */
static bool app_control_point_inside_panel(const App *app, int px, int py)
{
    if (!app) return false;
    int ow = 0, oh = 0, orf = 0;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt) {
        char p[520];
        snprintf(p, sizeof(p), "%s/taiji/output_live", rt);
        FILE *f = fopen(p, "r");
        if (f) {
            if (fscanf(f, "%d %d %d", &ow, &oh, &orf) != 3) ow = oh = 0;
            fclose(f);
        }
    }
    if (ow <= 200 || oh <= 200) {
        ow = app->backend.width > 0 ? app->backend.width : 1920;
        oh = app->backend.height > 0 ? app->backend.height : 1080;
    }
    double sc = 1.0;
    const char *env = getenv("TAIJI_CONTROL_SCALE");
    if (env && *env) {
        double v = atof(env);
        if (v > 0.3 && v < 3.0) sc = v;
    } else {
        double old_sx = (double)ow * 0.60 / 960.0;
        double old_sy = (double)oh * 0.68 / 740.0;
        double old_sc = old_sx < old_sy ? old_sx : old_sy;
        double fs = (oh <= 360) ? 0.85 : (oh <= 520) ? 1.0 :
                    (oh <= 800) ? 1.2 : (oh <= 1100) ? 1.5 :
                    (oh <= 1600) ? 2.0 : 2.6;
        double target = 0.6616 * fs;
        double max_w = (double)ow / (double)(960 + 24 + 8);
        double max_h = (double)oh / (double)(740 + 76 + 8);
        if (target > max_w) target = max_w;
        if (target > max_h) target = max_h;
        sc = (old_sc + target) * 0.5;
    }
    if (sc < 0.10) sc = 0.10;
    int gw = (int)(960.0 * sc + 0.5);
    int gh = (int)(740.0 * sc + 0.5);
    int right_margin = (int)(24.0 * sc + 0.5);
    int top_margin = (int)(76.0 * sc + 0.5);
    int x1 = ow - right_margin;
    int x0 = x1 - gw;
    int y0 = top_margin;
    int y1 = y0 + gh;
    return px >= x0 && px < x1 && py >= y0 && py < y1;
}

static bool osd_spawn(void)
{
    const char *env = getenv("TAIJI_OSD");
    char *path = env && *env ? xstrdup(env)
                             : xstrdup("/usr/libexec/taiji/taiji-osd");
    if (access(path, X_OK) != 0) {
        free(path);
        return false;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        pid_t grand = fork();
        if (grand == 0) {
            execl(path, path, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    free(path);
    return true;
}

static void osd_native_fallback(bool brightness, int percent, int muted)
{
    const char *helper = getenv("TAIJI_OSD_FALLBACK");
    if (!helper || !*helper) helper = "/usr/libexec/taiji/taiji-osd-fallback";
    if (access(helper, X_OK) != 0) return;
    char pct[16], mute[8];
    snprintf(pct, sizeof(pct), "%d", percent);
    snprintf(mute, sizeof(mute), "%d", muted ? 1 : 0);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (brightness)
            execl(helper, helper, "brightness", pct, (char *)NULL);
        else
            execl(helper, helper, "volume", pct, mute, (char *)NULL);
        _exit(127);
    }
    fprintf(stderr, "[taiji] OSD fallback (%s %s%%)\n",
            brightness ? "brightness" : "volume", pct);
}

/* Palette sent with every show so the OSD matches the main UI at show time,
 * including auto day/night and user themes. */
static void osd_theme_suffix(App *app, char *buf, size_t size)
{
    int free_top = ui_scale_y(app->layout.top_y + app->layout.top_h + 8);
    int free_bottom = ui_scale_y(app->layout.footer_y - 8);
    snprintf(buf, size,
             "%08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %d %d %d",
             (unsigned)PAL.bg, (unsigned)PAL.surface, (unsigned)PAL.card,
             (unsigned)PAL.text, (unsigned)PAL.text2, (unsigned)PAL.text3,
             (unsigned)PAL.accent, (unsigned)PAL.accent2,
             (unsigned)PAL.border, (unsigned)PAL.border_focus,
             (unsigned)PAL.elevated, PAL.is_light ? 1 : 0,
             free_top, free_bottom);
}

static void volume_osd_send(App *app, int percent, bool muted)
{
    char theme[256];
    char msg[320];
    osd_theme_suffix(app, theme, sizeof(theme));
    snprintf(msg, sizeof(msg), "show %d %d %s", percent, muted ? 1 : 0, theme);
    if (osd_send(msg)) return;
    if (!osd_spawn()) { osd_native_fallback(false, percent, muted ? 1 : 0); return; }
    for (int i = 0; i < 6; i++) {
        usleep(80000);
        if (osd_send(msg)) return;
    }
    osd_native_fallback(false, percent, muted ? 1 : 0);
}

static void volume_osd_hide(void)
{
    osd_send("hide");
}

static void brightness_osd_send(App *app, int percent)
{
    char theme[256];
    char msg[320];
    osd_theme_suffix(app, theme, sizeof(theme));
    snprintf(msg, sizeof(msg), "showb %d %s", percent, theme);
    if (osd_send(msg)) return;
    if (!osd_spawn()) { osd_native_fallback(true, percent, 0); return; }
    for (int i = 0; i < 6; i++) {
        usleep(80000);
        if (osd_send(msg)) return;
    }
    osd_native_fallback(true, percent, 0);
}

void app_brightness_set(App *app, int percent)
{
    if (percent < 1) percent = 1;
    if (percent > 100) percent = 100;
    if (!system_brightness_set(percent)) {
        ui_toast(app, "无法调节屏幕亮度");
        return;
    }
    /* The panel usually has only a handful of brightness levels.  Report the
     * value that was actually written, otherwise the OSD and the battery card
     * show different percentages (for example target 50% -> hardware 57%). */
    int actual = system_brightness_get();
    if (actual >= 0) percent = actual;
    brightness_osd_send(app, percent);
    if (app->modal == MODAL_CONTROL &&
        app->control_view == STATUS_BATTERY)
        ui_update_brightness_modal(app);
    else if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        ui_update_settings(app);
}

void app_brightness_step(App *app, int delta)
{
    int current = system_brightness_get();
    if (current < 0) {
        ui_toast(app, "无法调节屏幕亮度");
        return;
    }
    app_brightness_set(app, current + delta);
}

/* ── Managed task files ─────────────────────────────────────────────────── */

typedef struct {
    char id[80];
    char name[160];
    char state[24];
    pid_t pid;
    pid_t pgid;
    long started;
} ManagedTask;

static bool task_pid_alive(pid_t pid)
{
    if (pid <= 0) return false;
    if (kill(pid, 0) == 0) return true;
    return errno == EPERM;
}

static char *tasks_dir_path(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return NULL;
    char *dir = path_join(rt, "taiji");
    char *tasks = path_join(dir, "tasks");
    free(dir);
    return tasks;
}

static bool task_read_file(const char *path, ManagedTask *t)
{
    memset(t, 0, sizeof(*t));
    size_t len = 0;
    char *data = read_file(path, &len);
    if (!data) return false;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;
        if (strcmp(key, "id") == 0) snprintf(t->id, sizeof(t->id), "%s", val);
        else if (strcmp(key, "name") == 0) snprintf(t->name, sizeof(t->name), "%s", val);
        else if (strcmp(key, "state") == 0) snprintf(t->state, sizeof(t->state), "%s", val);
        else if (strcmp(key, "pid") == 0) t->pid = (pid_t)atol(val);
        else if (strcmp(key, "pgid") == 0) t->pgid = (pid_t)atol(val);
        else if (strcmp(key, "started") == 0) t->started = atol(val);
    }
    free(data);
    return t->id[0] != '\0';
}

static int app_tasks_scan(App *app, char *oldest_id, size_t oldest_size)
{
    (void)app;
    if (oldest_id && oldest_size) oldest_id[0] = '\0';
    char *dir = tasks_dir_path();
    if (!dir) return 0;
    int count = 0;
    char **items = list_dir(dir, &count);
    int live = 0;
    long best = 0;
    bool have_best = false;
    for (int i = 0; i < count; i++) {
        size_t n = strlen(items[i]);
        if (n < 5 || strcmp(items[i] + n - 5, ".task") != 0) continue;
        char *path = path_join(dir, items[i]);
        ManagedTask t;
        bool alive = task_read_file(path, &t) && task_pid_alive(t.pid);
        if (alive && t.pgid > 0) {
            /* A recycled pid often belongs to a different process group now;
             * do not keep a phantom paused task forever. */
            pid_t pg = getpgid(t.pid);
            if (pg > 0 && pg != t.pgid) alive = false;
        }
        if (alive) {
            live++;
            if (!have_best || t.started < best) {
                best = t.started;
                have_best = true;
                if (oldest_id && oldest_size)
                    snprintf(oldest_id, oldest_size, "%s", t.id);
            }
        } else {
            unlink(path);
        }
        free(path);
    }
    free_strv(items, count);
    free(dir);
    return live;
}

bool app_task_state(App *app, const char *id, char *out, size_t out_size)
{
    if (!id || !*id || !out || out_size == 0) return false;
    (void)app;
    char *dir = tasks_dir_path();
    if (!dir) return false;
    int count = 0;
    char **items = list_dir(dir, &count);
    bool found = false;
    for (int i = 0; i < count && !found; i++) {
        size_t n = strlen(items[i]);
        if (n < 5 || strcmp(items[i] + n - 5, ".task") != 0) continue;
        char *path = path_join(dir, items[i]);
        ManagedTask t;
        if (task_read_file(path, &t) && strcmp(t.id, id) == 0) {
            if (!task_pid_alive(t.pid)) {
                unlink(path);
            } else {
                const char *label = "暂停";
                if (strcmp(t.state, "foreground") == 0) label = "前台";
                else if (strcmp(t.state, "background") == 0) label = "后台";
                else if (strcmp(t.state, "closed") == 0) label = "关闭";
                snprintf(out, out_size, "%s", label);
                found = true;
            }
        }
        free(path);
    }
    free_strv(items, count);
    free(dir);
    return found;
}

/* Third-party app scaling follows the UI scale by default, or uses the
 * independent app_scale setting.  We intentionally do not change the output
 * scale of Taiji itself: that would scale its window on top of the internal
 * LVGL scale and double the effect. */
static void app_apply_system_scale(App *app)
{
    double factor = app_output_scale_factor(app);
    int pct = (int)(factor * 100.0 + 0.5);
    int gdk = (pct + 50) / 100;
    if (gdk < 1) gdk = 1;
    double gdk_dpi = factor / (double)gdk;
    const char *mode = getenv("TAIJI_SESSION_MODE");
    bool compositor = mode && strcmp(mode, "wayland") == 0;
    bool x11_session = mode && strcmp(mode, "x11") == 0;

    /* Wayland: the compositor scales third-party apps when they are in the
     * foreground. Keep toolkit variables neutral so an app is not scaled
     * twice. X11 has no compositor scaling, so toolkit variables remain the
     * fallback. */
    double env_factor = compositor ? 1.0 : factor;
    int env_gdk = compositor ? 1 : gdk;
    double env_dpi = compositor ? 1.0 : gdk_dpi;
    int cursor = compositor ? 24 : 24 * gdk;

    char buf[32];
    snprintf(buf, sizeof(buf), "%.2f", env_factor);
    setenv("QT_SCALE_FACTOR", buf, 1);
    setenv("QT_AUTO_SCREEN_SCALE_FACTOR", "0", 1);
    snprintf(buf, sizeof(buf), "%d", env_gdk);
    setenv("GDK_SCALE", buf, 1);
    snprintf(buf, sizeof(buf), "%.2f", env_dpi);
    setenv("GDK_DPI_SCALE", buf, 1);
    snprintf(buf, sizeof(buf), "%d", cursor);
    setenv("XCURSOR_SIZE", buf, 1);

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt) {
        char *dir = path_join(rt, "taiji");
        mkdir_p(dir);

        char *scale_path = path_join(dir, "scale");
        char *scale_data = xasprintf(
            "export QT_SCALE_FACTOR=%.2f\n"
            "export QT_AUTO_SCREEN_SCALE_FACTOR=0\n"
            "export GDK_SCALE=%d\n"
            "export GDK_DPI_SCALE=%.2f\n"
            "export XCURSOR_SIZE=%d\n"
            "export TAIJI_APP_SCALE=%.2f\n",
            env_factor, env_gdk, env_dpi, cursor, factor);
        write_file_atomic(scale_path, scale_data, strlen(scale_data));
        chmod(scale_path, 0600);
        free(scale_data);
        free(scale_path);

        /* Foreground-app scale used by the launch/resume helpers. */
        char *app_path = path_join(dir, "app_scale");
        char *app_data = xasprintf("%.2f\n", factor);
        write_file_atomic(app_path, app_data, strlen(app_data));
        chmod(app_path, 0600);
        free(app_data);
        free(app_path);

        /* Toolkit fallback if compositor scaling is unavailable. */
        char *fb_path = path_join(dir, "toolkit_scale");
        char *fb_data = xasprintf(
            "export QT_SCALE_FACTOR=%.2f\n"
            "export QT_AUTO_SCREEN_SCALE_FACTOR=0\n"
            "export GDK_SCALE=%d\n"
            "export GDK_DPI_SCALE=%.2f\n"
            "export XCURSOR_SIZE=%d\n",
            factor, gdk, gdk_dpi, 24 * gdk);
        write_file_atomic(fb_path, fb_data, strlen(fb_data));
        chmod(fb_path, 0600);
        free(fb_data);
        free(fb_path);
        free(dir);
    }

    if (x11_session) {
        int dpi = (int)(96.0 * factor + 0.5);
        char cmd[256];
        snprintf(cmd, sizeof(cmd),
                 "xrandr --dpi %d 2>/dev/null; printf 'Xft.dpi: %d\n' | xrdb -merge 2>/dev/null",
                 dpi, dpi);
        const char *argv[] = {"/bin/sh", "-c", cmd, NULL};
        spawn_detached(argv);
    }
}

static uint32_t g_overview_opened_at;

/* ── In-app screenshot preview ────────────────────────────────────────────
 * Triggered from the capture key while a fullscreen app is running.  The
 * gallery viewer is hosted in Taiji but composited as a temporary overlay
 * above the app workspace, without pausing/leaving the app permanently. */
static bool app_compositor_cmd(const char *cmd, char *reply, size_t reply_size)
{
    if (!cmd || !*cmd) return false;
    char path[PATH_MAX];
    const char *sock = getenv("TAIJI_COMPOSITOR_SOCKET");
    if (!sock || !*sock) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || !*rt) return false;
        snprintf(path, sizeof(path), "%s/taiji-compositor.sock", rt);
        sock = path;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return false;
    }
    size_t len = strlen(cmd);
    if (write(fd, cmd, len) != (ssize_t)len || write(fd, "\n", 1) != 1) {
        close(fd);
        return false;
    }
    if (reply && reply_size > 0) {
        size_t used = 0;
        while (used + 1 < reply_size) {
            ssize_t n = read(fd, reply + used, reply_size - 1 - used);
            if (n <= 0) break;
            used += (size_t)n;
        }
        reply[used] = '\0';
    }
    close(fd);
    return true;
}

/* Panel refresh-rate options, queried from the compositor's output modes. */
#define APP_REFRESH_MODES_MAX 16
static int g_refresh_modes[APP_REFRESH_MODES_MAX];
static int g_refresh_modes_n;
static int g_refresh_current_hz;

static void app_refresh_modes_add(int hz)
{
    if (hz < 1 || hz > 500) return;
    for (int i = 0; i < g_refresh_modes_n; i++)
        if (g_refresh_modes[i] == hz) return;
    if (g_refresh_modes_n < APP_REFRESH_MODES_MAX)
        g_refresh_modes[g_refresh_modes_n++] = hz;
}

static void app_refresh_modes_load(App *app)
{
    g_refresh_modes_n = 0;
    g_refresh_current_hz = 0;
    char reply[256] = {0};
    if (app_compositor_cmd("output-modes", reply, sizeof(reply))) {
        char *cur = strstr(reply, "current=");
        if (cur) g_refresh_current_hz = atoi(cur + 8);
        char *p = strstr(reply, "modes=");
        if (p) {
            p += 6;
            while (p && *p && *p != '\n' && *p != '\r') {
                char *end = NULL;
                long v = strtol(p, &end, 10);
                if (end == p) break;
                app_refresh_modes_add((int)v);
                p = end;
                while (*p == ',' || *p == ' ' || *p == '\t') p++;
            }
        }
    }
    if (g_refresh_modes_n == 0) {
        int det = backend_display_refresh_hz(app ? &app->backend : NULL);
        if (det <= 0) det = 60;
        app_refresh_modes_add(det);
    }
    for (int i = 1; i < g_refresh_modes_n; i++) {
        int v = g_refresh_modes[i], j = i - 1;
        while (j >= 0 && g_refresh_modes[j] > v) {
            g_refresh_modes[j + 1] = g_refresh_modes[j];
            j--;
        }
        g_refresh_modes[j + 1] = v;
    }
}

static bool app_refresh_mode_supported(int hz)
{
    for (int i = 0; i < g_refresh_modes_n; i++)
        if (g_refresh_modes[i] == hz) return true;
    return false;
}

static int app_refresh_options(int *out, int max)
{
    int n = 0;
    out[n++] = 0;   /* auto */
    for (int i = 0; i < g_refresh_modes_n && n < max; i++)
        out[n++] = g_refresh_modes[i];
    return n;
}

static int app_refresh_current_hz(App *app)
{
    if (g_refresh_current_hz > 0) return g_refresh_current_hz;
    return backend_display_refresh_hz(app ? &app->backend : NULL);
}

static void app_shot_preview_write_ready(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/shot_preview_ready", rt);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n = write(fd, "1\n", 2);
        (void)n;
        close(fd);
    }
}

static bool app_open_shot_preview(App *app, const char *shot_path)
{
    if (!app || app->shot_preview_active) return false;
    apps_runtime_read(&app->runtime);
    bool fg_app = strcmp(app->runtime.foreground, "app") == 0 ||
                  strcmp(app->runtime.foreground, "music") == 0;
    Screen ret = app->screen;
    pid_t stop_target = 0;
    bool stopped = false;
    if (fg_app) {
        pid_t pid = (pid_t)app->runtime.pid;
        pid_t pgid = (pid_t)app->runtime.pgid;
        if (pgid > 0 && kill(-pgid, SIGSTOP) == 0) {
            stopped = true;
            stop_target = -pgid;
        } else if (pid > 0 && kill(pid, SIGSTOP) == 0) {
            stopped = true;
            stop_target = pid;
        }
    }
    app->shot_preview_return_screen = ret;
    app->shot_preview_pause_app = fg_app;
    app->shot_preview_stopped = stopped;
    app->shot_preview_stop_target = (int)stop_target;
    if (app->ui_suspended)
        app_set_ui_suspended_ex(app, false, false);
    app->shot_preview_active = true;
    if (!gallery_open_preview_standalone(app, shot_path)) {
        app->shot_preview_active = false;
        app->shot_preview_pause_app = false;
        app->shot_preview_stopped = false;
        app->shot_preview_stop_target = 0;
        app->screen = ret;
        if (stopped && stop_target != 0) kill(stop_target, SIGCONT);
        if (fg_app) app_set_ui_suspended_ex(app, true, false);
        return false;
    }
    app->shot_preview_ready_pending = true;
    return true;
}

void app_shot_preview_finish(App *app)
{
    if (!app || !app->shot_preview_active) return;
    bool pause_app = app->shot_preview_pause_app;
    bool stopped = app->shot_preview_stopped;
    int stop_target = app->shot_preview_stop_target;
    Screen ret = app->shot_preview_return_screen;
    app->shot_preview_active = false;
    app->shot_preview_ready_pending = false;
    app->shot_preview_pause_app = false;
    app->shot_preview_stopped = false;
    app->shot_preview_stop_target = 0;
    gallery_close_standalone_preview(app);
    char reply[128];
    app_compositor_cmd("overlay off", reply, sizeof(reply));
    if (stopped && stop_target != 0) kill((pid_t)stop_target, SIGCONT);
    app->screen = ret;
    app_rebuild(app);
    if (pause_app) app_set_ui_suspended_ex(app, true, false);
}
/* Set when the overview was just built; the next presented frame tells the
 * helper that the (possibly resized) transition frame is really on screen. */
static bool g_overview_present_pending;
/* Covered return: the close helper shows a still overview frame, then asks us
 * to leave the page; the scale change happens behind that cover. */
static bool g_overview_close_covered;
static uint32_t g_overview_close_covered_at;
static bool g_close_home_present_pending;
static bool g_overview_task_busy;
static bool g_overview_summon_request;
/* The helper drops this marker only when it has a full-screen frame for the
 * OSD shrink, so a plain in-Taiji open still uses the in-LVGL animation. */
static bool overview_consume_summon_request(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/overview_shrink", rt);
    if (access(path, F_OK) != 0) return false;
    unlink(path);
    return true;
}

static void overview_write_present_ready(void){
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/overview_present_ready", rt);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n = write(fd, "1", 1);
        (void)n;
        close(fd);
    }
}

static void overview_write_ack(const char *name)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/%s", rt, name);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n = write(fd, "1", 1);
        (void)n;
        close(fd);
    }
}

static bool overview_output_scaled_active(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/output_scaled", rt);
    return access(path, F_OK) == 0;
}

/* Tell taiji-overview that the overview frame is on screen, so the helper can
 * switch the workspace at the exact moment the user will see it instead of
 * showing the old page first. */
static void overview_write_ready(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/overview_ready", rt);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n = write(fd, "1", 1);
        (void)n;
        close(fd);
    }
}

void app_open_overview(App *app)
{
    /* The Guide long press is handled twice while Taiji has focus: the in-app
     * poll opens the overview, then the hotkey daemon's overview_request
     * arrives a few hundred ms later.  Re-opening rebuilt the whole screen
     * again (and briefly closed it), which is what made the task cards appear
     * late.  Ignore the duplicate trigger while the overview is already up. */
    if (app->screen == SCREEN_OVERVIEW && g_overview_opened_at &&
        lv_tick_get() - g_overview_opened_at < 1200) {
        overview_write_ready();
        return;
    }

    volume_osd_hide();
    /* If Taiji was suspended behind a foreground app, the overview is built
     * while its window is hidden; the helper plays the zoom after switching
     * the workspace so the animation is actually visible. */
    bool summon = app->ui_suspended || g_overview_summon_request;
    /* The overview rebuild below repaints everything; rebuilding the previous
     * screen first only adds a visible pause. */
    if (app->ui_suspended) app_set_ui_suspended_ex(app, false, false);

    if (app->modal != MODAL_NONE) {
        app->modal = MODAL_NONE;
        ui_set_input_active(false);
        ui_close_modal_visual(app);
    }
    if (app->screen != SCREEN_OVERVIEW)
        app->overview_return_screen = app->screen;
    tasks_refresh(&app->tasks);
    apps_runtime_read(&app->runtime);
    int want = -1;
    if (strcmp(app->runtime.foreground, "app") == 0) {
        /* Match the running app in as many ways as the helper may expose it:
         * app id, process id, the id remembered at launch, or the launcher
         * pid. External windows are not TASK_KIND_APP, so do not filter kind. */
        if (app->runtime.app_id[0]) {
            for (int i = 0; i < app->tasks.count; i++) {
                if (strcmp(app->tasks.items[i].id, app->runtime.app_id) == 0) {
                    want = i;
                    break;
                }
            }
        }
        if (want < 0 && app->runtime.pid > 0) {
            for (int i = 0; i < app->tasks.count; i++) {
                if (app->tasks.items[i].pid == (int)app->runtime.pid) {
                    want = i;
                    break;
                }
            }
        }
        if (want < 0 && app->active_app_id[0]) {
            for (int i = 0; i < app->tasks.count; i++) {
                if (strcmp(app->tasks.items[i].id, app->active_app_id) == 0) {
                    want = i;
                    break;
                }
            }
        }
        if (want < 0 && app->launcher.pid > 0) {
            for (int i = 0; i < app->tasks.count; i++) {
                if (app->tasks.items[i].pid == (int)app->launcher.pid) {
                    want = i;
                    break;
                }
            }
        }
    } else if (strcmp(app->runtime.foreground, "music") == 0) {
        for (int i = 0; i < app->tasks.count; i++) {
            if (app->tasks.items[i].kind == TASK_KIND_MUSIC) {
                want = i;
                break;
            }
        }
    }
    if (want < 0) {
        for (int i = 0; i < app->tasks.count; i++) {
            if (app->tasks.items[i].focused) { want = i; break; }
        }
    }
    if (want < 0 && strcmp(app->runtime.foreground, "app") == 0) {
        /* Never open the overview with the Taiji card selected while an app
         * is the foreground task; some window titles make the id/pid match
         * fail even though the app task is present. */
        for (int i = 0; i < app->tasks.count; i++) {
            if (app->tasks.items[i].kind == TASK_KIND_APP) { want = i; break; }
        }
    }
    if (want < 0) {
        for (int i = 0; i < app->tasks.count; i++) {
            if (app->tasks.items[i].kind == TASK_KIND_TAIJI) { want = i; break; }
        }
    }
    app->overview_focus = want >= 0 ? want : 0;
    app->screen = SCREEN_OVERVIEW;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    /* The shipped taiji-osd only has show/hide/shot; it cannot run the
     * full-screen shrink used by older builds.  Always use the in-LVGL zoom
     * overlay instead.  When summoning from a foreground app the helper first
     * builds this page while Taiji is still hidden, then switches workspace
     * and sends overview_play, so the first visible frame is the full-screen
     * screenshot rather than a flash of the home page. */
    app->overview_transition = false;
    app->overview_animate = true;
    app->overview_zoom_pending = summon;
    app->overview_kill_armed = false;
    g_overview_close_covered = false;
    g_close_home_present_pending = false;
    g_overview_task_busy = false;
    app_rebuild(app);
    /* Tell the helper as soon as the widgets exist.  Do not force a present
     * here: on a hidden workspace Wayland can throttle the swap for over a
     * second.  The helper switches immediately, which makes the surface
     * visible and lets the next frame present right away. */
    overview_write_ready();
    g_overview_present_pending = true;
    g_overview_opened_at = lv_tick_get();
}

static void app_close_overview_finish(App *app, bool rebuild, bool restore_scale)
{
    if (restore_scale) {
        const char *mode = getenv("TAIJI_SESSION_MODE");
        if (mode && strcmp(mode, "wayland") == 0) {
            const char *scale = "/usr/libexec/taiji/taiji-scale";
            if (access(scale, X_OK) == 0) {
                const char *argv[] = { scale, "taiji", NULL };
                spawn_detached(argv);
            }
        }
    }
    ui_overview_cleanup();
    /* Drop focus pointers before any widget is deleted.  Do NOT wipe the
     * whole root here: the layout plugin caches its wallpaper background and
     * deleting it behind its back left the home page black.  The overview's
     * own stage/footer/counter are removed by ui_overview_cleanup(). */
    ui_focus_forget_all();
    app->screen = app->overview_return_screen;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->overview_zoom_pending = false;
    app->overview_transition = false;
    app->overview_kill_armed = false;
    app->overview_animate = false;
    g_overview_close_covered = false;
    if (rebuild) {
        app_rebuild(app);
        /* Make sure the presenter did not stay in the static page-pass mode,
         * and re-bake the rebuilt widgets once. */
        present_set_page_live(true);
        backdrop_set_modal_build(false);
        ui_glassify_pending();
        /* The wallpaper itself is unchanged by the overview.  Only refresh
         * the glass materials; regenerating the wallpaper here cost ~2.7 s
         * per close and left the desktop black while it was regenerating. */
        backdrop_rebake_all();
        backdrop_reposition_all();
        backend_request_full_redraw(&app->backend);
    }
}

void app_close_overview(App *app)
{
    if (app->screen != SCREEN_OVERVIEW) return;
    if (g_overview_close_covered) {
        /* A helper is already covering/closing.  Do not stack another one, but
         * never let a dead helper block the back action forever. */
        if (lv_tick_get() - g_overview_close_covered_at < 3000) return;
        g_overview_close_covered = false;
    }
    const char *mode = getenv("TAIJI_SESSION_MODE");
    bool wayland = mode && strcmp(mode, "wayland") == 0;
    /* When the overview is running at the app's output scale, resizing the
     * window while it is visible is what made the return jump.  Take a still
     * frame, cover the screen, then do the scale change and the home rebuild
     * behind that cover. */
    if (wayland && overview_output_scaled_active()) {
        const char *env = getenv("TAIJI_OVERVIEW_CLOSE_HELPER");
        char *path = env && *env ? xstrdup(env)
                                 : xstrdup("/usr/libexec/taiji/taiji-overview-close");
        if (access(path, X_OK) == 0) {
            const char *argv[] = { path, NULL };
            g_overview_close_covered = true;
            g_overview_close_covered_at = lv_tick_get();
            spawn_detached(argv);
            free(path);
            return;
        }
        free(path);
    }
    app_close_overview_finish(app, true, true);
}

static void app_task_open_switch(App *app)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/taiji/task_open", rt);
    FILE *f = fopen(path, "r");
    if (!f) { g_overview_task_busy = false; return; }
    char kind[32] = "";
    char id[256] = "";
    char line[PATH_MAX + 32];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "kind=", 5) == 0)
            snprintf(kind, sizeof(kind), "%s", line + 5);
        else if (strncmp(line, "id=", 3) == 0)
            snprintf(id, sizeof(id), "%s", line + 3);
    }
    fclose(f);
    size_t klen = strlen(kind);
    while (klen && (kind[klen - 1] == '\n' || kind[klen - 1] == '\r'))
        kind[--klen] = '\0';
    size_t ilen = strlen(id);
    while (ilen && (id[ilen - 1] == '\n' || id[ilen - 1] == '\r'))
        id[--ilen] = '\0';
    if (strcmp(kind, "app") == 0 && id[0]) {
        const char *env = getenv("TAIJI_RESUME_HELPER");
        char *helper = env && *env ? xstrdup(env)
                                   : xstrdup("/usr/libexec/taiji/taiji-resume");
        if (access(helper, X_OK) == 0) {
            const char *argv[] = { helper, id, NULL };
            spawn_detached(argv);
        }
        free(helper);
        app->screen = app->overview_return_screen;
        app->status_on_bar = false;
        app->nav_on_bar = false;
        app->overview_zoom_pending = false;
        app->overview_transition = false;
        app->overview_animate = false;
        app->overview_kill_armed = false;
        app_set_ui_suspended(app, true);
        overview_write_ack("task_open_switch_ready");
    }
    g_overview_task_busy = false;
}

void app_overview_open_task_now(App *app, int index)
{
    if (index < 0 || index >= app->tasks.count) return;
    TaskEntry *t = &app->tasks.items[index];
    if (t->kind == TASK_KIND_TAIJI) {
        app_close_overview(app);
        return;
    }
    if (t->kind == TASK_KIND_APP && t->id[0]) {
        const char *env = getenv("TAIJI_RESUME_HELPER");
        char *path = env && *env ? xstrdup(env)
                                 : xstrdup("/usr/libexec/taiji/taiji-resume");
        if (access(path, X_OK) != 0) {
            free(path);
            ui_toast(app, "恢复脚本未安装");
            return;
        }
        const char *argv[] = {path, t->id, NULL};
        spawn_detached(argv);
        free(path);
        app->screen = app->overview_return_screen;
        ui_toast(app, "正在切换任务");
        app_set_ui_suspended(app, true);
        return;
    }
    if (t->kind == TASK_KIND_EXTERNAL && t->con_id > 0) {
        const char *sock = getenv("SWAYSOCK");
        const char *mode = getenv("TAIJI_SESSION_MODE");
        if ((!sock || !*sock) && (!mode || !*mode)) {
            ui_toast(app, "切换外部窗口需要 sway 会话");
            return;
        }
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "swaymsg '[con_id=%ld]' focus", t->con_id);
        const char *argv[] = {"/bin/sh", "-c", cmd, NULL};
        spawn_detached(argv);
        app->screen = app->overview_return_screen;
        ui_toast(app, "正在切换任务");
        app_set_ui_suspended(app, true);
        return;
    }
    /* A managed task without a window can still be resumed by id. */
    if (t->id[0]) {
        const char *env = getenv("TAIJI_RESUME_HELPER");
        char *path = env && *env ? xstrdup(env)
                                 : xstrdup("/usr/libexec/taiji/taiji-resume");
        if (access(path, X_OK) == 0) {
            const char *argv[] = {path, t->id, NULL};
            spawn_detached(argv);
        }
        free(path);
        app->screen = app->overview_return_screen;
        app_set_ui_suspended(app, true);
    }
}

void app_activate_task(App *app, int index)
{
    if (index < 0 || index >= app->tasks.count) return;
    /* App cards grow back to full screen exactly like the summon shrink runs
     * in reverse.  The switch happens behind the full-screen frame, so the
     * app never flashes the overview. */
    if (app->tasks.items[index].kind == TASK_KIND_APP &&
        ui_overview_task_zoom_begin(app, index))
        return;
    app_overview_open_task_now(app, index);
}

static const char *task_friendly_name(App *app, const TaskEntry *t)
{
    if (!t) return "任务";
    if (t->title[0] && strcmp(t->title, t->id) != 0) return t->title;
    for (int i = 0; i < app->apps.count; i++) {
        const AppEntry *e = &app->apps.apps[i];
        if (e->id[0] && strcmp(e->id, t->id) == 0 && e->name[0])
            return e->name;
    }
    if (t->title[0]) return t->title;
    return t->id[0] ? t->id : "任务";
}

void app_close_task(App *app, int index)
{
    if (index < 0 || index >= app->tasks.count) return;
    TaskEntry *t = &app->tasks.items[index];
    if (t->kind == TASK_KIND_TAIJI) {
        app->overview_kill_armed = false;
        ui_toast(app, "不能关闭太极");
        return;
    }

    char title[192];
    snprintf(title, sizeof(title), "%s", task_friendly_name(app, t));

    if (t->kind == TASK_KIND_APP || t->kind == TASK_KIND_MUSIC) {
        const char *env = getenv("TAIJI_CLOSE_HELPER");
        char *path = env && *env ? xstrdup(env)
                                 : xstrdup("/usr/libexec/taiji/taiji-close-task");
        bool used = false;
        if (t->id[0] && access(path, X_OK) == 0) {
            const char *argv[] = {path, t->id, NULL};
            spawn_detached(argv);
            used = true;
        }
        free(path);
        if (!used) {
            AppRuntime rt;
            apps_runtime_read(&rt);
            bool managed = t->id[0] && strcmp(rt.app_id, t->id) == 0;
            long pid = managed ? (long)rt.pid : (long)t->pid;
            long pgid = managed ? (long)rt.pgid : 0;
            char cmd[256];
            if (pgid > 0) {
                snprintf(cmd, sizeof(cmd),
                         "kill -TERM -%ld 2>/dev/null; sleep 1; kill -KILL -%ld 2>/dev/null",
                         pgid, pgid);
            } else if (pid > 0) {
                snprintf(cmd, sizeof(cmd),
                         "kill -TERM %ld 2>/dev/null; sleep 1; kill -KILL %ld 2>/dev/null",
                         pid, pid);
            } else {
                snprintf(cmd, sizeof(cmd), "true");
            }
            const char *argv[] = {"/bin/sh", "-c", cmd, NULL};
            spawn_detached(argv);
            if (managed) {
                snprintf(rt.foreground, sizeof(rt.foreground), "taiji");
                snprintf(rt.app_state, sizeof(rt.app_state), "closed");
                apps_runtime_write(&rt);
            }
        }
    } else if (t->kind == TASK_KIND_EXTERNAL && t->con_id > 0) {
        char cmd[256];
        snprintf(cmd, sizeof(cmd), "swaymsg '[con_id=%ld]' kill 2>/dev/null", t->con_id);
        const char *argv[] = {"/bin/sh", "-c", cmd, NULL};
        spawn_detached(argv);
    }

    if (index + 1 < app->tasks.count) {
        memmove(&app->tasks.items[index], &app->tasks.items[index + 1],
                sizeof(TaskEntry) * (size_t)(app->tasks.count - index - 1));
    }
    app->tasks.count--;
    if (app->overview_focus >= app->tasks.count)
        app->overview_focus = app->tasks.count > 0 ? app->tasks.count - 1 : 0;
    if (app->overview_focus < 0) app->overview_focus = 0;
    app->overview_kill_armed = false;
    app_rebuild(app);
    char msg[256];
    snprintf(msg, sizeof(msg), "已关闭 %s", title);
    ui_toast(app, msg);
}

void app_open_control_center(App *app)
{
    app_open_control_center_view(app, STATUS_WIFI);
}

/* Shared backend refresh: control-centre and Settings both consume the same
 * action functions, so each action only needs to update whichever surface is
 * currently on screen. */
static void app_control_refresh(App *app)
{
    if (!app) return;
    if (app->modal == MODAL_CONTROL)
        ui_refresh_control_modal(app);
    else if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        ui_update_settings(app);
}

static void app_control_scan_wifi(App *app, bool rescan)
{
    if (!app) return;
    snprintf(app->wifi.message, sizeof(app->wifi.message), "正在扫描 Wi-Fi...");
    network_wifi_scan_async(rescan);
    app_control_refresh(app);
    ui_toast(app, "正在扫描 Wi-Fi...");
}

static void app_control_scan_bluetooth(App *app, bool rescan)
{
    if (!app) return;
    snprintf(app->bt.message, sizeof(app->bt.message), "正在扫描蓝牙...");
    bluetooth_scan_async(rescan);
    app_control_refresh(app);
    ui_toast(app, "正在扫描蓝牙...");
}

void app_control_toggle_wifi(App *app)
{
    char error[256] = {0};
    bool enable = !app->wifi.enabled;
    if (network_wifi_toggle(enable, error, sizeof(error))) {
        app->wifi.enabled = enable;
        network_wifi_scan_async(false);
        system_status_poll(&app->sys);
        ui_update_status(app);
        ui_toast(app, enable ? "Wi-Fi 已开启" : "Wi-Fi 已关闭");
    } else {
        ui_toast(app, error[0] ? error : "无法切换 Wi-Fi");
    }
    app_control_refresh(app);
}

void app_control_toggle_bluetooth(App *app)
{
    char error[256] = {0};
    bool enable = !app->bt.enabled;
    if (bluetooth_toggle(enable, error, sizeof(error))) {
        app->bt.enabled = enable;
        bluetooth_scan_async(false);
        ui_toast(app, enable ? "蓝牙已开启" : "蓝牙已关闭");
    } else {
        ui_toast(app, error[0] ? error : "无法切换蓝牙");
    }
    app_control_refresh(app);
}

void app_control_rescan_wifi(App *app)
{
    if (app->control_radio == 1) app_control_scan_bluetooth(app, true);
    else app_control_scan_wifi(app, true);
}

static int tuning_cluster_index(App *app, const char *policy)
{
    for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
        const PerfCluster *c = perf_cluster_at(&app->perf, i);
        if (c && strcmp(c->policy, policy) == 0) return i;
    }
    return -1;
}

static int tuning_gpu_index_for_hz(App *app, long hz)
{
    if (!gpu_has_freq_control(&app->gpu)) return -1;
    int best = 0;
    long best_delta = -1;
    for (int i = 0; i < gpu_freq_count(&app->gpu); i++) {
        long f = gpu_freq_at(&app->gpu, i);
        long d = f > hz ? f - hz : hz - f;
        if (best_delta < 0 || d < best_delta) { best_delta = d; best = i; }
    }
    return best;
}

void app_save_tuning_config(App *app)
{
    if (!app) return;
    char limits[1024];
    size_t used = 0;
    limits[0] = '\0';
    if (app->config.freq_persist) {
        for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
            const PerfCluster *c = perf_cluster_at(&app->perf, i);
            if (!c) continue;
            int n = snprintf(limits + used, sizeof(limits) - used, "%s%s=%ld",
                             used ? ";" : "", c->policy, c->max_freq);
            if (n < 0 || (size_t)n >= sizeof(limits) - used) break;
            used += (size_t)n;
        }
        if (gpu_has_freq_control(&app->gpu)) {
            int idx = gpu_freq_current_index(&app->gpu);
            int n;
            if (gpu_freq_is_level(&app->gpu))
                n = snprintf(limits + used, sizeof(limits) - used, "%sgpulevel=%d",
                             used ? ";" : "", idx);
            else
                n = snprintf(limits + used, sizeof(limits) - used, "%sgpuhz=%ld",
                             used ? ";" : "", gpu_freq_at(&app->gpu, idx));
            if (n > 0 && (size_t)n < sizeof(limits) - used) used += (size_t)n;
        }
        snprintf(app->config.freq_limits, sizeof(app->config.freq_limits), "%s", limits);
    } else {
        app->config.freq_limits[0] = '\0';
    }
    if (app->config.fan_persist) {
        app->config.fan_percent = app->fan.available ? app->fan.percent : app->config.fan_percent;
        app->config.fan_auto = app->fan.available ? !app->fan.manual : app->config.fan_auto;
    }
    config_save(&app->config);
}

void app_apply_saved_tuning(App *app)
{
    if (!app) return;
    if (app->config.freq_persist && app->config.freq_limits[0]) {
        char *copy = xstrdup(app->config.freq_limits);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ";", &save); tok;
             tok = strtok_r(NULL, ";", &save)) {
            char *eq = strchr(tok, '=');
            if (!eq) continue;
            *eq = '\0';
            const char *key = tok;
            const char *val = eq + 1;
            char err[160] = {0};
            if (strncmp(key, "policy", 6) == 0) {
                int idx = tuning_cluster_index(app, key);
                if (idx >= 0)
                    perf_set_cluster_max(&app->perf, idx, atol(val), err, sizeof(err));
            } else if (strcmp(key, "gpulevel") == 0) {
                gpu_set_max_freq(&app->gpu, atoi(val), err, sizeof(err));
            } else if (strcmp(key, "gpuhz") == 0) {
                int idx = tuning_gpu_index_for_hz(app, atol(val));
                if (idx >= 0) gpu_set_max_freq(&app->gpu, idx, err, sizeof(err));
            }
        }
        free(copy);
    }
    if (app->config.fan_persist && app->fan.available) {
        char err[160] = {0};
        if (app->config.fan_auto)
            fan_set_auto(&app->fan, err, sizeof(err));
        else
            fan_set_percent(&app->fan, app->config.fan_percent, err, sizeof(err));
    }
    fan_poll(&app->fan);
}

static void app_control_open_section_state(App *app, int row)
{
    if (!app) return;
    if (row < 0 || row > 5) row = 0;
    app->control_row = row;
    app->control_col = 0;
    app->control_focus = 0;
    app->control_subview = false;
    app->scx.pane = 0;
    if (row < 2) {
        app->control_view = STATUS_WIFI;
        app->control_radio = row;
        app->control_expanded = true;
        app->control_subview = false;
        if (row == 1) {
            snprintf(app->bt.message, sizeof(app->bt.message), "正在扫描蓝牙...");
            bluetooth_scan_async(true);
            ui_toast(app, "正在扫描蓝牙...");
        } else if (app->wifi.enabled) {
            network_wifi_scan_async(false);
        }
    } else if (row == 2) {
        /* Power is rendered in the right-hand pane of the same control
         * centre; selecting the row just moves focus there. */
        app->control_view = STATUS_WIFI;
        app->control_subview = false;
        app->control_col = 1;
        app->power_row = 0;
        app->adv_focus = -1;
        app->control_expanded = true;
        if (app->power_module == 0 && !app->perf.available && app->gpu.available)
            app->power_module = 1;
        if (app->power_module == 1 && !app->gpu.available && app->perf.available)
            app->power_module = 0;
        if (app->power_module == 1 && app->gpu.available)
            app->control_focus = mode_index_of(app->gpu.modes, app->gpu.mode);
        else if (app->perf.available)
            app->control_focus = mode_index_of(app->perf.modes, app->perf.mode);
    } else if (row == 4) {
        app->control_view = STATUS_WIFI;
        app->control_subview = false;
        app->control_col = 1;
        app->control_expanded = true;
        gamepad_profile_refresh_if_stale(1000);
        int cur = gamepad_profile_current_id();
        app->control_focus = cur >= 0 ? cur : 0;
    } else if (row == 5) {
        app->control_view = STATUS_WIFI;
        app->control_subview = false;
        app->control_col = 1;
        app->control_expanded = true;
        app->control_focus = 0;
        app_jl_refresh(app, false);
    } else {
        app->control_view = STATUS_WIFI;
        app->control_subview = false;
        app->control_col = 1;
        app->control_focus = 0;
        app->control_expanded = true;
        audio_graph_poll(&app->audio);
        if (!app->sysvol.available) system_volume_poll(&app->sysvol);
    }
}

void app_control_open_section(App *app, int row)
{
    if (!app) return;
    app_control_open_section_state(app, row);
    app->modal = MODAL_CONTROL;
    ui_refresh_control_modal(app);
}

void app_control_select_radio(App *app, int radio)
{
    if (radio != 0 && radio != 1) return;
    if (app->control_row == radio) {
        app->control_expanded = !app->control_expanded;
    } else {
        app->control_row = radio;
        app->control_radio = radio;
        app->control_expanded = true;
    }
    app->control_view = STATUS_WIFI;
    app->control_subview = false;
    app->control_col = 0;
    app->control_focus = 0;
    if (radio == 1) {
        /* 点进蓝牙页时立即开始 discovery，而不是只读 BlueZ 缓存。 */
        snprintf(app->bt.message, sizeof(app->bt.message), "正在扫描蓝牙...");
        bluetooth_scan_async(true);
        ui_toast(app, "正在扫描蓝牙...");
    }
    app->modal = MODAL_CONTROL;
    ui_refresh_control_modal(app);
}

void app_control_connect(App *app, int index)
{
    if (index < 0 || index >= app->wifi.count) return;
    WifiNetwork *n = &app->wifi.items[index];
    if (n->active) {
        ui_toast(app, "这个 Wi-Fi 已经连接");
        return;
    }
    snprintf(app->wifi_connect_ssid, sizeof(app->wifi_connect_ssid), "%s", n->ssid);
    app->wifi_connect_to_settings =
        app->screen == SCREEN_SETTINGS && app->modal != MODAL_CONTROL;
    if (n->secure) {
        app_open_text(app, TEXT_WIFI_PASSWORD, 0, "Wi-Fi 密码",
                      "", "输入密码；留空则尝试使用系统已保存的密码");
    } else {
        app_do_wifi_connect(app, n->ssid, "");
    }
}

void app_control_connect_bluetooth(App *app, int index)
{
    if (index < 0 || index >= app->bt.count) return;
    BtDevice *d = &app->bt.items[index];
    if (d->connected) {
        ui_toast(app, "这个蓝牙设备已经连接");
        return;
    }
    bool to_settings = app->screen == SCREEN_SETTINGS &&
                       app->modal != MODAL_CONTROL;
    bluetooth_connect_async(d->address);
    app->modal = to_settings ? MODAL_NONE : MODAL_CONTROL;
    app_control_refresh(app);
    char msg[192];
    snprintf(msg, sizeof(msg), "正在连接蓝牙设备：%s",
             d->name[0] ? d->name : d->address);
    ui_toast(app, msg);
}

void app_control_activate(App *app)
{
    if (app->control_col == 1 && app->control_row == 5) {
        control_light_pane_input(app, IN_CONFIRM);
        return;
    }
    if (app->control_col == 0) {
        /* A on 电源 opens the system power menu (sleep/reboot/power off/log
         * out).  Right/X still enters the inline tuning pane for CPU, GPU,
         * brightness and fan. */
        if (app->control_row == 2)
            app_open_power_menu(app);
        else
            app_control_open_section(app, app->control_row);
    } else if (app->control_radio == 1) {
        app_control_connect_bluetooth(app, app->control_focus);
    } else {
        app_control_connect(app, app->control_focus);
    }
}

void app_control_volume_set(App *app, int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    if (!app->sysvol.available) system_volume_poll(&app->sysvol);
    if (!app->sysvol.available) {
        ui_toast(app, "系统音量不可用（需要 PipeWire / wpctl）");
        return;
    }
    if (!system_volume_apply(&app->sysvol, volume)) {
        ui_toast(app, "无法设置系统音量");
        return;
    }
    if (app->ui.modal && app->control_view == STATUS_VOLUME)
        ui_update_volume_modal(app);
    if (app->control_osd) app->control_osd_until = lv_tick_get() + 2000;
    ui_update_status(app);
    if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        ui_update_settings(app);
}

void app_control_volume(App *app, int delta)
{
    if (!app->sysvol.available) system_volume_poll(&app->sysvol);
    if (!app->sysvol.available) {
        ui_toast(app, "系统音量不可用（需要 PipeWire / wpctl）");
        return;
    }
    if (!system_volume_delta(&app->sysvol, delta)) {
        ui_toast(app, "无法设置系统音量");
        return;
    }
    if (app->ui.modal && app->control_view == STATUS_VOLUME)
        ui_update_volume_modal(app);
    ui_update_status(app);
    if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        ui_update_settings(app);
}

static void app_control_toggle_mute(App *app)
{
    if (!app->sysvol.available) system_volume_poll(&app->sysvol);
    if (!app->sysvol.available) {
        ui_toast(app, "系统音量不可用（需要 PipeWire / wpctl）");
        return;
    }
    if (system_volume_toggle_mute(&app->sysvol)) {
        ui_update_status(app);
        app_control_refresh(app);
    }
}

static void app_control_audio_node_step(App *app, int id, int pct, int delta)
{
    if (id <= 0) return;
    int v = pct + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (audio_set_node_volume(id, v)) {
        audio_graph_poll(&app->audio);
        app_control_refresh(app);
    }
}

int app_ui_scale_max(App *app)
{
    (void)app;
    /* The preferred 1080p layout is the new 100 %.  Going above 150 % would
     * drop the logical surface below 640x480 on the 1920x1080 panel. */
    return 150;
}

/* Reference scale for this panel: the size that used to be the 150 % preset
 * on 1080p.  It is now the 100 % baseline, so the existing preferred layout
 * is what "100 %" means; higher values scale that design up. */
int app_ui_scale_base(App *app)
{
    (void)app;
    /* Compositor output baseline.  Taiji and foreground apps now run on a
     * native 1920x1080 surface at 1.0; the internal 150 % design baseline is
     * handled separately by app_effective_ui_scale(). */
    return 100;
}

/* The percentage the user picked.  100 % is the preferred baseline above;
 * this value scales that design. */
int app_ui_scale_setting(App *app)
{
    int pct = app->config.ui_scale;
    if (app->config.ui_scale_auto) pct = 100;
    if (pct < 100) pct = 100;
    if (pct > 300) pct = 300;
    int max = app_ui_scale_max(app);
    if (pct > max) pct = max;
    return pct;
}

/* Effective scale for third-party apps: explicit app_scale if configured,
 * otherwise follow the UI scale setting. */
int app_third_party_scale_setting(App *app)
{
    int pct = app->config.app_scale;
    if (pct < 100 || pct > 200) pct = app_ui_scale_setting(app);
    if (pct < 100) pct = 100;
    if (pct > 200) pct = 200;
    return pct;
}

/* Output scale used by the compositor for third-party apps. */
double app_output_scale_factor(App *app)
{
    double base = (double)app_ui_scale_base(app) / 100.0;
    int pct = app_third_party_scale_setting(app);
    double f = base * (double)pct / 100.0;
    if (f < 1.0) f = 1.0;
    if (f > 3.0) f = 3.0;
    return f;
}

/* Internal LVGL design scale.  In the Wayland kiosk the compositor output is
 * set to the user's scale, so Taiji itself renders at 100 % on the smaller
 * logical surface; that keeps Taiji and apps on one shared scale and removes
 * the window resize when switching to the overview. */
int app_effective_ui_scale(App *app)
{
    const char *mode = getenv("TAIJI_SESSION_MODE");
    bool compositor = mode && strcmp(mode, "wayland") == 0;
    int pct = app_ui_scale_setting(app);
    if (compositor) {
        /* Native 1920 rendering: the preferred sizes are the 150 % design,
         * and the setting scales that design.  All page layouts read this
         * value, so 125/150 % actually enlarges every page. */
        int internal = 150 * pct / 100;
        if (internal < 100) internal = 100;
        if (internal > 300) internal = 300;
        return internal;
    }
    return pct;
}

static void app_clear_advanced_freq(App *app)
{
    if (!app) return;
    char err[160] = {0};
    for (int i = 0; i < perf_cluster_count(&app->perf); i++)
        perf_restore_cluster_max(&app->perf, i, err, sizeof(err));
    if (gpu_has_freq_control(&app->gpu))
        gpu_restore_max_freq(&app->gpu, err, sizeof(err));
    app->config.freq_limits[0] = '\0';
    if (app->config.freq_persist) app_save_tuning_config(app);
    else config_save(&app->config);
}

static void app_control_set_fan(App *app, int pct)
{
    if (!app || !app->fan.available) {
        ui_toast(app, "风扇控制不可用");
        return;
    }
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    char err[160] = {0};
    if (!fan_set_percent(&app->fan, pct, err, sizeof(err)) && err[0])
        ui_toast(app, err);
    if (app->config.fan_persist) {
        app->config.fan_percent = app->fan.percent;
        app->config.fan_auto = !app->fan.manual;
        config_save(&app->config);
    }
    fan_poll(&app->fan);
    app_control_refresh(app);
}

static void app_control_toggle_fan(App *app)
{
    if (!app || !app->fan.available) {
        ui_toast(app, "风扇控制不可用");
        return;
    }
    char err[160] = {0};
    if (app->fan.manual) {
        if (!fan_set_auto(&app->fan, err, sizeof(err)) && err[0])
            ui_toast(app, err);
    } else {
        int pct = app->fan.percent >= 5 ? app->fan.percent : 30;
        if (!fan_set_percent(&app->fan, pct, err, sizeof(err)) && err[0])
            ui_toast(app, err);
    }
    if (app->config.fan_persist) {
        app->config.fan_percent = app->fan.percent;
        app->config.fan_auto = !app->fan.manual;
        config_save(&app->config);
    }
    fan_poll(&app->fan);
    app_control_refresh(app);
}

static void app_control_toggle_fan_persist(App *app)
{
    app->config.fan_persist = !app->config.fan_persist;
    if (app->config.fan_persist) {
        app->config.fan_percent = app->fan.available ? app->fan.percent : 30;
        app->config.fan_auto = app->fan.available ? !app->fan.manual : false;
    }
    config_save(&app->config);
    app_control_refresh(app);
}

void app_control_set_perf(App *app, int mode)
{
    if (!app->perf.available) {
        ui_toast(app, "当前系统不支持切换性能模式");
        return;
    }
    char error[256] = {0};
    bool ok = perf_set(&app->perf, mode, error, sizeof(error));
    if (ok) {
        app_clear_advanced_freq(app);
        app->power_module = 0;
        int idx = 0;
        for (int i = 0; i < 3; i++) {
            if (!app->perf.modes[i]) continue;
            if (i == mode) { app->control_focus = idx; break; }
            idx++;
        }
        char msg[96];
        snprintf(msg, sizeof(msg), "性能模式：%s", perf_mode_label(mode));
        ui_toast(app, msg);
        ui_update_status(app);
    } else {
        ui_toast(app, error[0] ? error : "无法切换性能模式");
    }
    app_control_refresh(app);
}

void app_control_set_gpu(App *app, int mode)
{
    if (!app->gpu.available) {
        ui_toast(app, "当前系统不支持切换 GPU 性能模式");
        return;
    }
    char error[256] = {0};
    bool ok = gpu_set(&app->gpu, mode, error, sizeof(error));
    if (ok) {
        app_clear_advanced_freq(app);
        app->power_module = 1;
        app->control_focus = mode_index_of(app->gpu.modes, mode);
        char msg[96];
        snprintf(msg, sizeof(msg), "GPU 模式：%s", gpu_mode_label(mode));
        ui_toast(app, msg);
    } else {
        ui_toast(app, error[0] ? error : "无法切换 GPU 模式");
    }
    app_control_refresh(app);
}

/* ── Modals: text / confirm / choice ─────────────────────────────────────── */

void app_open_rom_dir_picker(App *app)
{
    if (!app) return;
    app->menu_bar_focus = false;
    app->side_nav = false;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->text_purpose = TEXT_ROOT_PICK;
    app->input_buf[0] = '\0';
    app->input_cursor = 0;
    if (!app_files_pick_supported(app)) {
        app_open_text(app, TEXT_ROOT, 0, "添加游戏目录", "",
                      "输入 ROM 根目录路径，例如 ~/ROMs 或 /Volumes/Games");
        return;
    }
    app_files_pick_start(app);
}

void app_open_media_dir_picker(App *app)
{
    if (!app) return;
    app->menu_bar_focus = false;
    app->side_nav = false;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->text_purpose = TEXT_MEDIA_PICK;
    snprintf(app->input_buf, sizeof(app->input_buf), "%s",
             app->config.media_dir ? app->config.media_dir : "");
    app->input_cursor = (int)strlen(app->input_buf);
    if (!app_files_pick_supported(app)) {
        app_open_text(app, TEXT_MEDIA_DIR, 0, "导入媒体库",
                      app->config.media_dir ? app->config.media_dir : "",
                      "输入媒体库目录，例如 ~/ROMs 或 ~/Downloads；支持 media/<游戏名>/boxFront 封面目录。");
        return;
    }
    app_files_pick_start(app);
}

void app_open_armdeck_update_picker(App *app)
{
    if (!app) return;
    app->menu_bar_focus = false;
    app->side_nav = false;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->text_purpose = TEXT_ARMDECK_UPDATE_PICK;
    const char *cur = "";
    if (app->armdeck_update_scan_source[0] &&
        strcmp(app->armdeck_update_scan_source, "auto") != 0 &&
        strcmp(app->armdeck_update_scan_source, "online") != 0)
        cur = app->armdeck_update_scan_source;
    snprintf(app->input_buf, sizeof(app->input_buf), "%s", cur);
    app->input_cursor = (int)strlen(app->input_buf);
    if (!app_files_pick_supported(app)) {
        app_open_text(app, TEXT_ARMDECK_UPDATE_PATH, 0,
                      "指定离线包路径", cur,
                      "输入离线包文件或目录的绝对路径，例如 /home/armdeck/armdeckupd/。");
        return;
    }
    app_files_pick_start(app);
}

void app_open_wallpaper_picker(App *app, bool lock_screen)
{
    if (!app) return;
    app->menu_bar_focus = false;
    app->side_nav = false;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->wallpaper_lock = lock_screen;
    app->text_purpose = TEXT_WALLPAPER_PICK;
    const char *cur = lock_screen
                          ? (app->config.lock_wallpaper_path
                                 ? app->config.lock_wallpaper_path : "")
                          : (app->config.wallpaper_path
                                 ? app->config.wallpaper_path : "");
    snprintf(app->input_buf, sizeof(app->input_buf), "%s", cur);
    app->input_cursor = (int)strlen(app->input_buf);
    if (!app_files_pick_supported(app)) {
        app_open_text(app, TEXT_WALLPAPER, lock_screen ? 1 : 0,
                      lock_screen ? "锁屏壁纸" : "主页壁纸", cur,
                      "输入图片路径，例如 ~/Pictures/wallpaper.png；支持 PNG/JPG/WebP/BMP。");
        return;
    }
    app_files_pick_start(app);
}

void app_open_text(App *app, TextPurpose purpose, int arg, const char *title,
                   const char *value, const char *hint)
{
    app->modal = MODAL_TEXT;
    app->text_purpose = purpose;
    app->modal_arg = arg;
    snprintf(app->modal_title, sizeof(app->modal_title), "%s", title ? title : "");
    snprintf(app->modal_hint, sizeof(app->modal_hint), "%s", hint ? hint : "");
    snprintf(app->input_buf, sizeof(app->input_buf), "%s", value ? value : "");
    app->input_cursor = (int)strlen(app->input_buf);
    ui_set_input_active(true);
    ui_build_modal(app);
}

void app_open_confirm(App *app, ConfirmPurpose purpose, int arg,
                      const char *title, const char *body)
{
    app->modal = MODAL_CONFIRM;
    app->confirm_purpose = purpose;
    if (purpose != CONFIRM_PAUSE_LIMIT) {
        app->pending_app_id[0] = '\0';
        app->pending_evict_id[0] = '\0';
    }
    app->modal_arg = arg;
    app->confirm_focus = 0;
    snprintf(app->modal_title, sizeof(app->modal_title), "%s", title ? title : "");
    snprintf(app->modal_body, sizeof(app->modal_body), "%s", body ? body : "");
    ui_build_modal(app);
}

static AppEntry *app_edit_entry(App *app)
{
    if (!app || app->app_edit_index < 0 || app->app_edit_index >= app->apps.count)
        return NULL;
    return &app->apps.apps[app->app_edit_index];
}

static bool theme_auto_choice_available(void);

/* Shared dynamic choice lists used by Settings entries.  Returning -1 means
 * the purpose is not one of these shared lists. */
static int scx_flat_count(void)
{
    int n = 1;
    for (int s = 1; s < scx_sched_count(); s++) {
        int mc = scx_sched_mode_count(s);
        if (mc > 0) n += mc;
    }
    return n;
}

static void scx_flat_map(int idx, int *sched, int *mode)
{
    *sched = 0;
    *mode = 0;
    if (idx <= 0) return;
    idx--;
    for (int s = 1; s < scx_sched_count(); s++) {
        int mc = scx_sched_mode_count(s);
        if (mc <= 0) continue;
        if (idx < mc) {
            *sched = s;
            *mode = idx;
            return;
        }
        idx -= mc;
    }
}

/* Auto screen-off idle timeout choices, in seconds.  0 disables it. */
static const int k_auto_off_secs[] = {0, 30, 60, 180, 300, 600, 1800};
static const char *const k_auto_off_labels[] = {
    "关闭", "30秒", "1分钟", "3分钟", "5分钟", "10分钟", "30分钟"
};
#define AUTO_OFF_OPTION_COUNT \
    ((int)(sizeof(k_auto_off_secs) / sizeof(k_auto_off_secs[0])))

static int auto_off_option_index(int sec)
{
    for (int i = 0; i < AUTO_OFF_OPTION_COUNT; i++)
        if (k_auto_off_secs[i] == sec) return i;
    for (int i = 0; i < AUTO_OFF_OPTION_COUNT; i++)
        if (k_auto_off_secs[i] == 300) return i;
    return 0;
}

static void armdeck_status_text(App *app, char *out, size_t out_size);
static void armdeck_size_text(long long bytes, char *out, size_t out_size);

static const char *armdeck_update_mode_label(const char *mode)
{
    if (!mode) return "系统更新";
    if (strcmp(mode, "armdecksys") == 0 || strcmp(mode, "incremental") == 0)
        return "增量更新";
    if (strcmp(mode, "esp") == 0 || strcmp(mode, "boot") == 0)
        return "Boot 组件";
    if (strcmp(mode, "image") == 0 || strcmp(mode, "full") == 0)
        return "整卡镜像";
    return mode[0] ? mode : "系统更新";
}

static void armdeck_candidate_filename(const ArmdeckUpdateCandidate *c,
                                       char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!c) return;
    if (c->filename[0]) {
        snprintf(out, out_size, "%s", c->filename);
        return;
    }
    const char *p = c->path[0] ? c->path : c->url;
    const char *base = strrchr(p, '/');
    base = (base && base[1]) ? base + 1 : p;
    size_t n = strcspn(base, "?#");
    snprintf(out, out_size, "%.*s", (int)n, base);
}

static const char *update_custom_scan_path(App *app)
{
    if (!app) return "";
    const char *src = app->armdeck_update_scan_source;
    if (!src || !*src || strcmp(src, "auto") == 0 || strcmp(src, "online") == 0)
        return "";
    return src;
}

static int update_first_valid_armdeck(App *app)
{
    if (!app) return -1;
    for (int i = 0; i < app->armdeck_update_count; i++) {
        ArmdeckUpdateCandidate *c = &app->armdeck_updates[i];
        if (c->valid && !c->disabled) return i;
    }
    return -1;
}

static int update_component_failed_count(App *app)
{
    if (!app) return 0;
    int failed = 0;
    for (int i = 0; i < app->update_component_count; i++)
        if (!app->update_components[i].checked) failed++;
    return failed;
}

static void update_center_option(App *app, int index, char *title,
                                 size_t title_size, char *note, size_t note_size)
{
    if (title && title_size) title[0] = '\0';
    if (note && note_size) note[0] = '\0';
    if (!app) return;
    int comp = app_update_available_count(app);
    int sys = app_armdeck_valid_update_count(app);
    bool arm = app_armdeck_update_available();
    if (index == 0) {
        int failed = update_component_failed_count(app);
        if (app->update_unified_check || app->update_checking) {
            snprintf(title, title_size, "正在检查太极及应用更新");
            snprintf(note, note_size, "%s", "请稍候");
        } else if (app->update_installing) {
            snprintf(title, title_size, "正在安装太极及应用更新");
            snprintf(note, note_size, "%s", "请稍候");
        } else if (comp > 0) {
            snprintf(title, title_size, "安装太极及应用更新");
            snprintf(note, note_size, "%d 项可用", comp);
        } else if (app->update_check_ok && failed == 0) {
            snprintf(title, title_size, "太极及应用：已是最新");
            snprintf(note, note_size, "%s", "点击重新检查");
        } else if (app->update_check_ok && failed > 0) {
            snprintf(title, title_size, "太极及应用：部分检查失败");
            snprintf(note, note_size, "%d 项失败，点击重试", failed);
        } else if (app->update_error[0]) {
            snprintf(title, title_size, "检查太极及应用更新");
            snprintf(note, note_size, "%s", "上次失败，点击重试");
        } else {
            snprintf(title, title_size, "检查太极及应用更新");
            snprintf(note, note_size, "%s", "点击检查");
        }
        return;
    }
    if (!arm) return;
    if (index == 1) {
        if (app->armdeck_update_scanning) {
            snprintf(title, title_size, "正在检查 ArmDeck 系统更新");
            snprintf(note, note_size, "%s", "请稍候");
        } else if (app->armdeck_update_installing) {
            if (strcmp(app->armdeck_update_install_mode, "image") == 0)
                snprintf(title, title_size, "正在下载整卡镜像");
            else
                snprintf(title, title_size, "正在安装 ArmDeck 系统更新");
            armdeck_status_text(app, note, note_size);
            if (!note[0]) snprintf(note, note_size, "%s", "请稍候");
        } else if (sys > 0) {
            snprintf(title, title_size, "安装 ArmDeck 系统更新");
            snprintf(note, note_size, "%d 项可用", sys);
        } else if (app->armdeck_update_scan_ok) {
            bool has_up_to_date = false, has_invalid = false;
            const char *first_err = "";
            for (int i = 0; i < app->armdeck_update_count; i++) {
                const ArmdeckUpdateCandidate *c = &app->armdeck_updates[i];
                if (c->up_to_date) has_up_to_date = true;
                else if (!c->valid || c->disabled) {
                    has_invalid = true;
                    if (!first_err[0] && c->error[0]) first_err = c->error;
                }
            }
            if (has_up_to_date) {
                snprintf(title, title_size, "ArmDeck 系统：已是最新");
                snprintf(note, note_size, "%s", "点击在线检查");
            } else if (has_invalid && app->armdeck_update_count > 0) {
                snprintf(title, title_size, "ArmDeck 系统：检查失败");
                snprintf(note, note_size, "%s",
                         first_err[0] ? first_err : "点击重试");
            } else {
                snprintf(title, title_size, "ArmDeck 系统：已是最新");
                snprintf(note, note_size, "%s", "点击在线检查");
            }
        } else if (app->armdeck_update_error[0]) {
            snprintf(title, title_size, "ArmDeck 系统：检查失败");
            snprintf(note, note_size, "%s", "点击重试");
        } else {
            snprintf(title, title_size, "检查 ArmDeck 系统更新");
            snprintf(note, note_size, "%s", "点击在线检查");
        }
        return;
    }
    if (index == 2) {
        const char *custom = update_custom_scan_path(app);
        int vi = update_first_valid_armdeck(app);
        if (custom[0] && vi >= 0) {
            snprintf(title, title_size, "安装离线更新包");
            const char *p = app->armdeck_updates[vi].path;
            const char *base = strrchr(p, '/');
            base = (base && base[1]) ? base + 1 : p;
            if (app->armdeck_updates[vi].version[0])
                snprintf(note, note_size, "%s  v%s", base,
                         app->armdeck_updates[vi].version);
            else
                snprintf(note, note_size, "%s", base);
        } else if (custom[0]) {
            const char *err = app->armdeck_update_error;
            if (app->armdeck_update_count > 0 &&
                app->armdeck_updates[0].error[0])
                err = app->armdeck_updates[0].error;
            snprintf(title, title_size, "离线更新包不可用，重新选择");
            snprintf(note, note_size, "%s",
                     err[0] ? err : "点击重新选择文件或目录");
        } else {
            snprintf(title, title_size, "指定离线更新包路径");
            snprintf(note, note_size, "%s", "输入文件或目录");
        }
        return;
    }
    if (index == 3) {
        snprintf(title, title_size, "更换离线更新包路径");
        snprintf(note, note_size, "%s", "选择其他文件或目录");
    }
}

#define JL_TEXT_COLOR_STATIC 1000
#define JL_TEXT_COLOR_PRIMARY 1001
#define JL_TEXT_COLOR_SECONDARY 1002

static int jl_scope_count(const App *app)
{
    if (!app) return 1;
    int n = 1;
    for (int i = 0; i < app->jl.side_count; i++)
        n += 1 + app->jl.sides[i].zone_count;
    return n;
}

static bool jl_scope_at(const App *app, int index, char *side, size_t sn,
                        char *zone, size_t zn)
{
    if (!app || index < 0) return false;
    if (index == 0) {
        snprintf(side, sn, "both");
        snprintf(zone, zn, "all");
        return true;
    }
    int k = 1;
    for (int i = 0; i < app->jl.side_count; i++) {
        const JlSide *s = &app->jl.sides[i];
        if (index == k++) {
            snprintf(side, sn, "%s", s->id);
            snprintf(zone, zn, "all");
            return true;
        }
        for (int z = 0; z < s->zone_count; z++) {
            if (index == k++) {
                snprintf(side, sn, "%s", s->id);
                snprintf(zone, zn, "%s", s->zones[z].id);
                return true;
            }
        }
    }
    return false;
}

static int jl_scope_current(const App *app)
{
    if (!app) return 0;
    int k = 1;
    for (int i = 0; i < app->jl.side_count; i++) {
        const JlSide *s = &app->jl.sides[i];
        if (strcmp(app->config.jl_scope_side, s->id) == 0 &&
            strcmp(app->config.jl_scope_zone, "all") == 0)
            return k;
        k++;
        for (int z = 0; z < s->zone_count; z++) {
            if (strcmp(app->config.jl_scope_side, s->id) == 0 &&
                strcmp(app->config.jl_scope_zone, s->zones[z].id) == 0)
                return k;
            k++;
        }
    }
    return 0;
}

static int jl_user_preset_count(const App *app)
{
    int n = 0;
    if (!app) return 0;
    for (int i = 0; i < app->jl.preset_count; i++)
        if (app->jl.presets[i].user) n++;
    return n;
}

static int jl_user_preset_index(const App *app, int visible)
{
    if (!app || visible < 0) return -1;
    int n = 0;
    for (int i = 0; i < app->jl.preset_count; i++) {
        if (!app->jl.presets[i].user) continue;
        if (n == visible) return i;
        n++;
    }
    return -1;
}

static const char *jl_color_value(App *app, int target)
{
    if (app && target == 2) return app->config.jl_color2;
    return app ? app->config.jl_color : "";
}

static int jl_palette_count(void)
{
    int n = 0;
    jl_color_palette(&n);
    return n;
}

static int jl_color_current(App *app, int target)
{
    int n = jl_palette_count();
    const char *cur = jl_color_value(app, target);
    const char *const *pal = jl_color_palette(NULL);
    for (int i = 0; i < n; i++)
        if (strcasecmp(pal[i], cur) == 0) return i;
    return n; /* custom */
}

static int jl_side_current(App *app)
{
    if (!app) return 0;
    if (!app->config.jl_side[0] || strcmp(app->config.jl_side, "both") == 0)
        return 0;
    for (int i = 0; i < app->jl.side_count; i++)
        if (strcmp(app->jl.sides[i].id, app->config.jl_side) == 0)
            return i + 1;
    return 0;
}

int app_choice_index_count(App *app)
{
    if (!app) return -1;
    switch (app->choice_purpose) {
    case CHOICE_WIFI_NETWORK:
        return app->wifi.count < 64 ? app->wifi.count : 64;
    case CHOICE_BT_DEVICE:
        return app->bt.count < 64 ? app->bt.count : 64;
    case CHOICE_CPU_MODE: {
        int n = perf_mode_count(&app->perf);
        return n > 0 ? n : 0;
    }
    case CHOICE_GPU_MODE: {
        int n = gpu_mode_count(&app->gpu);
        return n > 0 ? n : 0;
    }
    case CHOICE_CPU_FREQ: {
        const PerfCluster *c = perf_cluster_at(&app->perf, app->choice_aux);
        int n = c ? c->freq_count : 0;
        if (n > 62) n = 62;
        return n + 1;
    }
    case CHOICE_GPU_FREQ: {
        int n = gpu_has_freq_control(&app->gpu) ? gpu_freq_count(&app->gpu) : 0;
        if (n > 62) n = 62;
        return n + 1;
    }
    case CHOICE_AUDIO_SINK:
        return app->audio.sink_count;
    case CHOICE_AUDIO_SOURCE:
        return app->audio.source_count;
    case CHOICE_SCX:
        return scx_flat_count();
    case CHOICE_GAMEPAD_PROFILE:
        return GPAD_PROFILE_COUNT;
    case CHOICE_AUTO_SCREEN_OFF:
        return AUTO_OFF_OPTION_COUNT;
    case CHOICE_ARMDECK_UPDATES:
        return app->armdeck_update_count;
    case CHOICE_UPDATE_CENTER:
        if (!app_armdeck_update_available()) return 1;
        return (update_custom_scan_path(app)[0] &&
                update_first_valid_armdeck(app) >= 0) ? 4 : 3;
    case CHOICE_JL_SCOPE:
        return jl_scope_count(app);
    case CHOICE_JL_COLOR:
        return jl_palette_count() + 1;
    case CHOICE_JL_EFFECT: {
        int n = 0;
        jl_effect_list(&n);
        return n;
    }
    case CHOICE_JL_SIDE:
        return 1 + (app ? app->jl.side_count : 0);
    case CHOICE_JL_DIRECTION:
        return 2;
    case CHOICE_JL_COLOR_MODE:
        return 3;
    case CHOICE_JL_PRESET:
        return app ? app->jl.preset_count : 0;
    case CHOICE_JL_PRESET_DELETE:
        return jl_user_preset_count(app);
    default:
        return -1;
    }
}

int app_choice_current_option(App *app)
{
    if (!app) return -1;
    switch (app->choice_purpose) {
    case CHOICE_WIFI_NETWORK:
        for (int i = 0; i < app->wifi.count; i++)
            if (app->wifi.items[i].active) return i;
        return 0;
    case CHOICE_BT_DEVICE:
        for (int i = 0; i < app->bt.count; i++)
            if (app->bt.items[i].connected) return i;
        return 0;
    case CHOICE_CPU_MODE: {
        int n = perf_mode_count(&app->perf);
        for (int i = 0; i < n; i++)
            if (perf_mode_at(&app->perf, i) == app->perf.mode) return i;
        return 0;
    }
    case CHOICE_GPU_MODE: {
        int n = gpu_mode_count(&app->gpu);
        for (int i = 0; i < n; i++)
            if (gpu_mode_at(&app->gpu, i) == app->gpu.mode) return i;
        return 0;
    }
    case CHOICE_CPU_FREQ: {
        const PerfCluster *c = perf_cluster_at(&app->perf, app->choice_aux);
        if (!c || c->freq_count <= 0) return 0;
        if (c->max_freq >= c->default_max) return 0;
        int best = 0;
        for (int k = 0; k < c->freq_count && k < 62; k++) {
            if (c->freqs[k] == c->max_freq) return k + 1;
            if (c->freqs[k] <= c->max_freq) best = k;
        }
        return best + 1;
    }
    case CHOICE_GPU_FREQ: {
        if (!gpu_has_freq_control(&app->gpu)) return 0;
        int idx = gpu_freq_current_index(&app->gpu);
        if (idx == app->gpu.freq_orig_index) return 0;
        if (idx < 0) idx = 0;
        if (idx > 61) idx = 61;
        return idx + 1;
    }
    case CHOICE_AUDIO_SINK:
        for (int i = 0; i < app->audio.sink_count; i++)
            if (app->audio.sinks[i].is_default) return i;
        return 0;
    case CHOICE_AUDIO_SOURCE:
        for (int i = 0; i < app->audio.source_count; i++)
            if (app->audio.sources[i].is_default) return i;
        return 0;
    case CHOICE_SCX: {
        int total = scx_flat_count();
        for (int i = 0; i < total; i++) {
            int sched = 0, mode = 0;
            scx_flat_map(i, &sched, &mode);
            if (sched == app->scx.saved_sched && mode == app->scx.saved_mode)
                return i;
        }
        return 0;
    }
    case CHOICE_GAMEPAD_PROFILE: {
        int cur = gamepad_profile_current_id();
        return cur >= 0 && cur < GPAD_PROFILE_COUNT ? cur : 0;
    }
    case CHOICE_AUTO_SCREEN_OFF:
        return auto_off_option_index(app->config.auto_screen_off_sec);
    case CHOICE_ARMDECK_UPDATES:
        return app->armdeck_update_count > 0 ? 0 : -1;
    case CHOICE_UPDATE_CENTER:
        return -1;
    case CHOICE_JL_SCOPE:
        return jl_scope_current(app);
    case CHOICE_JL_COLOR:
        return jl_color_current(app, app ? app->choice_aux : 0);
    case CHOICE_JL_EFFECT: {
        int n = 0;
        const JlEffectInfo *list = jl_effect_list(&n);
        for (int i = 0; i < n; i++)
            if (strcmp(list[i].name, app->config.jl_effect) == 0) return i;
        return 0;
    }
    case CHOICE_JL_SIDE:
        return jl_side_current(app);
    case CHOICE_JL_DIRECTION:
        return strcmp(app->config.jl_direction, "ccw") == 0 ? 1 : 0;
    case CHOICE_JL_COLOR_MODE:
        if (strcmp(app->config.jl_color_mode, "fixed") == 0) return 1;
        if (strcmp(app->config.jl_color_mode, "direction") == 0) return 2;
        return 0;
    case CHOICE_JL_PRESET:
    case CHOICE_JL_PRESET_DELETE:
        return -1;
    default:
        return -1;
    }
}

const char *app_choice_option_label(App *app, int index)
{
    static char bufs[64][128];
    if (!app || index < 0 || index >= 64) return "";
    char *b = bufs[index];
    b[0] = '\0';
    switch (app->choice_purpose) {
    case CHOICE_WIFI_NETWORK:
        if (index < app->wifi.count)
            return app->wifi.items[index].ssid[0]
                       ? app->wifi.items[index].ssid : "(隐藏网络)";
        break;
    case CHOICE_BT_DEVICE:
        if (index < app->bt.count)
            return app->bt.items[index].name[0]
                       ? app->bt.items[index].name : app->bt.items[index].address;
        break;
    case CHOICE_CPU_MODE: {
        int mode = perf_mode_at(&app->perf, index);
        if (mode != PERF_MODE_NONE) return perf_mode_label(mode);
        break;
    }
    case CHOICE_GPU_MODE: {
        int mode = gpu_mode_at(&app->gpu, index);
        if (mode != GPU_MODE_NONE) return gpu_mode_label(mode);
        break;
    }
    case CHOICE_CPU_FREQ: {
        if (index == 0) return "自动（不限制）";
        const PerfCluster *c = perf_cluster_at(&app->perf, app->choice_aux);
        int k = index - 1;
        if (c && k >= 0 && k < c->freq_count)
            snprintf(b, 128, "%ld MHz", c->freqs[k] / 1000);
        break;
    }
    case CHOICE_GPU_FREQ: {
        if (index == 0) return "自动（不限制）";
        int k = index - 1;
        if (gpu_has_freq_control(&app->gpu) && k >= 0 &&
            k < gpu_freq_count(&app->gpu)) {
            if (gpu_freq_is_level(&app->gpu))
                snprintf(b, 128, i18n_language() == 1 ? "Level %d" : "档位 %d",
                         k + 1);
            else
                snprintf(b, 128, "%ld MHz", gpu_freq_at(&app->gpu, k) / 1000000);
        }
        break;
    }
    case CHOICE_AUDIO_SINK:
        if (index < app->audio.sink_count)
            return app->audio.sinks[index].name;
        break;
    case CHOICE_AUDIO_SOURCE:
        if (index < app->audio.source_count)
            return app->audio.sources[index].name;
        break;
    case CHOICE_SCX: {
        if (index == 0) return "默认（EEVDF）";
        int sched = 0, mode = 0;
        scx_flat_map(index, &sched, &mode);
        if (sched > 0)
            snprintf(b, 128, "%s（%s）", scx_sched_label(sched),
                     scx_mode_label(sched, mode));
        break;
    }
    case CHOICE_GAMEPAD_PROFILE:
        if (index >= 0 && index < GPAD_PROFILE_COUNT)
            return gamepad_profile_label(index);
        break;
    case CHOICE_AUTO_SCREEN_OFF:
        if (index >= 0 && index < AUTO_OFF_OPTION_COUNT)
            snprintf(b, 128, "%s", k_auto_off_labels[index]);
        break;
    case CHOICE_ARMDECK_UPDATES:
        if (index >= 0 && index < app->armdeck_update_count) {
            const ArmdeckUpdateCandidate *c = &app->armdeck_updates[index];
            const char *ml = tr(armdeck_update_mode_label(c->mode));
            if (c->version[0])
                snprintf(b, 128, "%s v%s", ml, c->version);
            else {
                char fn[192];
                armdeck_candidate_filename(c, fn, sizeof(fn));
                snprintf(b, 128, "%s · %s", ml, fn[0] ? fn : "-");
            }
            return b;
        }
        break;
    case CHOICE_UPDATE_CENTER: {
        char note[256];
        update_center_option(app, index, b, 128, note, sizeof(note));
        if (b[0]) return b;
        break;
    }
    case CHOICE_JL_SCOPE: {
        char side[32], zone[32];
        if (!jl_scope_at(app, index, side, sizeof(side), zone, sizeof(zone)))
            break;
        if (strcmp(side, "both") == 0) {
            snprintf(b, 128, "全部灯区");
        } else {
            char sbuf[64];
            app_jl_side_label(app, side, sbuf, sizeof(sbuf));
            if (strcmp(zone, "all") == 0) {
                snprintf(b, 128, "%s", sbuf);
            } else {
                JlSide *s = NULL;
                for (int i = 0; i < app->jl.side_count; i++)
                    if (strcmp(app->jl.sides[i].id, side) == 0) {
                        s = &app->jl.sides[i];
                        break;
                    }
                const char *zl = zone;
                if (s) {
                    for (int z = 0; z < s->zone_count; z++)
                        if (strcmp(s->zones[z].id, zone) == 0) {
                            zl = s->zones[z].label[0] ? s->zones[z].label : zone;
                            break;
                        }
                }
                snprintf(b, 128, "%s / %s", sbuf, zl);
            }
        }
        return b;
    }
    case CHOICE_JL_COLOR: {
        int n = jl_palette_count();
        if (index < n) return jl_color_palette(NULL)[index];
        return "自定义颜色...";
    }
    case CHOICE_JL_EFFECT: {
        int n = 0;
        const JlEffectInfo *list = jl_effect_list(&n);
        if (index >= 0 && index < n) return list[index].label;
        break;
    }
    case CHOICE_JL_SIDE:
        if (index == 0) return "左右摇杆";
        if (index > 0 && index <= app->jl.side_count)
            return app_jl_side_label(app, app->jl.sides[index - 1].id,
                                     b, 128);
        break;
    case CHOICE_JL_DIRECTION:
        if (index == 0) return "顺时针 (cw)";
        if (index == 1) return "逆时针 (ccw)";
        break;
    case CHOICE_JL_COLOR_MODE:
        if (index == 0) return "自动";
        if (index == 1) return "固定颜色 (fixed)";
        if (index == 2) return "按方向 (direction)";
        break;
    case CHOICE_JL_PRESET:
        if (index >= 0 && index < app->jl.preset_count)
            return app->jl.presets[index].name[0] ? app->jl.presets[index].name
                                                  : app->jl.presets[index].id;
        break;
    case CHOICE_JL_PRESET_DELETE: {
        int pi = jl_user_preset_index(app, index);
        if (pi >= 0)
            return app->jl.presets[pi].name[0] ? app->jl.presets[pi].name
                                              : app->jl.presets[pi].id;
        break;
    }
    default:
        break;
    }
    return b;
}

void app_open_choice(App *app, ChoicePurpose purpose, const char *title)
{
    app->modal = MODAL_CHOICE;
    app->choice_purpose = purpose;
    app->choice_focus = 0;
    if (purpose == CHOICE_THEME) {
        if (theme_allowed_count() > 0) {
            bool auto_ok = theme_auto_choice_available();
            if (auto_ok && app->config.theme_auto) {
                app->choice_focus = 0;
            } else {
                int ai = theme_allowed_index_of(app_theme_preset(app));
                if (ai < 0) ai = 0;
                app->choice_focus = ai + (auto_ok ? 1 : 0);
            }
        } else {
            app->choice_focus = app->config.theme_auto ? 0
                                                       : app->config.theme + 1;
        }
    }
    else if (purpose == CHOICE_LAYOUT) {
        app->choice_focus = 0;
        for (int i = 0; i < theme_layout_count(); i++) {
            if (strcmp(theme_layout_name(i), app->config.layout_name) == 0) {
                app->choice_focus = i + 1;
                break;
            }
        }
    }
    else if (purpose == CHOICE_COLUMNS) {
        int vals[] = {0, 4, 5, 6, 7, 8};
        for (int i = 0; i < 6; i++) if (vals[i] == app->grid_columns) app->choice_focus = i;
    } else if (purpose == CHOICE_SORT) app->choice_focus = app->sort_mode;
    else if (purpose == CHOICE_FILTER) app->choice_focus = app->filter_mode;
    else if (purpose == CHOICE_GAMEPAD_PROFILE) {
        gamepad_profile_refresh_if_stale(1500);
        int cur = gamepad_profile_current_id();
        app->choice_focus = cur >= 0 ? cur : 0;
    } else if (app_choice_index_count(app) >= 0) {
        int cur = app_choice_current_option(app);
        app->choice_focus = cur >= 0 ? cur : 0;
    }
    else if (purpose == CHOICE_LANGUAGE)
        app->choice_focus = app->config.language == 1 ? 1 : 0;
    else if (purpose == CHOICE_TIMEZONE) {
        app->choice_focus = app_timezone_current_option(app);
    }
    else if (purpose == CHOICE_RENDERER) {
        const char *cfg = app->config.renderer;
        if (strstr(cfg, "gles") || strstr(cfg, "GLES"))
            app->choice_focus = 1;
        else if (strstr(cfg, "vulkan") || strstr(cfg, "Vulkan"))
            app->choice_focus = 2;
        else if (strstr(cfg, "software") || strstr(cfg, "Software") ||
                 strcmp(cfg, "sw") == 0 || strcmp(cfg, "sdl") == 0)
            app->choice_focus = 3;
        else app->choice_focus = 0;
    }
    else if (purpose == CHOICE_UI_SCALE) {
        int vals[16];
        int max = app_ui_scale_max(app);
        int n = app_ui_scale_values(vals, 16, max);
        for (int i = 0; i < n; i++)
            if (vals[i] == app->config.ui_scale) app->choice_focus = i;
        if (app->config.ui_scale > max) app->choice_focus = n > 0 ? n - 1 : 0;
    }
    else if (purpose == CHOICE_APP_SCALE) {
        int vals[16];
        int n = app_ui_scale_values(vals, 16, 200);
        app->choice_focus = 0;
        if (app->config.app_scale >= 100) {
            for (int i = 0; i < n; i++)
                if (vals[i] == app->config.app_scale) app->choice_focus = i + 1;
        }
    }
    else if (purpose == CHOICE_APP_SCALE_ITEM) {
        int vals[16];
        int n = app_ui_scale_values(vals, 16, 200);
        app->choice_focus = 0;
        AppEntry *ae = app_edit_entry(app);
        if (ae && ae->scale >= 100) {
            for (int i = 0; i < n; i++)
                if (vals[i] == ae->scale) app->choice_focus = i + 1;
        }
    }
    else if (purpose == CHOICE_ICON_SIZE) {
        app->choice_focus = 0;
        Game *g = app->choice_game_id[0]
                      ? library_find_game(&app->library, app->choice_game_id)
                      : NULL;
        if (g && g->icon_size >= 1 && g->icon_size <= 3)
            app->choice_focus = g->icon_size - 1;
    }
    else if (purpose == CHOICE_APP_ICON_SIZE) {
        app->choice_focus = 0;
        AppEntry *ae = app_edit_entry(app);
        if (ae) {
            if (ae->icon_size >= 1 && ae->icon_size <= 3)
                app->choice_focus = ae->icon_size - 1;
            else {
                /* Auto default: first visible app is 2x2, others 1x1. */
                int fp = -1;
                for (int i = 0; i < app->app_filter_count; i++) {
                    if (app->app_filter[i] == app->app_edit_index) {
                        fp = i;
                        break;
                    }
                }
                app->choice_focus = (fp == 0) ? 1 : 0;
            }
        }
    }
    snprintf(app->modal_title, sizeof(app->modal_title), "%s", title ? title : "");
    app->choice_top = 0;
    ui_build_modal(app);
}

/* Single deterministic recovery after the control-centre layer closes.
 * Rebuild the page from scratch (fresh focus ring) and refresh every glass
 * material, so neither the ring nor the liquid glass can stay missing. */
static void app_restore_after_control(App *app)
{
    /* The page was never hidden or rebuilt while the control centre was up,
     * so the widget that had the ring before opening is normally still
     * alive.  Restore that exact ring; rebuild only when it really vanished
     * (a rebuild here was what made the ring jump to the first item). */
    if (app->control_return_status) {
        int n = app->ui.status_item_count;
        if (n > 0) {
            app->status_on_bar = true;
            app->nav_on_bar = false;
            if (app->control_return_status_focus < 0)
                app->control_return_status_focus = 0;
            if (app->control_return_status_focus >= n)
                app->control_return_status_focus = n - 1;
            app->status_focus = app->control_return_status_focus;
            ui_update_status_focus(app);
            ui_update_nav_focus(app);
        }
        app->control_return_status = false;
    }
    if (app->control_focus_saved) {
        /* The control centre is not a page: closing it must not move the
         * page focus.  A stray rebuild used to flip desk_on_side and park the
         * ring on the first sidebar entry; restore the exact pre-open state
         * so the home builder re-rings the same card/section. */
        app->desk_on_side = app->control_prev_desk_on_side;
        app->menu_bar_focus = app->control_prev_menu_bar;
        app->home_section = app->control_prev_home_section;
        app->home_focus = app->control_prev_home_focus;
        app->control_focus_saved = false;
    }
    app->control_closed_at = lv_tick_get();
    app->modal = MODAL_NONE;
    app->modal_closing = false;
    app->control_closing = false;
    /* The hidden in-app control panel is only a state model; if it is left
     * alive, ui_tick keeps treating the page as "modal owns focus" and hides
     * the page ring forever.  Destroy it before restoring the ring. */
    ui_close_modal_visual(app);
    ui_page_restore_live();
    ui_glass_snapshot_clear();
    ui_focus_rearm(app);
    ui_glassify_pending();
    backdrop_rebake_all();
    backdrop_reposition_all();
    backend_request_full_redraw(&app->backend);
}

static void app_finish_control_app_overlay(App *app)
{
    if (!app || !app->control_app_overlay_active) return;
    bool paused = app->control_overlay_paused;
    bool stopped = app->control_overlay_stopped;
    int stop_target = app->control_overlay_stop_target;
    app->control_app_overlay_active = false;
    app->control_overlay_paused = false;
    app->control_overlay_stopped = false;
    app->control_overlay_stop_target = 0;

    app_control_overlay_hide();
    if (app->modal == MODAL_CONTROL || app->modal == MODAL_NONE)
        app_restore_after_control(app);
    if (stopped && stop_target != 0)
        kill((pid_t)stop_target, SIGCONT);

    apps_runtime_read(&app->runtime);
    bool still_app = strcmp(app->runtime.foreground, "app") == 0 ||
                     strcmp(app->runtime.foreground, "music") == 0;
    if (paused && still_app)
        app_set_ui_suspended_ex(app, true, false);
    else if (paused) {
        /* The app disappeared while the panel was open: stay on Taiji. */
        ui_page_restore_live();
        ui_focus_rearm(app);
        ui_glassify_pending();
        backdrop_rebake_all();
        backdrop_reposition_all();
        backend_request_full_redraw(&app->backend);
    }
}

void app_close_modal(App *app)
{
    taiji_debug_log("close_modal enter modal=%d closing=%d ui_modal=%p",
                    (int)app->modal, app->modal_closing,
                    (void *)app->ui.modal);
    if (app->modal == MODAL_NONE || app->modal_closing) return;
    app->menu_game_id[0] = '\0';
    app->choice_game_id[0] = '\0';
    /* A physical B can be delivered as more than one logical cancel (pad and
     * key paths).  Swallow the duplicate so the page underneath does not
     * interpret it as its own Back and jump from the app library to Home. */
    g_modal_cancel_guard_ms = lv_tick_get();
    if (app->modal == MODAL_CONTROL) {
        app_control_overlay_hide();
        if (app->control_app_overlay_active) {
            /* Keep the app paused/overlay mode alive until the next loop;
             * a follow-up modal (e.g. the power menu opened from the control
             * centre) can then take over without resuming the app first. */
            app->control_return_status = false;
            if (app->control_focus_saved) {
                app->desk_on_side = app->control_prev_desk_on_side;
                app->menu_bar_focus = app->control_prev_menu_bar;
                app->home_section = app->control_prev_home_section;
                app->home_focus = app->control_prev_home_focus;
                app->control_focus_saved = false;
            }
            app->control_closed_at = lv_tick_get();
            app->modal = MODAL_NONE;
            app->modal_closing = false;
            app->control_closing = false;
            return;
        }
        app_restore_after_control(app);
        return;
    }
    /* Keep the page snapshot alive through the fade; it is released when the
     * modal fully closes. */
    external_osk_hide(app);
    app->menu_info = false;
    if (app->screen == SCREEN_APPS) {
        app->app_badge = false;
        ui_update_app_badge(app);
    }
    if (app->modal == MODAL_CONTROL && !app->control_closing) {
        if (app->control_return_status) {
            int n = app->ui.status_item_count;
            if (n > 0) {
                app->status_on_bar = true;
                app->nav_on_bar = false;
                if (app->control_return_status_focus < 0)
                    app->control_return_status_focus = 0;
                if (app->control_return_status_focus >= n)
                    app->control_return_status_focus = n - 1;
                app->status_focus = app->control_return_status_focus;
                ui_update_status_focus(app);
                ui_update_nav_focus(app);
            }
            app->control_return_status = false;
        }
        app->control_closing = true;
        app->modal_closing = true;
        ui_set_input_active(false);
        ui_fade_out_modal(app);
        return;
    }
    app->core_pending_game_id[0] = '\0';
    app->core_picker_launch = false;
    app->modal_closing = true;
    ui_set_input_active(false);
    ui_fade_out_modal(app);
}

static void armdeck_size_text(long long bytes, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    if (bytes <= 0) {
        snprintf(out, out_size, "%s", "-");
    } else if (bytes >= 1073741824LL) {
        snprintf(out, out_size, "%.1f GiB", (double)bytes / 1073741824.0);
    } else if (bytes >= 1048576LL) {
        snprintf(out, out_size, "%.1f MiB", (double)bytes / 1048576.0);
    } else if (bytes >= 1024LL) {
        snprintf(out, out_size, "%.1f KiB", (double)bytes / 1024.0);
    } else {
        snprintf(out, out_size, "%lld B", bytes);
    }
}

static void armdeck_status_text(App *app, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!app) return;
    const char *state = app->armdeck_update_status_state;
    const char *msg = app->armdeck_update_status_message;
    const char *err = app->armdeck_update_status_error;
    int prog = app->armdeck_update_status_progress;
    if (state[0] && strcmp(state, "error") == 0) {
        snprintf(out, out_size, "%s", err[0] ? err : (msg[0] ? msg : "更新失败"));
        return;
    }
    if (msg[0]) {
        char mbuf[320];
        const char *shown = msg;
        /* Backend multipart messages are "正在下载更新包（分卷 i/n）".
         * Translate the whole phrase in English with paired parentheses
         * instead of using a global full-width-paren substitution. */
        if (i18n_language() == 1 && strncmp(msg, "正在下载更新包（分卷 ", 
                                            strlen("正在下载更新包（分卷 ")) == 0) {
            const char *num = msg + strlen("正在下载更新包（分卷 ");
            const char *close = strstr(num, "）");
            if (close && close > num) {
                snprintf(mbuf, sizeof(mbuf),
                         "Downloading update package (part %.*s)%s",
                         (int)(close - num), num, close + strlen("）"));
                shown = mbuf;
            }
        }
        if (prog > 0 && prog < 100)
            snprintf(out, out_size, "%s %d%%", shown, prog);
        else
            snprintf(out, out_size, "%s", shown);
        return;
    }
    if (strcmp(state, "downloading") == 0)
        snprintf(out, out_size, "正在下载更新包 %d%%", prog);
    else if (strcmp(state, "verifying") == 0)
        snprintf(out, out_size, "正在校验更新包 %d%%", prog);
    else if (strcmp(state, "staging") == 0)
        snprintf(out, out_size, "正在写入更新 %d%%", prog);
    else if (strcmp(state, "staged") == 0)
        snprintf(out, out_size, "已暂存，等待重启");
    else if (strcmp(state, "checking") == 0)
        snprintf(out, out_size, "正在检查更新...");
    else if (strcmp(state, "update_pending") == 0)
        snprintf(out, out_size, "待恢复更新");
    else if (strcmp(state, "idle") == 0)
        snprintf(out, out_size, "空闲");
    else if (state[0])
        snprintf(out, out_size, "%s", state);
}

void app_armdeck_update_prompt_candidate(App *app, int index)
{
    if (!app || index < 0 || index >= app->armdeck_update_count) return;
    ArmdeckUpdateCandidate *c = &app->armdeck_updates[index];
    if (c->up_to_date) {
        ui_toast(app, "已是最新版本");
        return;
    }
    if (!c->valid || c->disabled) {
        char msg[512];
        snprintf(msg, sizeof(msg), "%s：%s",
                 c->online ? "在线更新不可用" : "离线更新包无效",
                 c->error[0] ? c->error : "未知错误");
        ui_toast(app, msg);
        return;
    }
    char fname[256];
    armdeck_candidate_filename(c, fname, sizeof(fname));
    const char *target = c->online ? fname : c->path;
    if (!target[0]) {
        ui_toast(app, c->online ? "更新包文件名为空" : "离线更新路径为空");
        return;
    }
    snprintf(app->armdeck_update_pending_path,
             sizeof(app->armdeck_update_pending_path), "%s", target);
    snprintf(app->armdeck_update_pending_mode,
             sizeof(app->armdeck_update_pending_mode), "%s", c->mode);
    snprintf(app->armdeck_update_pending_version,
             sizeof(app->armdeck_update_pending_version), "%s", c->version);
    app->armdeck_update_pending_online = c->online;
    char body[1800];
    const char *mode_lbl = armdeck_update_mode_label(c->mode);
    const char *ver = c->version[0] ? c->version : "-";
    char sz[32];
    armdeck_size_text(c->size, sz, sizeof(sz));
    const char *notes = c->notes[0] ? c->notes : "-";
    char partbuf[64] = "";
    if (c->multipart || c->parts > 1)
        snprintf(partbuf, sizeof(partbuf), "分卷：%d 卷\n",
                 c->parts > 0 ? c->parts : 0);
    if (c->online && strcmp(c->mode, "image") == 0) {
        snprintf(body, sizeof(body),
                 "整卡镜像（仅下载）\n文件名：%s\n版本：%s\n大小：%s\n%s"
                 "说明：%s\n\n"
                 "仅下载镜像，不会自动写入/清空设备。\n"
                 "下载完成后请通过 USB/电脑写卡工具写入整卡镜像，太极不会重启设备。",
                 fname[0] ? fname : "-", ver, sz, partbuf, notes);
    } else if (c->online && strcmp(c->mode, "armdecksys") == 0) {
        snprintf(body, sizeof(body),
                 "增量更新（armdecksys）\n文件名：%s\n版本：%s\n大小：%s\n%s"
                 "说明：%s\n\n"
                 "将下载、校验并暂存系统更新，重启后进入 Recovery 自动完成 A/B 写入与切槽。",
                 fname[0] ? fname : "-", ver, sz, partbuf, notes);
    } else if (c->online && strcmp(c->mode, "esp") == 0) {
        snprintf(body, sizeof(body),
                 "Boot 组件更新（esp）\n文件名：%s\n版本：%s\n大小：%s\n%s"
                 "说明：%s\n\n"
                 "将下载、校验并更新 ESP 分区中的启动文件，重启后生效。",
                 fname[0] ? fname : "-", ver, sz, partbuf, notes);
    } else if (c->online) {
        snprintf(body, sizeof(body),
                 "在线更新\n模式：%s\n文件名：%s\n版本：%s\n大小：%s\n%s"
                 "说明：%s\n\n确认下载并安装此在线更新？",
                 mode_lbl, fname[0] ? fname : "-", ver, sz, partbuf, notes);
    } else if (strcmp(c->mode, "armdecksys") == 0) {
        snprintf(body, sizeof(body),
                 "离线更新包\n路径：%s\n模式：%s\n版本：%s\n\n"
                 "将暂存系统离线更新，重启后进入 Recovery 自动完成 A/B 写入与切槽。",
                 target, mode_lbl, ver);
    } else if (strcmp(c->mode, "esp") == 0) {
        snprintf(body, sizeof(body),
                 "离线更新包\n路径：%s\n模式：%s\n版本：%s\n\n将更新 ESP 分区中的启动文件。",
                 target, mode_lbl, ver);
    } else if (strcmp(c->mode, "image") == 0) {
        snprintf(body, sizeof(body),
                 "离线整卡镜像\n路径：%s\n模式：%s\n版本：%s\n大小：%s\n\n"
                 "将交由 armdeck-update 校验处理；若为仅下载模式，只保存镜像、"
                 "不会自动写入/清空设备；若需要 Recovery 写入，将在完成后提示。",
                 target, mode_lbl, ver, sz);
    } else {
        snprintf(body, sizeof(body),
                 "离线更新包\n路径：%s\n模式：%s\n版本：%s\n\n确认安装此离线更新？",
                 target, mode_lbl, ver);
    }
    char tbody[1900];
    const char *tb = tr(body);
    snprintf(tbody, sizeof(tbody), "%s", tb ? tb : body);
    const char *title = tr(c->online
        ? (strcmp(c->mode, "image") == 0 ? "下载整卡镜像（仅下载）？"
                                         : "安装 ArmDeck 在线更新？")
        : (strcmp(c->mode, "image") == 0 ? "处理整卡镜像（仅下载）？"
                                         : "安装 ArmDeck 离线更新？"));
    app_open_confirm(app, CONFIRM_ARMDECK_UPDATE_INSTALL, 0, title, tbody);
}

/* ── Joystick light: shared UI row / helper definitions ───────────────── */
enum {
    JL_ROW_TOGGLE = 0,
    JL_ROW_STATUS,
    JL_ROW_REFRESH,
    JL_ROW_SCOPE,
    JL_ROW_STATIC_COLOR,
    JL_ROW_BRIGHTNESS,
    JL_ROW_EFFECT,
    JL_ROW_SIDE,
    JL_ROW_PARAM_BASE = 100,
    JL_ROW_APPLY_EFFECT = 200,
    JL_ROW_PREVIEW_EFFECT,
    JL_ROW_PRESET_LIST,
    JL_ROW_PRESET_SAVE,
    JL_ROW_PRESET_DELETE,
    JL_ROW_RESET,
    JL_ROW_IDENTIFY,
    JL_ROW_VALIDATE
};

static void jl_ui_refresh(App *app)
{
    if (!app) return;
    if (app->modal == MODAL_CONTROL) ui_refresh_control_modal(app);
    else if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        app_rebuild(app);
    else if (app->screen == SCREEN_SETTINGS)
        ui_update_settings(app);
}

static void jl_feedback(App *app, bool ok, const char *ok_msg)
{
    if (!app) return;
    if (ok) {
        if (ok_msg && *ok_msg) ui_toast(app, ok_msg);
    } else {
        ui_toast(app, app->jl.error[0] ? app->jl.error : "摇杆灯操作失败");
    }
    jl_ui_refresh(app);
}

static void jl_open_param_text(App *app, int param)
{
    if (!app) return;
    char val[128] = "";
    char title[64] = "";
    char hint[192] = "";
    if (param >= JL_TEXT_COLOR_STATIC) {
        int target = param - JL_TEXT_COLOR_STATIC;
        if (target == 2) {
            snprintf(title, sizeof(title), "自定义辅色");
            snprintf(val, sizeof(val), "%s", app->config.jl_color2);
        } else if (target == 1) {
            snprintf(title, sizeof(title), "自定义主色");
            snprintf(val, sizeof(val), "%s", app->config.jl_color);
        } else {
            snprintf(title, sizeof(title), "自定义静态颜色");
            snprintf(val, sizeof(val), "%s", app->config.jl_color);
        }
        snprintf(hint, sizeof(hint),
                 "支持 #RRGGBB、RRGGBB、r,g,b 或颜色名（red/cyan/white 等）");
    } else {
        snprintf(title, sizeof(title), "%s", jl_param_label(param));
        switch (param) {
        case JL_PARAM_SPEED:
            snprintf(val, sizeof(val), "%.3g", app->config.jl_speed);
            snprintf(hint, sizeof(hint), "速度（周期/秒），范围 0..20");
            break;
        case JL_PARAM_FPS:
            snprintf(val, sizeof(val), "%d", app->config.jl_fps);
            snprintf(hint, sizeof(hint), "刷新率，范围 1..100");
            break;
        case JL_PARAM_TAIL:
            snprintf(val, sizeof(val), "%.3g", app->config.jl_tail);
            snprintf(hint, sizeof(hint), "拖尾长度（zone 数），范围 0..20");
            break;
        case JL_PARAM_MIN_BRIGHTNESS:
            snprintf(val, sizeof(val), "%d", app->config.jl_min_brightness);
            snprintf(hint, sizeof(hint), "最低亮度百分比，范围 0..100");
            break;
        case JL_PARAM_BREATH_SPEED:
            snprintf(val, sizeof(val), "%.3g", app->config.jl_breath_speed);
            snprintf(hint, sizeof(hint), "呼吸速度（周期/秒），范围 0..20");
            break;
        case JL_PARAM_TEMP_MIN:
            snprintf(val, sizeof(val), "%.3g", app->config.jl_temp_min);
            snprintf(hint, sizeof(hint), "低温阈值（℃），需小于高温阈值");
            break;
        case JL_PARAM_TEMP_MAX:
            snprintf(val, sizeof(val), "%.3g", app->config.jl_temp_max);
            snprintf(hint, sizeof(hint), "高温阈值（℃），需大于低温阈值");
            break;
        case JL_PARAM_MIN_VALUE:
            snprintf(val, sizeof(val), "%.4g", app->config.jl_min_value);
            snprintf(hint, sizeof(hint), "风扇转速下限（RPM）");
            break;
        case JL_PARAM_MAX_VALUE:
            snprintf(val, sizeof(val), "%.4g", app->config.jl_max_value);
            snprintf(hint, sizeof(hint), "风扇转速上限（RPM）");
            break;
        case JL_PARAM_PULSE_MS:
            snprintf(val, sizeof(val), "%d", app->config.jl_pulse_ms);
            snprintf(hint, sizeof(hint), "按键触发后的衰减时间（毫秒）");
            break;
        case JL_PARAM_PROGRESS:
            snprintf(val, sizeof(val), "%d", app->config.jl_progress);
            snprintf(hint, sizeof(hint), "进度条填充百分比，范围 0..100");
            break;
        case JL_PARAM_SPREAD:
            snprintf(val, sizeof(val), "%.3g", app->config.jl_spread);
            snprintf(hint, sizeof(hint), "相邻 zone 渐变宽度，0 = 只亮最近 zone");
            break;
        default:
            break;
        }
    }
    app_open_text(app, TEXT_JOYSTICK_PARAM, param, title, val, hint);
}

static int jl_collect_rows(App *app, int *rows, int cap)
{
    int n = 0;
#define JL_ADD(v) do { if (rows && n < cap) rows[n] = (v); n++; } while (0)
    JL_ADD(JL_ROW_TOGGLE);
    JL_ADD(JL_ROW_STATUS);
    JL_ADD(JL_ROW_REFRESH);
    if (!app || !app->jl.supported) {
        JL_ADD(JL_ROW_VALIDATE);
        return n;
    }
    JL_ADD(JL_ROW_SCOPE);
    JL_ADD(JL_ROW_STATIC_COLOR);
    JL_ADD(JL_ROW_BRIGHTNESS);
    JL_ADD(JL_ROW_EFFECT);
    JL_ADD(JL_ROW_SIDE);
    const JlEffectInfo *effect = jl_effect_info(app->config.jl_effect);
    if (!effect) effect = jl_effect_info("rainbow");
    if (effect) {
        for (int p = 0; p < JL_PARAM_COUNT; p++)
            if (effect->params & JL_PBIT(p))
                JL_ADD(JL_ROW_PARAM_BASE + p);
    }
    JL_ADD(JL_ROW_APPLY_EFFECT);
    JL_ADD(JL_ROW_PREVIEW_EFFECT);
    JL_ADD(JL_ROW_PRESET_LIST);
    JL_ADD(JL_ROW_PRESET_SAVE);
    JL_ADD(JL_ROW_PRESET_DELETE);
    JL_ADD(JL_ROW_RESET);
    JL_ADD(JL_ROW_IDENTIFY);
    JL_ADD(JL_ROW_VALIDATE);
#undef JL_ADD
    if (rows && n > cap) n = cap;
    return n;
}

static int jl_row_id(App *app, int row)
{
    int rows[64];
    int n = jl_collect_rows(app, rows, 64);
    if (row < 0 || row >= n) return -1;
    return rows[row];
}

static const char *jl_row_group(int id)
{
    if (id == JL_ROW_TOGGLE || id == JL_ROW_STATUS || id == JL_ROW_REFRESH)
        return "开关与状态";
    if (id == JL_ROW_SCOPE || id == JL_ROW_STATIC_COLOR ||
        id == JL_ROW_BRIGHTNESS)
        return "静态颜色";
    if (id == JL_ROW_EFFECT || id == JL_ROW_SIDE ||
        (id >= JL_ROW_PARAM_BASE && id < JL_ROW_PARAM_BASE + JL_PARAM_COUNT) ||
        id == JL_ROW_APPLY_EFFECT || id == JL_ROW_PREVIEW_EFFECT)
        return "灯效";
    if (id == JL_ROW_PRESET_LIST || id == JL_ROW_PRESET_SAVE ||
        id == JL_ROW_PRESET_DELETE)
        return "预设";
    if (id == JL_ROW_RESET) return "重置";
    if (id == JL_ROW_IDENTIFY || id == JL_ROW_VALIDATE) return "高级与调试";
    return "";
}

/* Shared action executor used by Settings third-level menus and modal choice
 * lists alike. */
static void app_apply_choice_action(App *app, int purpose, int value)
{
    if (purpose == CHOICE_WIFI_NETWORK) {
        app_control_connect(app, value);
    } else if (purpose == CHOICE_BT_DEVICE) {
        app_control_connect_bluetooth(app, value);
    } else if (purpose == CHOICE_CPU_MODE) {
        int mode = perf_mode_at(&app->perf, value);
        if (mode != PERF_MODE_NONE) app_control_set_perf(app, mode);
    } else if (purpose == CHOICE_GPU_MODE) {
        int mode = gpu_mode_at(&app->gpu, value);
        if (mode != GPU_MODE_NONE) app_control_set_gpu(app, mode);
    } else if (purpose == CHOICE_CPU_FREQ) {
        char err[160] = {0};
        int ci = app->choice_aux;
        const PerfCluster *c = perf_cluster_at(&app->perf, ci);
        if (value <= 0) {
            perf_restore_cluster_max(&app->perf, ci, err, sizeof(err));
        } else if (c && value - 1 < c->freq_count) {
            perf_set_cluster_max(&app->perf, ci, c->freqs[value - 1],
                                 err, sizeof(err));
        }
        if (err[0]) ui_toast(app, err);
        if (app->config.freq_persist) app_save_tuning_config(app);
        app_control_refresh(app);
    } else if (purpose == CHOICE_GPU_FREQ) {
        char err[160] = {0};
        if (value <= 0)
            gpu_restore_max_freq(&app->gpu, err, sizeof(err));
        else
            gpu_set_max_freq(&app->gpu, value - 1, err, sizeof(err));
        if (err[0]) ui_toast(app, err);
        if (app->config.freq_persist) app_save_tuning_config(app);
        app_control_refresh(app);
    } else if (purpose == CHOICE_AUDIO_SINK) {
        if (value >= 0 && value < app->audio.sink_count) {
            audio_set_default_sink(app->audio.sinks[value].id);
            audio_graph_poll(&app->audio);
            app_control_refresh(app);
        }
    } else if (purpose == CHOICE_AUDIO_SOURCE) {
        if (value >= 0 && value < app->audio.source_count) {
            audio_set_default_sink(app->audio.sources[value].id);
            audio_graph_poll(&app->audio);
            app_control_refresh(app);
        }
    } else if (purpose == CHOICE_SCX) {
        int sched = 0, mode = 0;
        scx_flat_map(value, &sched, &mode);
        if (scx_apply_choice(app, sched, mode)) {
            ui_toast(app, "正在切换 CPU 调度器…");
            app_control_refresh(app);
        } else {
            ui_toast(app, app->scx.error[0] ? app->scx.error
                                            : "无法切换 CPU 调度器");
        }
    } else if (purpose == CHOICE_GAMEPAD_PROFILE) {
        if (gamepad_profile_switching()) {
            ui_toast(app, "手柄预设正在切换中…");
        } else if (gamepad_profile_begin_switch(value)) {
            audio_play(SND_NAV_STRONG);
            ui_toast(app, "正在切换手柄预设…");
        } else {
            ui_toast(app, "无法启动 armdeck-gamepad-profile");
        }
        app_control_refresh(app);
    } else if (purpose == CHOICE_AUTO_SCREEN_OFF) {
        if (value >= 0 && value < AUTO_OFF_OPTION_COUNT) {
            app->config.auto_screen_off_sec = k_auto_off_secs[value];
            app_save_settings(app);
            app_auto_off_note_activity(app);
            ui_update_settings(app);
        }
    } else if (purpose == CHOICE_ARMDECK_UPDATES) {
        app_armdeck_update_prompt_candidate(app, value);
    } else if (purpose == CHOICE_UPDATE_CENTER) {
        if (value == 0) {
            if (app_update_available_count(app) > 0)
                app_update_install_prompt(app);
            else
                app_update_check_start(app);
        } else if (value == 1 && app_armdeck_update_available()) {
            int valid_count = app_armdeck_valid_update_count(app);
            bool has_rows = false;
            for (int i = 0; i < app->armdeck_update_count; i++)
                if (app->armdeck_updates[i].up_to_date ||
                    (app->armdeck_updates[i].valid && !app->armdeck_updates[i].disabled))
                    has_rows = true;
            if (valid_count > 0) {
                if (valid_count == 1 && !has_rows) {
                    int vi = update_first_valid_armdeck(app);
                    if (vi >= 0)
                        app_armdeck_update_prompt_candidate(app, vi);
                } else if (valid_count == 1) {
                    int vi = update_first_valid_armdeck(app);
                    /* Keep the category list when other rows (e.g. up-to-date
                     * candidates) exist; otherwise go straight to confirm. */
                    int active_rows = 0;
                    for (int i = 0; i < app->armdeck_update_count; i++) {
                        ArmdeckUpdateCandidate *c = &app->armdeck_updates[i];
                        if (c->valid && !c->disabled && !c->up_to_date) active_rows++;
                        else if (c->up_to_date) active_rows++;
                    }
                    if (active_rows <= 1 && vi >= 0)
                        app_armdeck_update_prompt_candidate(app, vi);
                    else
                        app_settings_open_submenu(app, CHOICE_ARMDECK_UPDATES,
                                                  "选择在线更新", 0);
                } else {
                    app_settings_open_submenu(app, CHOICE_ARMDECK_UPDATES,
                                              "选择更新包", 0);
                }
            } else if (has_rows) {
                app_settings_open_submenu(app, CHOICE_ARMDECK_UPDATES,
                                          "选择在线更新", 0);
            } else {
                app_armdeck_update_scan_start(app, "online");
            }
        } else if (value == 2 && app_armdeck_update_available()) {
            int vi = update_first_valid_armdeck(app);
            if (update_custom_scan_path(app)[0] && vi >= 0)
                app_armdeck_update_prompt_candidate(app, vi);
            else
                app_open_armdeck_update_picker(app);
        } else if (value == 3 && app_armdeck_update_available()) {
            app_open_armdeck_update_picker(app);
        }
    } else if (purpose == CHOICE_JL_SCOPE) {
        char side[32], zone[32];
        if (!jl_scope_at(app, value, side, sizeof(side), zone, sizeof(zone)))
            return;
        snprintf(app->config.jl_scope_side, sizeof(app->config.jl_scope_side), "%s", side);
        snprintf(app->config.jl_scope_zone, sizeof(app->config.jl_scope_zone), "%s", zone);
        config_save(&app->config);
        if (app->jl.supported && strcmp(app->config.jl_mode, "effect") != 0) {
            bool ok = app_jl_apply_static(app, true);
            jl_feedback(app, ok, "应用范围已切换");
        } else {
            jl_ui_refresh(app);
        }
    } else if (purpose == CHOICE_JL_COLOR) {
        int target = app->choice_aux;
        int n = jl_palette_count();
        if (value >= 0 && value < n) {
            const char *color = jl_color_palette(NULL)[value];
            bool ok = app_jl_set_color(app, target, color);
            if (ok) {
                if (target == 1 && strcmp(app->config.jl_mode, "effect") == 0) {
                    /* effect color is applied explicitly with 应用并保存灯效 */
                    snprintf(app->config.jl_effect, sizeof(app->config.jl_effect), "%s",
                             app->config.jl_effect[0] ? app->config.jl_effect : "rainbow");
                    config_save(&app->config);
                }
                jl_feedback(app, true,
                            target == 0 ? "静态颜色已更新" : "颜色已选择");
            } else {
                jl_feedback(app, false, NULL);
            }
        } else if (value == n) {
            int arg = target == 2 ? JL_TEXT_COLOR_SECONDARY
                      : (target == 1 ? JL_TEXT_COLOR_PRIMARY : JL_TEXT_COLOR_STATIC);
            jl_open_param_text(app, arg);
        }
    } else if (purpose == CHOICE_JL_EFFECT) {
        int n = 0;
        const JlEffectInfo *list = jl_effect_list(&n);
        if (value >= 0 && value < n) {
            app_jl_set_effect_selection(app, list[value].name);
            jl_ui_refresh(app);
        }
    } else if (purpose == CHOICE_JL_SIDE) {
        char side[32];
        if (value == 0) snprintf(side, sizeof(side), "both");
        else if (value > 0 && value <= app->jl.side_count)
            snprintf(side, sizeof(side), "%s", app->jl.sides[value - 1].id);
        else return;
        snprintf(app->config.jl_side, sizeof(app->config.jl_side), "%s", side);
        config_save(&app->config);
        if (app->jl.supported && strcmp(app->config.jl_mode, "effect") == 0) {
            bool ok = app_jl_apply_effect(app);
            jl_feedback(app, ok, "输出侧已更新");
        } else {
            jl_ui_refresh(app);
        }
    } else if (purpose == CHOICE_JL_DIRECTION) {
        snprintf(app->config.jl_direction, sizeof(app->config.jl_direction), "%s",
                 value == 1 ? "ccw" : "cw");
        config_save(&app->config);
        jl_ui_refresh(app);
    } else if (purpose == CHOICE_JL_COLOR_MODE) {
        const char *cm = value == 1 ? "fixed" : (value == 2 ? "direction" : "auto");
        snprintf(app->config.jl_color_mode, sizeof(app->config.jl_color_mode), "%s", cm);
        config_save(&app->config);
        jl_ui_refresh(app);
    } else if (purpose == CHOICE_JL_PRESET) {
        if (value >= 0 && value < app->jl.preset_count) {
            char id[64];
            snprintf(id, sizeof(id), "%s", app->jl.presets[value].id);
            bool ok = app_jl_preset_apply(app, id);
            jl_feedback(app, ok, "预设已应用");
        }
    } else if (purpose == CHOICE_JL_PRESET_DELETE) {
        int pi = jl_user_preset_index(app, value);
        if (pi >= 0) {
            char id[64];
            snprintf(id, sizeof(id), "%s", app->jl.presets[pi].id);
            bool ok = app_jl_preset_delete(app, id);
            jl_feedback(app, ok, "预设已删除");
        }
    }
}

/* Settings third-level menu helpers.  The focused list is backed by the same
 * dynamic choice model as the modal lists, but rendered inline in Settings. */
static int app_settings_submenu_ctx_count(App *app)
{
    if (!app || app->settings_submenu < 0) return -1;
    int saved_p = app->choice_purpose;
    int saved_a = app->choice_aux;
    app->choice_purpose = app->settings_submenu;
    app->choice_aux = app->settings_submenu_aux;
    int n = app_choice_index_count(app);
    app->choice_purpose = saved_p;
    app->choice_aux = saved_a;
    return n;
}

int app_settings_submenu_count(App *app)
{
    return app_settings_submenu_ctx_count(app);
}

const char *app_settings_submenu_option_label(App *app, int index)
{
    if (!app || app->settings_submenu < 0) return "";
    int saved_p = app->choice_purpose;
    int saved_a = app->choice_aux;
    app->choice_purpose = app->settings_submenu;
    app->choice_aux = app->settings_submenu_aux;
    const char *label = app_choice_option_label(app, index);
    app->choice_purpose = saved_p;
    app->choice_aux = saved_a;
    return label;
}

static int app_settings_submenu_current(App *app)
{
    if (!app || app->settings_submenu < 0) return -1;
    int saved_p = app->choice_purpose;
    int saved_a = app->choice_aux;
    app->choice_purpose = app->settings_submenu;
    app->choice_aux = app->settings_submenu_aux;
    int cur = app_choice_current_option(app);
    app->choice_purpose = saved_p;
    app->choice_aux = saved_a;
    return cur;
}

void app_settings_open_submenu(App *app, int purpose, const char *title,
                               int aux)
{
    if (!app) return;
    if (purpose == CHOICE_GAMEPAD_PROFILE) gamepad_profile_refresh_if_stale(1500);
    app->choice_purpose = purpose;
    app->choice_aux = aux;
    snprintf(app->settings_submenu_title,
             sizeof(app->settings_submenu_title), "%s", title ? title : "选择");
    app->settings_submenu = purpose;
    app->settings_submenu_aux = aux;
    int n = app_settings_submenu_ctx_count(app);
    int cur = app_settings_submenu_current(app);
    if (cur < 0) cur = 0;
    if (n > 0 && cur >= n) cur = n - 1;
    app->settings_submenu_focus = cur;
    app->settings_on_rail = false;
    app->settings_adjust_row = -1;
    app_rebuild(app);
}

void app_settings_submenu_click(App *app, int index)
{
    if (!app || app->settings_submenu < 0) return;
    int purpose = app->settings_submenu;
    int aux = app->settings_submenu_aux;
    int n = app_settings_submenu_ctx_count(app);
    if (index < 0 || index >= n) return;
    app->settings_submenu_focus = index;
    /* Update center actions open a modal/picker or start a task; keep the
     * update center as the page underneath so cancel/finish returns there. */
    if (purpose != CHOICE_UPDATE_CENTER) {
        app->settings_submenu = -1;
        app->settings_submenu_aux = 0;
    }
    app->settings_on_rail = false;
    app->settings_adjust_row = -1;
    int saved_p = app->choice_purpose;
    int saved_a = app->choice_aux;
    app->choice_purpose = purpose;
    app->choice_aux = aux;
    app_rebuild(app);
    app_apply_choice_action(app, purpose, index);
    app->choice_purpose = saved_p;
    app->choice_aux = saved_a;
}

void app_settings_submenu_back(App *app)
{
    if (!app || app->settings_submenu < 0) return;
    app->settings_submenu = -1;
    app->settings_submenu_aux = 0;
    app->settings_on_rail = false;
    app->settings_adjust_row = -1;
    app_rebuild(app);
    audio_play(SND_BACK);
}

size_t app_armdeck_update_submenu_note(App *app, int index, char *out,
                                      size_t out_size)
{
    if (!out || out_size == 0) return 0;
    out[0] = '\0';
    if (!app || index < 0 || index >= app->armdeck_update_count) return 0;
    const ArmdeckUpdateCandidate *c = &app->armdeck_updates[index];
    if (c->up_to_date) {
        snprintf(out, out_size, "%s", tr("已是最新版本"));
        return strlen(out);
    }
    if (!c->valid || c->disabled) {
        const char *msg = c->error[0] ? c->error : tr("无效");
        snprintf(out, out_size, "%s", msg);
        return strlen(out);
    }
    char fname[256], sz[32];
    armdeck_candidate_filename(c, fname, sizeof(fname));
    armdeck_size_text(c->size, sz, sizeof(sz));
    char parts[48] = "";
    if (c->multipart || c->parts > 1)
        snprintf(parts, sizeof(parts), " · %d 卷",
                 c->parts > 0 ? c->parts : 0);
    if (c->online && (strcmp(c->mode, "image") == 0 || c->download_only)) {
        snprintf(out, out_size, "仅下载镜像 · %s · %s%s",
                 fname[0] ? fname : "-", sz, parts);
    } else if (c->online) {
        snprintf(out, out_size, "%s · %s%s",
                 fname[0] ? fname : "-", sz, parts);
    } else {
        snprintf(out, out_size, "%s · %s%s",
                 fname[0] ? fname : c->path, sz, parts);
    }
    return strlen(out);
}

const char *app_settings_submenu_note(App *app, int index)
{
    if (!app || app->settings_submenu < 0) return "";
    if (app->settings_submenu == CHOICE_ARMDECK_UPDATES) {
        static char notes[ARMDECK_UPDATE_MAX_CANDIDATES][1024];
        if (index < 0 || index >= ARMDECK_UPDATE_MAX_CANDIDATES) return "";
        notes[index][0] = '\0';
        app_armdeck_update_submenu_note(app, index, notes[index],
                                        sizeof(notes[index]));
        return tr(notes[index]);
    }
    if (app->settings_submenu == CHOICE_UPDATE_CENTER) {
        static char notes[4][256];
        if (index < 0 || index >= 4) return "";
        char title[128];
        notes[index][0] = '\0';
        update_center_option(app, index, title, sizeof(title),
                             notes[index], sizeof(notes[index]));
        return notes[index];
    }
    if (app->settings_submenu == CHOICE_JL_SCOPE) {
        if (index == jl_scope_current(app)) return "当前";
        return "";
    }
    if (app->settings_submenu == CHOICE_JL_COLOR) {
        int target = app->settings_submenu_aux;
        if (index == jl_color_current(app, target)) return "当前";
        return "";
    }
    if (app->settings_submenu == CHOICE_JL_EFFECT) {
        int n = 0;
        const JlEffectInfo *list = jl_effect_list(&n);
        if (index >= 0 && index < n && strcmp(list[index].name, app->config.jl_effect) == 0)
            return "当前";
        if (index >= 0 && index < n) return list[index].group;
        return "";
    }
    if (app->settings_submenu == CHOICE_JL_SIDE) {
        if (index == jl_side_current(app)) return "当前";
        return "";
    }
    if (app->settings_submenu == CHOICE_JL_DIRECTION) {
        if ((index == 1) == (strcmp(app->config.jl_direction, "ccw") == 0)) return "当前";
        return "";
    }
    if (app->settings_submenu == CHOICE_JL_COLOR_MODE) {
        if (index == app_choice_current_option(app)) return "当前";
        return "";
    }
    if (app->settings_submenu == CHOICE_JL_PRESET ||
        app->settings_submenu == CHOICE_JL_PRESET_DELETE) {
        if (index < 0 || index >= app->jl.preset_count) return "";
        static char pnotes[2][32];
        snprintf(pnotes[0], sizeof(pnotes[0]), "%s",
                 app->jl.presets[index].user ? "用户" : "内置");
        if (app->settings_submenu == CHOICE_JL_PRESET &&
            (*app->jl.presets[index].effect_name &&
             strcmp(app->jl.presets[index].effect_name, app->config.jl_effect) == 0))
            return "当前";
        return pnotes[0];
    }
    if (app->settings_submenu == CHOICE_WIFI_NETWORK) {
        if (index >= 0 && index < app->wifi.count &&
            app->wifi.items[index].active)
            return "已连接";
        return "";
    }
    if (app->settings_submenu == CHOICE_BT_DEVICE) {
        if (index >= 0 && index < app->bt.count &&
            app->bt.items[index].connected)
            return "已连接";
        return "";
    }
    if (index == app_settings_submenu_current(app)) return "当前";
    return "";
}

void app_do_choice(App *app, int index, int value)
{
    if (app_choice_index_count(app) >= 0) {
        int purpose = app->choice_purpose;
        app_close_modal(app);
        app_apply_choice_action(app, purpose, value);
        return;
    }
    if (app->choice_purpose == CHOICE_AVATAR) {
        int nb = user_avatar_builtin_count();
        if (nb > 62) nb = 62;
        if (index >= 0 && index < nb) {
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s", user_avatar_builtin_path(index));
            app_close_modal(app);
            app_apply_avatar_file(app, path);
        } else if (index == nb) {
            app_close_modal(app);
            app_open_avatar_picker_file(app);
        } else if (index == nb + 1) {
            app_close_modal(app);
            app_reset_avatar(app);
        }
        return;
    }
    if (app->choice_purpose == CHOICE_CORE) {
        if (index < 0 || index >= app->core_item_count) return;
        CoreChoiceItem item = app->core_items[index];
        Platform *p = library_find_platform(&app->library, app->core_platform_id);
        if (item.kind == CORE_ITEM_ALL) {
            core_picker_show_all(app);
            return;
        }
        if (item.kind == CORE_ITEM_BACK) {
            core_picker_show_compatible(app);
            return;
        }
        if (item.kind == CORE_ITEM_MANUAL) {
            int pidx = -1;
            for (int i = 0; i < app->library.platform_count; i++) {
                if (strcmp(app->library.platforms[i].id, app->core_platform_id) == 0) {
                    pidx = i;
                    break;
                }
            }
            if (pidx < 0) {
                ui_toast(app, "找不到该平台");
                return;
            }
            const char *cmd = config_command_for(&app->config, app->core_platform_id);
            char buf[1024];
            if (cmd && *cmd) {
                snprintf(buf, sizeof(buf), "%s", cmd);
            } else {
#ifdef __APPLE__
                char *def = catalog_default_command(app->core_platform_id, true);
#else
                char *def = catalog_default_command(app->core_platform_id, false);
#endif
                snprintf(buf, sizeof(buf), "%s", def ? def : "");
                free(def);
            }
            app_open_text(app, TEXT_COMMAND, pidx, "编辑启动命令", buf,
                          "使用 %ROM% 表示游戏路径，%NAME% 表示名称，%DIR% 表示目录。");
            return;
        }
        if (item.kind == CORE_ITEM_AUTO || item.kind == CORE_ITEM_CORE) {
            if (!p) {
                app_close_modal(app);
                return;
            }
            char pending[80];
            snprintf(pending, sizeof(pending), "%s", app->core_pending_game_id);
            bool launch = app->core_picker_launch && pending[0];
            if (item.kind == CORE_ITEM_AUTO) {
                /* Empty entry means "decided: use the automatic core", so the
                 * first-launch picker does not appear again. */
                config_set_command(&app->config, p->id, "");
            } else {
                char *quoted = shell_quote(item.path);
                char *cmd = xasprintf("retroarch -L %s %%ROM%%", quoted);
                free(quoted);
                config_set_command(&app->config, p->id, cmd);
                free(cmd);
            }
            app_save_settings(app);
            app_close_modal(app);
            if (launch) {
                Game *g = library_find_game(&app->library, pending);
                if (g) {
                    app_launch_game_now(app, g, NULL);
                    return;
                }
            }
            app_rebuild(app);
            if (item.kind == CORE_ITEM_AUTO)
                ui_toast(app, "已使用自动推荐核心");
            else if (item.compatible)
                ui_toast(app, "已选择该核心");
            else
                ui_toast(app, "已选择未验证核心，可能无法运行此平台");
            return;
        }
        return;
    }
    (void)index;
    if (app->choice_purpose == CHOICE_THEME) {
        if (theme_allowed_count() > 0) {
            bool auto_ok = theme_auto_choice_available();
            if (auto_ok && value == 0) {
                app->config.theme_auto = true;
            } else {
                int idx = value - (auto_ok ? 1 : 0);
                if (idx < 0) idx = 0;
                app->config.theme_auto = false;
                app->config.theme = theme_allowed_preset(idx);
            }
            app->config.theme_name[0] = '\0';
        } else if (value <= 0) {
            app->config.theme_auto = true;
        } else {
            app->config.theme_auto = false;
            app->config.theme = value - 1;
            app->config.theme_name[0] = '\0';
        }
        app_save_settings(app);
        app_close_modal(app);
        app_apply_theme(app, true);
        ui_toast(app, app->config.theme_auto ? "已切换为自动主题" : "主题已切换");
    } else if (app->choice_purpose == CHOICE_LAYOUT) {
        if (value <= 0) app->config.layout_name[0] = '\0';
        else snprintf(app->config.layout_name, sizeof(app->config.layout_name),
                      "%s", theme_layout_name(value - 1));
        app_save_settings(app);
        app_close_modal(app);
        app_apply_theme_style(app);
        app_rebuild(app);
        ui_toast(app, "布局已切换");
    } else if (app->choice_purpose == CHOICE_COLUMNS) {
        app->config.grid_columns = value;
        app->grid_columns = value;
        app_save_settings(app);
        app_close_modal(app);
        app_rebuild(app);
    } else if (app->choice_purpose == CHOICE_SORT) {
        app->sort_mode = value;
        app->game_focus = 0;
        app_close_modal(app);
        app_rebuild(app);
    } else if (app->choice_purpose == CHOICE_FILTER) {
        app->filter_mode = value;
        app->game_focus = 0;
        app_close_modal(app);
        app_rebuild(app);
    } else if (app->choice_purpose == CHOICE_UI_SCALE) {
        app->config.ui_scale_auto = false;
        app->config.ui_scale = value;
        app_save_settings(app);
        app_apply_system_scale(app);
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "界面缩放已更新");
    } else if (app->choice_purpose == CHOICE_ICON_SIZE) {
        Game *g = app->choice_game_id[0]
                      ? library_find_game(&app->library, app->choice_game_id)
                      : NULL;
        if (g && value >= 1 && value <= 3) {
            g->icon_size = value;
            library_save_game(g);
            audio_play(SND_NAV_STRONG);
            ui_toast(app, "图标大小已更新");
        }
        app_close_modal(app);
        if (app->screen == SCREEN_HOME) app_rebuild(app);
        else ui_update(app);
    } else if (app->choice_purpose == CHOICE_APP_ICON_SIZE) {
        AppEntry *ae = app_edit_entry(app);
        if (ae && value >= 1 && value <= 3) {
            ae->icon_size = value;
            apps_save(&app->apps);
            audio_play(SND_NAV_STRONG);
            ui_toast(app, "图标大小已更新");
        }
        app_close_modal(app);
        app_rebuild(app);
    } else if (app->choice_purpose == CHOICE_APP_SCALE) {
        app->config.app_scale = (value >= 100 && value <= 200) ? value : 0;
        app_save_settings(app);
        app_apply_system_scale(app);
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "第三方应用缩放已更新");
    } else if (app->choice_purpose == CHOICE_APP_SCALE_ITEM) {
        AppEntry *ae = app_edit_entry(app);
        if (ae) {
            ae->scale = (value >= 100 && value <= 200) ? value : 0;
            apps_save(&app->apps);
        }
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "应用缩放已更新");
    } else if (app->choice_purpose == CHOICE_RENDERER) {
        if (value == 1) snprintf(app->config.renderer, sizeof(app->config.renderer), "opengles2");
        else if (value == 2) snprintf(app->config.renderer, sizeof(app->config.renderer), "vulkan");
        else if (value == 3) snprintf(app->config.renderer, sizeof(app->config.renderer), "software");
        else snprintf(app->config.renderer, sizeof(app->config.renderer), "opengl");
        app_save_settings(app);
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "渲染器已保存，重启太极后生效");
    } else if (app->choice_purpose == CHOICE_LANGUAGE) {
        app_close_modal(app);
        app_set_language(app, value == 1 ? 1 : 0);
    } else if (app->choice_purpose == CHOICE_EXTRACT_TARGET) {
        app_close_modal(app);
        if (value == 0) app_files_extract_here(app);
        else if (value == 1) app_files_pick_extract_dir(app);
    } else if (app->choice_purpose == CHOICE_OPEN_WITH) {
        bool builtin = app->files_open_with_builtin;
        if (builtin && value == 0) {
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s", app->files_open_with_path);
            app_close_modal(app);
            editor_open(app, path);
            return;
        }
        int idx = builtin ? value - 1 : value;
        int app_index = (idx >= 0 && idx < app->files_open_with_count) ?
                        app->files_open_with_apps[idx] : -1;
        app_close_modal(app);
        if (app_index >= 0) app_files_open_with(app, app_index, false);
    } else if (app->choice_purpose == CHOICE_ARCHIVE_FORMAT) {
        app_close_modal(app);
        app_files_compress_now(app, value);
    } else if (app->choice_purpose == CHOICE_TIMEZONE) {
        const char *tz = app_timezone_option_id(app, value);
        char tzcopy[128];
        snprintf(tzcopy, sizeof(tzcopy), "%s", tz);
        char error[256] = {0};
        app_close_modal(app);
        if (!system_timezone_set(tzcopy, error, sizeof(error))) {
            ui_toast(app, error[0] ? error : "时区设置失败");
        } else {
            app_rebuild(app);
            char msg[256];
            if (i18n_language() == 1)
                snprintf(msg, sizeof(msg), "Time zone set to %s", tzcopy);
            else
                snprintf(msg, sizeof(msg), "时区已设置为 %s", tzcopy);
            ui_toast(app, msg);
        }
    }
}

/* ── Settings data ────────────────────────────────────────────────────────── */

/* Display settings keep stable internal row ids; this table controls which
 * ones are actually exposed.  Removed rows were dead or kiosk-irrelevant. */
static const int k_display_rows[] = {
    0, 1, 2, 3, 4, 25, 26, 9, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
    22, 23, 24
};

static bool settings_layout_is_iisu(void)
{
    const ThemeStyle *st = theme_style();
    const char *e = st ? st->layout_ui.home_engine : NULL;
    if (e && *e) return strcmp(e, "iisu") == 0;
    const char *id = st ? st->layout : NULL;
    return !id || !*id || strcmp(id, "iisu_home") == 0;
}

/* Only the iiSU home/settings visuals use the glass material controls and
 * the icon-border style; other layouts stay flat (or legacy) and should not
 * show controls that have no effect on them. */
static bool display_row_supported(int internal_row)
{
    if (settings_layout_is_iisu()) return true;
    if (internal_row == 16 || internal_row == 18 || internal_row == 19 ||
        internal_row == 21)
        return false;
    return true;
}

static int display_rows_collect(int *out, int cap)
{
    int n = 0;
    int total = (int)(sizeof(k_display_rows) / sizeof(k_display_rows[0]));
    for (int i = 0; i < total; i++) {
        int id = k_display_rows[i];
        if (!display_row_supported(id)) continue;
        if (out && n < cap) out[n] = id;
        n++;
    }
    return n;
}

static int display_row_count(void)
{
    return display_rows_collect(NULL, 0);
}

static int settings_row_internal(int cat, int row)
{
    if (cat != 2) return row;
    int rows[32];
    int n = display_rows_collect(rows, 32);
    if (row < 0 || row >= n) return -1;
    return rows[row];
}

static bool theme_auto_choice_available(void)
{
    return theme_allowed_count() >= 2 &&
           theme_allowed_index_of(0) >= 0 &&
           theme_allowed_index_of(1) >= 0;
}

int app_settings_category_count(void) { return 12; }

int app_settings_rail_count(void) { return 11; }

int app_settings_rail_cat(int index)
{
    /* Rail order: 系统 / 网络 / 电源 / 用户 / 显示 / 声音 / 应用 / 灯效 / 游戏目录 / 模拟器 / 手柄. */
    static const int order[] = { 5, 8, 9, 7, 2, 10, 4, 11, 0, 1, 3 };
    if (index < 0 || index >= 11) return 5;
    return order[index];
}

int app_settings_rail_index(int cat)
{
    for (int i = 0; i < 11; i++)
        if (app_settings_rail_cat(i) == cat) return i;
    return 0;
}

const char *app_settings_category_name(int cat, const char **subtitle)
{
    static const char *names[] = {"游戏目录", "模拟器", "显示", "手柄", "应用", "系统",
                                  "关于", "用户", "网络", "电源", "声音", "灯效"};
    static const char *subs[] = {
        "游戏目录与扫描工具", "每个平台的启动命令", "主题、网格与界面效果",
        "确认键、互换与手柄测试", "应用启动、返回与后台策略",
        "时区、系统语言与更新", "版本、组件与操作说明",
        "头像与账户操作",
        "Wi-Fi / 蓝牙 / SSH 服务", "性能、风扇、频率与调度器",
        "主音量、设备与麦克风", "摇杆灯光、灯效与预设"
    };
    if (cat < 0 || cat > 11) cat = 0;
    if (subtitle) *subtitle = subs[cat];
    return names[cat];
}

/* Shared backend hook used by every Settings entry point (rail click, D-pad
 * rail switch, touch) to refresh the live data a category displays.  The
 * actual adjustments live in the control-centre backend. */
void app_settings_category_entered(App *app, int cat)
{
    if (!app) return;
    app->settings_adjust_row = -1;
    app->settings_submenu = -1;
    if (cat != 8) app->settings_scan_pending = 0;
    if (cat == 3) {
        gamepad_profile_refresh_if_stale(1000);
    } else if (cat == 8) {
        if (!app->bt.available) bluetooth_radio(&app->bt);
        network_wifi_scan_async(false);
        bluetooth_scan_async(app->bt.count == 0);
        ssh_service_active(true);
    } else if (cat == 10) {
        audio_graph_poll(&app->audio);
        if (!app->sysvol.available) system_volume_poll(&app->sysvol);
    } else if (cat == 11) {
        app_jl_refresh(app, false);
    }
}

/* ── Power category row map (shared by count/info/activate) ─────────────── */
enum {
    PWR_ROW_CPU = 0, PWR_ROW_GPU, PWR_ROW_FAN_MODE, PWR_ROW_FAN_SPEED,
    PWR_ROW_FAN_PERSIST, PWR_ROW_CPU_FREQ, PWR_ROW_GPU_FREQ,
    PWR_ROW_FREQ_PERSIST, PWR_ROW_SCX, PWR_ROW_POWER_MENU, PWR_ROW_INVALID
};

static int power_row_desc(App *app, int row, int *arg)
{
    if (arg) *arg = 0;
    if (row < 0) return PWR_ROW_INVALID;
    if (row < 5) return row;
    int r = row - 5;
    bool has_freq = false;
    for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
        const PerfCluster *c = perf_cluster_at(&app->perf, i);
        if (!c || c->freq_count <= 0) continue;
        has_freq = true;
        if (r == 0) {
            if (arg) *arg = i;
            return PWR_ROW_CPU_FREQ;
        }
        r--;
    }
    if (gpu_has_freq_control(&app->gpu)) {
        has_freq = true;
        if (r == 0) return PWR_ROW_GPU_FREQ;
        r--;
    }
    if (has_freq) {
        if (r == 0) return PWR_ROW_FREQ_PERSIST;
        r--;
    }
    if (r == 0) return PWR_ROW_SCX;
    if (r == 1) return PWR_ROW_POWER_MENU;
    return PWR_ROW_INVALID;
}

static int power_row_count(App *app)
{
    int n = 5;
    for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
        const PerfCluster *c = perf_cluster_at(&app->perf, i);
        if (c && c->freq_count > 0) n++;
    }
    bool gpu = gpu_has_freq_control(&app->gpu);
    if (gpu) n++;
    if (n > 5 || gpu) n++;
    return n + 2;
}

/* Groups consecutive level-2 Settings rows into same-type cards. */
const char *app_settings_group_title(App *app, int row)
{
    if (!app) return "";
    int cat = app->settings_cat;
    if (cat == 0) {
        if (row <= 2) return "目录与媒体";
        if (row <= 4) return "清理数据";
        if (row <= 6) return "扫描";
        return "游戏库统计";
    }
    if (cat == 1)
        return row < app->library.platform_count ? "平台启动命令" : "重置";
    if (cat == 2) {
        int r = settings_row_internal(2, row);
        if (r == 0 || r == 1) return "外观";
        if (r == 2 || r == 3 || r == 4 || r == 25 || r == 26)
            return "界面与显示";
        if (r == 9 || r == 10 || r == 11) return "动效与画面";
        if (r >= 12 && r <= 15) return "系统与性能";
        if (r >= 16 && r <= 21) return "玻璃与焦点";
        if (r >= 22 && r <= 24) return "壁纸";
        return "";
    }
    if (cat == 3) {
        if (row <= 2) return "按键互换";
        if (row <= 4) return "检测与连接";
        return "预设与重置";
    }
    if (cat == 4) {
        if (row <= 1) return "应用管理";
        if (row <= 4) return "启动策略";
        return "系统信息";
    }
    if (cat == 5)
        return row <= 3 ? "时间与语言" : "更新与系统";
    if (cat == 7)
        return row <= 2 ? "账户与目录" : "锁定与账户";
    if (cat == 8) {
        if (row <= 2) return "Wi-Fi";
        if (row <= 5) return "蓝牙";
        return "SSH 服务";
    }
    if (cat == 9) {
        int arg = 0;
        int kr = power_row_desc(app, row, &arg);
        if (kr == PWR_ROW_CPU || kr == PWR_ROW_GPU) return "性能";
        if (kr == PWR_ROW_FAN_MODE || kr == PWR_ROW_FAN_SPEED ||
            kr == PWR_ROW_FAN_PERSIST)
            return "风扇与散热";
        if (kr == PWR_ROW_CPU_FREQ || kr == PWR_ROW_GPU_FREQ ||
            kr == PWR_ROW_FREQ_PERSIST)
            return "频率";
        if (kr == PWR_ROW_SCX) return "调度器";
        if (kr == PWR_ROW_POWER_MENU) return "电源";
        return "";
    }
    if (cat == 10) {
        if (row <= 1) return "音量";
        if (row <= 3) return "界面声音";
        if (row <= 5) return "设备";
        if (row <= 7) return "麦克风";
        return "应用程序";
    }
    if (cat == 11) {
        int id = jl_row_id(app, row);
        return id >= 0 ? jl_row_group(id) : "";
    }
    return "";
}

/* Finish a Settings-triggered Wi-Fi/Bluetooth scan by opening the matching
 * connection menu with the fresh results. */
static void app_settings_scan_finished(App *app, int kind)
{
    if (!app || app->settings_scan_pending != kind) return;
    app->settings_scan_pending = 0;
    if (app->modal != MODAL_NONE || app->screen != SCREEN_SETTINGS ||
        app->settings_cat != 8 || app->settings_submenu >= 0 ||
        app->settings_on_rail) {
        if (app->screen == SCREEN_SETTINGS && app->settings_cat == 8 &&
            app->modal == MODAL_NONE && app->settings_submenu < 0)
            ui_update_settings(app);
        return;
    }
    if (kind == 1) {
        if (!app->wifi.available || !app->wifi.enabled) {
            ui_toast(app, "Wi-Fi 不可用或已关闭");
            ui_update_settings(app);
        } else if (app->wifi.count == 0) {
            ui_toast(app, "未发现 Wi-Fi 网络");
            ui_update_settings(app);
        } else {
            app_settings_open_submenu(app, CHOICE_WIFI_NETWORK,
                                      "选择 Wi-Fi 网络", 0);
        }
    } else {
        if (!app->bt.available || !app->bt.enabled) {
            ui_toast(app, "蓝牙不可用或已关闭");
            ui_update_settings(app);
        } else if (app->bt.count == 0) {
            ui_toast(app, "未发现蓝牙设备");
            ui_update_settings(app);
        } else {
            app_settings_open_submenu(app, CHOICE_BT_DEVICE,
                                      "选择蓝牙设备", 0);
        }
    }
}

int app_settings_page_size(int cat)
{
    if (cat == 0) return 11;
    if (cat == 1) return 7;
    if (cat == 2) return display_row_count();
    if (cat == 3) return 7;
    if (cat == 4) return 9;
    if (cat == 5) return 9;
    if (cat == 7) return 6;
    if (cat == 8) return 10;
    if (cat == 9) return 16;
    if (cat == 10) return 8;
    if (cat == 11) return 32;
    return 0;
}

void app_settings_rows(App *app, int *count)
{
    if (!count) return;
    *count = 0;
    if (!app) return;
    if (app->settings_cat == 0) *count = 11;
    else if (app->settings_cat == 1) *count = app->library.platform_count + 1;
    else if (app->settings_cat == 2) *count = display_row_count();
    else if (app->settings_cat == 3) *count = 7;
    else if (app->settings_cat == 4) *count = 9;
    else if (app->settings_cat == 5)
        *count = 9;
    else if (app->settings_cat == 7) *count = 6;
    else if (app->settings_cat == 8) *count = 10;
    else if (app->settings_cat == 9) *count = power_row_count(app);
    else if (app->settings_cat == 10) {
        int apps = app->audio.app_count;
        if (apps > 24) apps = 24;
        *count = 8 + apps;
    }
    else if (app->settings_cat == 11)
        *count = jl_collect_rows(app, NULL, 0);
    int cap = (int)(sizeof(app->ui.settings_rows) /
                    sizeof(app->ui.settings_rows[0]));
    if (*count < 0) *count = 0;
    if (*count > cap) *count = cap;
    if (*count <= 0) return;
    if (app->settings_row >= *count) app->settings_row = *count - 1;
    if (app->settings_row < 0) app->settings_row = 0;
}

static const char *settings_core_status(App *app, const char *platform_id,
                                        char *buf, size_t n)
{
    const char *cmd = config_command_for(&app->config, platform_id);
    LibretroCore cores[64];
    int nc = libretro_compatible(platform_id, cores, 64);

    if (!cmd) {
#ifdef __APPLE__
        char *def = catalog_default_command(platform_id, true);
        bool retro = false;
        bool none = false;
#else
        char *def = catalog_default_command(platform_id, false);
        bool retro = def && strncmp(def, "retroarch", 9) == 0;
        bool none = def && strncmp(def, "xdg-open", 8) == 0;
#endif
        if (retro || none) {
            if (nc == 0)
                snprintf(buf, n, "未找到兼容核心 / 可选其他核心");
            else if (nc == 1)
                snprintf(buf, n, "自动 / %s", cores[0].label);
            else
                snprintf(buf, n, "未选择 / 首次启动时选择");
        } else if (def && *def) {
            if (strlen(def) > 46)
                snprintf(buf, n, "默认 / %.40s...", def);
            else
                snprintf(buf, n, "默认 / %s", def);
        } else {
            snprintf(buf, n, "未配置");
        }
        free(def);
        return buf;
    }

    if (!*cmd) {
        if (nc > 0) snprintf(buf, n, "自动 / %s", cores[0].label);
        else snprintf(buf, n, "未找到兼容核心 / 可选其他核心");
        return buf;
    }

    char path[512];
    if (libretro_command_core(cmd, path, sizeof(path))) {
        const char *base = path_basename(path);
        size_t len = strlen(base);
        static const char suffix[] = "_libretro.so";
        size_t suffix_len = sizeof(suffix) - 1;
        if (len > suffix_len && strcmp(base + len - suffix_len, suffix) == 0)
            len -= suffix_len;
        char name[64];
        snprintf(name, sizeof(name), "%.*s", (int)len, base);
        char label[128];
        libretro_label_for_name(name, label, sizeof(label));
        if (!file_exists(path))
            snprintf(buf, n, "核心失效 / %s", label);
        else
            snprintf(buf, n, "核心 / %s", label);
        return buf;
    }

    if (strlen(cmd) > 46)
        snprintf(buf, n, "自定义 / %.38s...", cmd);
    else
        snprintf(buf, n, "自定义 / %s", cmd);
    return buf;
}

static const char *renderer_display_name(const char *raw)
{
    if (!raw || !*raw) return "自动";
    if (strstr(raw, "vulkan") || strstr(raw, "Vulkan")) return "VULKAN";
    if (strstr(raw, "gles") || strstr(raw, "GLES")) return "OpenGL ES";
    if (strstr(raw, "opengl") || strstr(raw, "OpenGL") ||
        strstr(raw, "Core Profile") || strncmp(raw, "GL ", 3) == 0)
        return "OpenGL";
    if (strstr(raw, "software") || strstr(raw, "Software")) return "软件";
    return raw;
}

void app_platform_core_summary(App *app, const char *platform_id,
                               char *buf, size_t size)
{
    if (!app || !buf || size == 0) return;
    if (!platform_id || !*platform_id) platform_id = "gba";
    settings_core_status(app, platform_id, buf, size);
}

int app_settings_slider_value(App *app, int row)
{
    if (!app) return -1;
    if (app->settings_cat == 2) {
        int r = settings_row_internal(2, row);
        if (r == 25 && system_brightness_available())
            return system_brightness_get();
        return -1;
    }
    if (app->settings_cat == 9) {
        int arg = 0;
        if (power_row_desc(app, row, &arg) == PWR_ROW_FAN_SPEED &&
            app->fan.available)
            return app->fan.percent;
        return -1;
    }
    if (app->settings_cat == 11) {
        return jl_row_id(app, row) == JL_ROW_BRIGHTNESS && app->jl.supported
                   ? app->config.jl_brightness : -1;
    }
    if (app->settings_cat == 10) {
        if (row == 0)
            return app->sysvol.available ? app->sysvol.percent : -1;
        if (row == 3) return app->config.volume;
        const AudioNode *src = NULL;
        if (row == 6) {
            for (int i = 0; i < app->audio.source_count; i++)
                if (app->audio.sources[i].is_default) {
                    src = &app->audio.sources[i];
                    break;
                }
            if (!src && app->audio.source_count > 0)
                src = &app->audio.sources[0];
            return src ? src->percent : -1;
        }
        if (row >= 8) {
            int ai = row - 8;
            if (ai >= 0 && ai < app->audio.app_count && ai < 24)
                return app->audio.apps[ai].percent;
        }
    }
    return -1;
}

bool app_settings_row_info(App *app, int row, char *title, size_t title_size,
                           char *value, size_t value_size, int *kind)
{
    *kind = 0;
    if (app->settings_cat == 11) {
        int id = jl_row_id(app, row);
        if (id < 0) return false;
        value[0] = '\0';
        if (id == JL_ROW_TOGGLE) {
            snprintf(title, title_size, "摇杆灯开关");
            snprintf(value, value_size, "%s",
                     !app->jl.supported ? "不支持" :
                     (app->jl.any_on ? "开启" : "关闭"));
            *kind = 2;
            return true;
        }
        if (id == JL_ROW_STATUS) {
            char mbuf[256];
            snprintf(title, title_size, "当前状态");
            if (!app->jl.supported)
                snprintf(value, value_size, "当前设备不支持摇杆灯");
            else
                snprintf(value, value_size, "%s", app_jl_mode_label(app, mbuf, sizeof(mbuf)));
            *kind = 0;
            return true;
        }
        if (id == JL_ROW_REFRESH) {
            snprintf(title, title_size, "刷新设备状态");
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_VALIDATE) {
            snprintf(title, title_size, "校验设备配置");
            *kind = 1;
            return true;
        }
        if (!app->jl.supported) return false;
        if (id == JL_ROW_SCOPE) {
            char sbuf[160];
            snprintf(title, title_size, "应用范围");
            snprintf(value, value_size, "%s", app_jl_scope_label(app, sbuf, sizeof(sbuf)));
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_STATIC_COLOR) {
            snprintf(title, title_size, "静态颜色");
            snprintf(value, value_size, "%s", app->config.jl_color);
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_BRIGHTNESS) {
            snprintf(title, title_size, "亮度");
            snprintf(value, value_size, "%d%%", app->config.jl_brightness);
            *kind = 4;
            return true;
        }
        if (id == JL_ROW_EFFECT) {
            snprintf(title, title_size, "灯效");
            snprintf(value, value_size, "%s", app_jl_effect_label(app->config.jl_effect));
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_SIDE) {
            char sbuf[64];
            snprintf(title, title_size, "输出侧");
            snprintf(value, value_size, "%s",
                     app_jl_side_label(app, app->config.jl_side, sbuf, sizeof(sbuf)));
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_APPLY_EFFECT) {
            snprintf(title, title_size, "应用并保存灯效");
            snprintf(value, value_size, "持久运行");
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_PREVIEW_EFFECT) {
            snprintf(title, title_size, "预览灯效");
            snprintf(value, value_size, "临时 3 秒");
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_PRESET_LIST) {
            snprintf(title, title_size, "应用预设");
            snprintf(value, value_size, "%d 个", app->jl.preset_count);
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_PRESET_SAVE) {
            snprintf(title, title_size, "保存当前为预设");
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_PRESET_DELETE) {
            int users = 0;
            for (int i = 0; i < app->jl.preset_count; i++)
                if (app->jl.presets[i].user) users++;
            snprintf(title, title_size, "删除预设");
            snprintf(value, value_size, "%d 个用户预设", users);
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_RESET) {
            snprintf(title, title_size, "恢复默认灯效");
            *kind = 1;
            return true;
        }
        if (id == JL_ROW_IDENTIFY) {
            snprintf(title, title_size, "识别灯区");
            snprintf(value, value_size, "依次点亮");
            *kind = 1;
            return true;
        }
        if (id >= JL_ROW_PARAM_BASE && id < JL_ROW_PARAM_BASE + JL_PARAM_COUNT) {
            int p = id - JL_ROW_PARAM_BASE;
            snprintf(title, title_size, "%s", jl_param_label(p));
            switch (p) {
            case JL_PARAM_COLOR: snprintf(value, value_size, "%s", app->config.jl_color); break;
            case JL_PARAM_COLOR2: snprintf(value, value_size, "%s", app->config.jl_color2); break;
            case JL_PARAM_SPEED: snprintf(value, value_size, "%.3g", app->config.jl_speed); break;
            case JL_PARAM_FPS: snprintf(value, value_size, "%d", app->config.jl_fps); break;
            case JL_PARAM_DIRECTION:
                snprintf(value, value_size, "%s",
                         strcmp(app->config.jl_direction, "ccw") == 0 ? "逆时针" : "顺时针");
                break;
            case JL_PARAM_TAIL: snprintf(value, value_size, "%.3g", app->config.jl_tail); break;
            case JL_PARAM_MIN_BRIGHTNESS:
                snprintf(value, value_size, "%d%%", app->config.jl_min_brightness); break;
            case JL_PARAM_BREATH_SPEED:
                snprintf(value, value_size, "%.3g", app->config.jl_breath_speed); break;
            case JL_PARAM_TEMP_MIN:
                snprintf(value, value_size, "%.3g℃", app->config.jl_temp_min); break;
            case JL_PARAM_TEMP_MAX:
                snprintf(value, value_size, "%.3g℃", app->config.jl_temp_max); break;
            case JL_PARAM_MIN_VALUE:
                snprintf(value, value_size, "%.4g RPM", app->config.jl_min_value); break;
            case JL_PARAM_MAX_VALUE:
                snprintf(value, value_size, "%.4g RPM", app->config.jl_max_value); break;
            case JL_PARAM_PULSE_MS:
                snprintf(value, value_size, "%d ms", app->config.jl_pulse_ms); break;
            case JL_PARAM_PROGRESS:
                snprintf(value, value_size, "%d%%", app->config.jl_progress); break;
            case JL_PARAM_SPREAD:
                snprintf(value, value_size, "%.3g", app->config.jl_spread); break;
            case JL_PARAM_COLOR_MODE:
                snprintf(value, value_size, "%s",
                         strcmp(app->config.jl_color_mode, "fixed") == 0 ? "固定颜色" :
                         (strcmp(app->config.jl_color_mode, "direction") == 0 ? "按方向" : "自动"));
                break;
            default: break;
            }
            *kind = 1;
            return true;
        }
        return false;
    }
    if (app->settings_cat == 0) {
        switch (row) {
            case 0: snprintf(title, title_size, "添加游戏目录"); value[0] = '\0'; *kind = 1; break;
            case 1: snprintf(title, title_size, "管理游戏目录"); snprintf(value, value_size, "%d 个目录", app->config.root_count); *kind = 1; break;
            case 2: {
                snprintf(title, title_size, "导入媒体库");
                if (app->config.media_dir && app->config.media_dir[0]) {
                    int covers = 0;
                    for (int gi = 0; gi < app->library.game_count; gi++) {
                        const char *cp = app->library.games[gi].cover_path;
                        if (cp && cp[0]) covers++;
                    }
                    snprintf(value, value_size, "%d 个封面", covers);
                } else {
                    snprintf(value, value_size, "未导入");
                }
                *kind = 1;
                break;
            }
            case 3: snprintf(title, title_size, "清空媒体库");
                snprintf(value, value_size, "%s",
                         (app->config.media_dir && app->config.media_dir[0]) ?
                         "已导入" : "未导入");
                *kind = 1; break;
            case 4: snprintf(title, title_size, "清空游戏库数据"); value[0] = '\0'; *kind = 1; break;
            case 5: snprintf(title, title_size, "立即扫描游戏库"); value[0] = '\0'; *kind = 1; break;
            case 6: snprintf(title, title_size, "启动时自动扫描"); snprintf(value, value_size, "%s", app->config.scan_on_start ? "开启" : "关闭"); *kind = 2; break;
            case 7: snprintf(title, title_size, "游戏总数"); snprintf(value, value_size, "%d", app->library.game_count); *kind = 1; break;
            case 8: snprintf(title, title_size, "平台数量"); snprintf(value, value_size, "%d", app->library.platform_count); *kind = 1; break;
            case 9: snprintf(title, title_size, "收藏游戏"); snprintf(value, value_size, "%d", library_favorites_count(&app->library)); *kind = 1; break;
            case 10: {
                char *s = format_playtime(library_total_play_seconds(&app->library));
                snprintf(title, title_size, "累计游玩");
                snprintf(value, value_size, "%s", s);
                free(s);
                *kind = 0;
                break;
            }
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 1) {
        if (row < app->library.platform_count) {
            Platform *p = &app->library.platforms[row];
            snprintf(title, title_size, "%s  /  %s", catalog_zh_name(p->id), p->short_name);
            char buf[512];
            settings_core_status(app, p->id, buf, sizeof(buf));
            snprintf(value, value_size, "%s", buf);
            *kind = 1;
        } else if (row == app->library.platform_count) {
            snprintf(title, title_size, "恢复所有默认命令");
            value[0] = '\0';
            *kind = 1;
        } else return false;
        return true;
    }
    if (app->settings_cat == 2) {
        row = settings_row_internal(2, row);
        if (row < 0) return false;
        switch (row) {
            case 0:
                snprintf(title, title_size, "布局预设");
                snprintf(value, value_size, "%s",
                         app->config.layout_name[0] &&
                         theme_layout_valid(app->config.layout_name)
                             ? app->config.layout_name
                             : "太极桌面");
                *kind = 3;
                break;
            case 1:
                snprintf(title, title_size, "主题预设");
                if (theme_allowed_count() > 0) {
                    if (theme_auto_choice_available() && app->config.theme_auto) {
                        snprintf(value, value_size, "%s", "自动（深色/浅色）");
                    } else {
                        int ai = theme_allowed_index_of(app_theme_preset(app));
                        if (ai < 0) ai = 0;
                        snprintf(value, value_size, "%s", theme_allowed_label(ai));
                    }
                } else {
                    snprintf(value, value_size, "%s",
                             app->config.theme_auto ? "自动（深色/浅色）" :
                             theme_preset_name(app_theme_preset(app)));
                }
                *kind = 3;
                break;
            case 2: {
                int max = app_ui_scale_max(app);
                int eff = app_ui_scale_setting(app);
                if (app->config.ui_scale_auto)
                    snprintf(value, value_size, "自动 (%d%%)", eff);
                else if (app->config.ui_scale > max)
                    snprintf(value, value_size, "%d%% (本机上限 %d%%)",
                             app->config.ui_scale, max);
                else
                    snprintf(value, value_size, "%d%%", app->config.ui_scale);
                snprintf(title, title_size, "界面缩放");
                *kind = 3;
                break;
            }
            case 3: {
                int eff = app_third_party_scale_setting(app);
                snprintf(title, title_size, "第三方应用缩放");
                if (app->config.app_scale == 0)
                    snprintf(value, value_size, "跟随界面 (%d%%)", eff);
                else
                    snprintf(value, value_size, "%d%%", eff);
                *kind = 3;
                break;
            }
            case 4: {
                if (g_refresh_modes_n == 0) app_refresh_modes_load(app);
                int det = app_refresh_current_hz(app);
                snprintf(title, title_size, "刷新率");
                if (app->config.refresh_hz == 0 ||
                    !app_refresh_mode_supported(app->config.refresh_hz))
                    snprintf(value, value_size, "自动 (%d Hz)", det);
                else
                    snprintf(value, value_size, "%d Hz", app->config.refresh_hz);
                *kind = 3;
                break;
            }
            case 5: {
                char colbuf[32];
                if (app->grid_columns) snprintf(colbuf, sizeof(colbuf), "%d 列", app->grid_columns);
                else snprintf(colbuf, sizeof(colbuf), "自动");
                snprintf(title, title_size, "游戏网格列数");
                snprintf(value, value_size, "%s", colbuf);
                *kind = 3;
                break;
            }
            case 6: snprintf(title, title_size, "显示封面侧栏"); snprintf(value, value_size, "%s", app->config.show_cover_panel ? "开启" : "关闭"); *kind = 2; break;
            case 9: snprintf(title, title_size, "减少动效"); snprintf(value, value_size, "%s", app->config.reduce_motion ? "开启" : "关闭"); *kind = 2; break;
            case 10: snprintf(title, title_size, "全屏显示"); snprintf(value, value_size, "%s", app->backend.fullscreen ? "开启" : "关闭"); *kind = 2; break;
            case 11: {
                int pct = app->config.render_scale;
                if (pct < 50 || pct > 100) pct = 100;
                snprintf(title, title_size, "渲染分辨率");
                snprintf(value, value_size, "%d%% (%dx%d)", pct,
                         app->backend.render_width, app->backend.render_height);
                *kind = 3;
                break;
            }
            case 12: {
                snprintf(title, title_size, "自动深色时间");
                if (app->config.auto_dark_min < 0) {
                    snprintf(value, value_size, "19:00（自动）");
                } else {
                    int m = app->config.auto_dark_min;
                    snprintf(value, value_size, "%02d:%02d", m / 60, m % 60);
                }
                *kind = 1;
                break;
            }
            case 13: {
                snprintf(title, title_size, "自动浅色时间");
                if (app->config.auto_light_min < 0) {
                    snprintf(value, value_size, "07:00（自动）");
                } else {
                    int m = app->config.auto_light_min;
                    snprintf(value, value_size, "%02d:%02d", m / 60, m % 60);
                }
                *kind = 1;
                break;
            }
            case 14: snprintf(title, title_size, "低内存模式"); snprintf(value, value_size, "%s",
                             app->config.low_power ? "开启" : "关闭"); *kind = 2; break;
            case 15: {
                snprintf(title, title_size, "渲染后端");
                const char *label = renderer_display_name(app->config.renderer);
                if (i18n_language() == 1)
                    snprintf(value, value_size, "%s (restart to apply)",
                             tr(label));
                else
                    snprintf(value, value_size, "%s（重启后生效）", label);
                *kind = 1;
                break;
            }
            case 16:
                snprintf(title, title_size, "玻璃透明度");
                snprintf(value, value_size, "%d%%", app->config.glass_opacity);
                *kind = 3;
                break;
            case 17:
                snprintf(title, title_size, "背景压暗");
                snprintf(value, value_size, "%d%%", app->config.bg_dim);
                *kind = 3;
                break;
            case 18: {
                static const char *tints[] = {"默认", "冰蓝", "紫罗兰", "樱粉", "翠绿", "暖金"};
                int idx = app->config.glass_tint;
                if (idx < 0 || idx > 5) idx = 0;
                snprintf(title, title_size, "玻璃色调");
                snprintf(value, value_size, "%s", tints[idx]);
                *kind = 3;
                break;
            }
            case 19:
                snprintf(title, title_size, "玻璃描边");
                snprintf(value, value_size, "%s", app->config.glass_outline ? "开启" : "关闭");
                *kind = 2;
                break;
            case 20: {
                static const char *grads[] = {"极光", "霓虹", "落日", "翠光", "彩虹"};
                int idx = app->config.focus_gradient;
                if (idx < 0 || idx > 4) idx = 0;
                snprintf(title, title_size, "焦点渐变");
                snprintf(value, value_size, "%s", grads[idx]);
                *kind = 3;
                break;
            }
            case 21: {
                static const char *borders[] = {"简洁", "玻璃渐变", "无边框"};
                int idx = app->config.icon_border;
                if (idx < 0 || idx > 2) idx = 0;
                snprintf(title, title_size, "图标边框");
                snprintf(value, value_size, "%s", borders[idx]);
                *kind = 3;
                break;
            }
            case 22:
            case 23: {
                bool lock = row == 23;
                snprintf(title, title_size, "%s", lock ? "锁屏壁纸" : "主页壁纸");
                const char *wp = lock ? app->config.lock_wallpaper_path
                                      : app->config.wallpaper_path;
                if (wp && *wp) {
                    const char *base = strrchr(wp, '/');
                    snprintf(value, value_size, "%s", base && base[1] ? base + 1 : wp);
                } else {
                    snprintf(value, value_size, "%s", "未设置");
                }
                *kind = 1;
                break;
            }
            case 24:
                snprintf(title, title_size, "恢复默认壁纸");
                snprintf(value, value_size, "%s", "Wii U 风格");
                *kind = 1;
                break;
            case 25:
                snprintf(title, title_size, "屏幕亮度");
                if (system_brightness_available())
                    snprintf(value, value_size, "%d%%", system_brightness_get());
                else
                    snprintf(value, value_size, "不可用");
                *kind = 4;
                break;
            case 26: {
                int idx = auto_off_option_index(app->config.auto_screen_off_sec);
                snprintf(title, title_size, "自动息屏");
                snprintf(value, value_size, "%s", k_auto_off_labels[idx]);
                *kind = 3;
                break;
            }
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 4) {
        static const char *modes[] = {"自动", "太极留在后台", "太极退出"};
        const char *session = getenv("TAIJI_SESSION_MODE");
        switch (row) {
            case 0: snprintf(title, title_size, "管理应用");
                snprintf(value, value_size, "打开应用库"); *kind = 1; break;
            case 1: snprintf(title, title_size, "扫描桌面应用");
                snprintf(value, value_size, "导入 .desktop 与图标"); *kind = 1; break;
            case 2: snprintf(title, title_size, "默认启动方式");
                snprintf(value, value_size, "%s", modes[app->config.app_mode % 3]); *kind = 3; break;
            case 3: snprintf(title, title_size, "最大暂停应用");
                snprintf(value, value_size, "%d 个", app->config.max_paused_apps); *kind = 3; break;
            case 4: snprintf(title, title_size, "低内存自动接管");
                snprintf(value, value_size, "%s", app->config.low_power ? "开启" : "关闭"); *kind = 2; break;
            case 5: snprintf(title, title_size, "返回键");
                snprintf(value, value_size, "%s",
                         app->backend.controller ?
                         backend_guide_label(&app->backend) : "Guide / Home");
                *kind = 0;
                break;
            case 6: snprintf(title, title_size, "应用数量");
                snprintf(value, value_size, "%d 个", app->apps.count); break;
            case 7: snprintf(title, title_size, "当前会话");
                if (session && strcmp(session, "wayland") == 0)
                    snprintf(value, value_size, "%s", "Wayland 会话");
                else if (session && strcmp(session, "x11") == 0)
                    snprintf(value, value_size, "%s", "X11 会话");
                else
                    snprintf(value, value_size, "%s", "桌面");
                break;
            case 8: {
                const char *display = getenv("DISPLAY");
                snprintf(title, title_size, "XWayland");
                snprintf(value, value_size, "%s",
                         display && *display ? "可用" : "不可用");
            } break;
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 5) {
        switch (row) {
            case 0:
                snprintf(title, title_size, "语言");
                snprintf(value, value_size, "%s",
                         app->config.language == 1 ? "English" : "中文");
                *kind = 3;
                break;
            case 1: {
                char tz[128] = "";
                system_timezone_get(tz, sizeof(tz));
                snprintf(title, title_size, "时区");
                snprintf(value, value_size, "%s", tz[0] ? tz : "UTC");
                *kind = 1;
                break;
            }
            case 2: {
                char now[64];
                time_t t = time(NULL);
                struct tm tm;
                localtime_r(&t, &tm);
                strftime(now, sizeof(now), "%Y-%m-%d  %H:%M", &tm);
                snprintf(title, title_size, "日期与时间");
                snprintf(value, value_size, "%s", now);
                *kind = 1;
                break;
            }
            case 3: {
                bool ntp = false;
                snprintf(title, title_size, "自动时间同步");
                if (system_ntp_get(&ntp))
                    snprintf(value, value_size, "%s", ntp ? "开启" : "关闭");
                else
                    snprintf(value, value_size, "不可用");
                *kind = 2;
                break;
            }
            case 4: {
                snprintf(title, title_size, "检查更新");
                if (app->update_unified_check || app->update_checking ||
                    app->armdeck_update_scanning)
                    snprintf(value, value_size, "%s", "正在检查...");
                else if (app->update_installing || app->armdeck_update_installing)
                    snprintf(value, value_size, "%s", "正在安装...");
                else {
                    int total = app_update_available_count(app) +
                                app_armdeck_valid_update_count(app);
                    if (total > 0)
                        snprintf(value, value_size, "发现 %d 项更新", total);
                    else if (app->update_unified_checked) {
                        bool arm_failed = app_armdeck_update_available() &&
                                          !app->armdeck_update_scan_ok;
                        if (!app->update_check_ok || arm_failed ||
                            update_component_failed_count(app) > 0)
                            snprintf(value, value_size, "%s", "部分检查失败");
                        else
                            snprintf(value, value_size, "%s", "已是最新");
                    } else
                        snprintf(value, value_size, "%s", "检查太极与系统更新");
                }
                *kind = 1;
                break;
            }
            case 5:
                snprintf(title, title_size, "关于本机");
                snprintf(value, value_size, "系统与版本信息");
                *kind = 1;
                break;
            case 6:
                snprintf(title, title_size, "开源许可");
                snprintf(value, value_size, "GPL-3.0-or-later");
                *kind = 1;
                break;
            case 7:
                snprintf(title, title_size, "重新运行初始设置");
                snprintf(value, value_size, "重新设置语言、时区与显示");
                *kind = 1;
                break;
            case 8:
                snprintf(title, title_size, "还原太极设置");
                snprintf(value, value_size, "恢复默认设置并重走初始设置");
                *kind = 1;
                break;
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 7) {
        switch (row) {
            case 0: {
                char aname[256];
                snprintf(title, title_size, "用户头像");
                app_avatar_display_name(app, aname, sizeof(aname));
                snprintf(value, value_size, "%s", aname);
                *kind = 1;
                break;
            }
            case 1: {
                const char *user = getenv("USER");
                if (!user || !*user) user = getenv("LOGNAME");
                snprintf(title, title_size, "当前用户");
                snprintf(value, value_size, "%s",
                         user && *user ? user : "armdeck");
                *kind = 0;
                break;
            }
            case 2:
                snprintf(title, title_size, "打开用户目录");
                snprintf(value, value_size, "%s", "~");
                *kind = 1;
                break;
            case 3:
                snprintf(title, title_size, "锁定屏幕");
                snprintf(value, value_size, "%s", "立即锁定");
                *kind = 1;
                break;
            case 4:
                snprintf(title, title_size, "恢复默认头像");
                snprintf(value, value_size, "%s",
                         app->avatar_path[0] ? "已自定义" : "默认");
                *kind = 1;
                break;
            case 5:
                snprintf(title, title_size, "退出登录 / 切换用户");
                snprintf(value, value_size, "%s", "返回登录选择");
                *kind = 1;
                break;
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 8) {
        switch (row) {
            case 0:
                snprintf(title, title_size, "Wi-Fi");
                if (!app->wifi.available)
                    snprintf(value, value_size, "%s",
                             app->wifi.message[0] ? app->wifi.message : "不可用");
                else
                    snprintf(value, value_size, "%s",
                             app->wifi.enabled ? "开启" : "关闭");
                *kind = 2;
                break;
            case 1:
                snprintf(title, title_size, "Wi-Fi 网络");
                if (!app->wifi.available)
                    snprintf(value, value_size, "%s",
                             app->wifi.message[0] ? app->wifi.message : "不可用");
                else if (!app->wifi.enabled)
                    snprintf(value, value_size, "已关闭");
                else if (app->wifi.current_ssid[0])
                    snprintf(value, value_size, "%s", app->wifi.current_ssid);
                else
                    snprintf(value, value_size, "未连接");
                *kind = 3;
                break;
            case 2:
                snprintf(title, title_size, "扫描 Wi-Fi");
                snprintf(value, value_size, "%s",
                         app->settings_scan_pending == 1 ? "正在扫描…"
                                                         : "搜索并连接网络");
                *kind = 1;
                break;
            case 3:
                snprintf(title, title_size, "蓝牙");
                if (!app->bt.available)
                    snprintf(value, value_size, "%s",
                             app->bt.message[0] ? app->bt.message : "不可用");
                else
                    snprintf(value, value_size, "%s",
                             app->bt.enabled ? "开启" : "关闭");
                *kind = 2;
                break;
            case 4: {
                snprintf(title, title_size, "蓝牙设备");
                const char *conn = NULL;
                for (int i = 0; i < app->bt.count; i++)
                    if (app->bt.items[i].connected) {
                        conn = app->bt.items[i].name[0] ? app->bt.items[i].name
                                                       : app->bt.items[i].address;
                        break;
                    }
                if (!app->bt.available)
                    snprintf(value, value_size, "%s",
                             app->bt.message[0] ? app->bt.message : "不可用");
                else if (!app->bt.enabled)
                    snprintf(value, value_size, "已关闭");
                else if (conn && *conn)
                    snprintf(value, value_size, "%s", conn);
                else if (app->bt.count > 0)
                    snprintf(value, value_size,
                             i18n_language() == 1 ? "%d devices" : "%d 个设备",
                             app->bt.count);
                else
                    snprintf(value, value_size, "未发现设备");
                *kind = 3;
                break;
            }
            case 5:
                snprintf(title, title_size, "扫描蓝牙");
                snprintf(value, value_size, "%s",
                         app->settings_scan_pending == 2 ? "正在扫描…"
                                                         : "搜索并连接设备");
                *kind = 1;
                break;
            case 6:
                snprintf(title, title_size, "SSH 用户");
                snprintf(value, value_size, "%s",
                         app->config.ssh_user[0] ? app->config.ssh_user
                                                 : default_ssh_user());
                *kind = 1;
                break;
            case 7:
                snprintf(title, title_size, "SSH 密码");
                if (!app->config.ssh_password[0])
                    snprintf(value, value_size, "%s", "留空（公钥）");
                else if (strcmp(app->config.ssh_password, "armdeck") == 0)
                    snprintf(value, value_size, "%s", "默认（armdeck）");
                else
                    snprintf(value, value_size, "%s", "已设置");
                *kind = 1;
                break;
            case 8:
                snprintf(title, title_size, "SSH 端口");
                snprintf(value, value_size, "%d",
                         app->config.ssh_port > 0 ? app->config.ssh_port : 22);
                *kind = 1;
                break;
            case 9: {
                bool running = ssh_service_active(false);
                snprintf(title, title_size, "%s",
                         running ? "停止 SSH 服务" : "启动 SSH 服务");
                snprintf(value, value_size, "%s",
                         running ? "运行中" : "未运行");
                *kind = 1;
                break;
            }
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 9) {
        int arg = 0;
        int kind_row = power_row_desc(app, row, &arg);
        switch (kind_row) {
            case PWR_ROW_CPU:
                snprintf(title, title_size, "CPU 性能模式");
                if (app->perf.available)
                    snprintf(value, value_size, "%s",
                             perf_mode_label(app->perf.mode));
                else
                    snprintf(value, value_size, "不可用");
                *kind = 3;
                break;
            case PWR_ROW_GPU:
                snprintf(title, title_size, "GPU 频率模式");
                if (app->gpu.available)
                    snprintf(value, value_size, "%s",
                             gpu_mode_label(app->gpu.mode));
                else
                    snprintf(value, value_size, "不可用");
                *kind = 3;
                break;
            case PWR_ROW_FAN_MODE:
                snprintf(title, title_size, "风扇模式");
                if (!app->fan.available)
                    snprintf(value, value_size, "不可用");
                else
                    snprintf(value, value_size, "%s",
                             app->fan.manual ? "手动" : "自动");
                *kind = 2;
                break;
            case PWR_ROW_FAN_SPEED:
                snprintf(title, title_size, "风扇转速");
                if (app->fan.available)
                    snprintf(value, value_size, "%d%%", app->fan.percent);
                else
                    snprintf(value, value_size, "不可用");
                *kind = 4;
                break;
            case PWR_ROW_FAN_PERSIST:
                snprintf(title, title_size, "风扇持久化");
                snprintf(value, value_size, "%s",
                         app->config.fan_persist ? "开启" : "关闭");
                *kind = 2;
                break;
            case PWR_ROW_CPU_FREQ: {
                const PerfCluster *c = perf_cluster_at(&app->perf, arg);
                const char *clabel = c && c->label[0] ? c->label : "CPU";
                if (i18n_language() == 1)
                    snprintf(title, title_size, "%s max frequency", clabel);
                else
                    snprintf(title, title_size, "%s 最高频率", clabel);
                if (!c || c->freq_count <= 0)
                    snprintf(value, value_size, "不可用");
                else if (c->max_freq >= c->default_max)
                    snprintf(value, value_size, "自动");
                else
                    snprintf(value, value_size, "%ld MHz", c->max_freq / 1000);
                *kind = 3;
                break;
            }
            case PWR_ROW_GPU_FREQ: {
                snprintf(title, title_size, "GPU 最高频率");
                if (!gpu_has_freq_control(&app->gpu)) {
                    snprintf(value, value_size, "不可用");
                } else {
                    int gi = gpu_freq_current_index(&app->gpu);
                    if (gi == app->gpu.freq_orig_index) {
                        snprintf(value, value_size, "自动");
                    } else if (gpu_freq_is_level(&app->gpu)) {
                        snprintf(value, value_size,
                                 i18n_language() == 1 ? "Level %d/%d"
                                                      : "档位 %d/%d",
                                 gi + 1, gpu_freq_count(&app->gpu));
                    } else {
                        long hz = gpu_freq_at(&app->gpu, gi);
                        snprintf(value, value_size, "%ld MHz", hz / 1000000);
                    }
                }
                *kind = 3;
                break;
            }
            case PWR_ROW_FREQ_PERSIST:
                snprintf(title, title_size, "频率持久化");
                snprintf(value, value_size, "%s",
                         app->config.freq_persist ? "开启" : "关闭");
                *kind = 2;
                break;
            case PWR_ROW_SCX:
                snprintf(title, title_size, "CPU 调度器");
                if (!app->scx.available)
                    snprintf(value, value_size, "不可用");
                else if (app->scx.running)
                    snprintf(value, value_size, "切换中…");
                else if (app->scx.saved_sched <= 0)
                    snprintf(value, value_size, "默认（EEVDF）");
                else
                    snprintf(value, value_size, "%s（%s）",
                             scx_sched_label(app->scx.saved_sched),
                             scx_mode_label(app->scx.saved_sched,
                                            app->scx.saved_mode));
                *kind = 3;
                break;
            case PWR_ROW_POWER_MENU:
                snprintf(title, title_size, "电源菜单");
                snprintf(value, value_size, "%s", "睡眠 / 重启 / 关机");
                *kind = 1;
                break;
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 10) {
        int apps = app->audio.app_count;
        if (apps > 24) apps = 24;
        if (row >= 8 && row < 8 + apps) {
            const AudioNode *an = &app->audio.apps[row - 8];
            if (i18n_language() == 1)
                snprintf(title, title_size, "App volume: %s", an->name);
            else
                snprintf(title, title_size, "应用音量：%s", an->name);
            if (an->muted)
                snprintf(value, value_size,
                         i18n_language() == 1 ? "Muted (%d%%)"
                                              : "静音（%d%%）",
                         an->percent);
            else
                snprintf(value, value_size, "%d%%", an->percent);
            *kind = 4;
            return true;
        }
        switch (row) {
            case 0:
                snprintf(title, title_size, "主音量");
                if (!app->sysvol.available)
                    snprintf(value, value_size, "不可用");
                else if (app->sysvol.muted)
                    snprintf(value, value_size,
                             i18n_language() == 1 ? "Muted (%d%%)"
                                                  : "静音（%d%%）",
                             app->sysvol.percent);
                else
                    snprintf(value, value_size, "%d%%", app->sysvol.percent);
                *kind = 4;
                break;
            case 1:
                snprintf(title, title_size, "系统静音");
                snprintf(value, value_size, "%s",
                         app->sysvol.available
                             ? (app->sysvol.muted ? "已静音" : "关闭")
                             : "不可用");
                *kind = 2;
                break;
            case 2:
                snprintf(title, title_size, "界面音效");
                snprintf(value, value_size, "%s",
                         app->config.sound ? "开启" : "关闭");
                *kind = 2;
                break;
            case 3:
                snprintf(title, title_size, "界面音效音量");
                snprintf(value, value_size, "%d%%", app->config.volume);
                *kind = 4;
                break;
            case 4: {
                snprintf(title, title_size, "输出设备");
                const char *name = NULL;
                for (int i = 0; i < app->audio.sink_count; i++)
                    if (app->audio.sinks[i].is_default) {
                        name = app->audio.sinks[i].name;
                        break;
                    }
                if (!name && app->audio.sink_count > 0)
                    name = app->audio.sinks[0].name;
                snprintf(value, value_size, "%s", name ? name : "无");
                *kind = 3;
                break;
            }
            case 5: {
                snprintf(title, title_size, "输入设备");
                const char *name = NULL;
                for (int i = 0; i < app->audio.source_count; i++)
                    if (app->audio.sources[i].is_default) {
                        name = app->audio.sources[i].name;
                        break;
                    }
                if (!name && app->audio.source_count > 0)
                    name = app->audio.sources[0].name;
                snprintf(value, value_size, "%s", name ? name : "无");
                *kind = 3;
                break;
            }
            case 6: {
                snprintf(title, title_size, "麦克风音量");
                const AudioNode *src = NULL;
                for (int i = 0; i < app->audio.source_count; i++)
                    if (app->audio.sources[i].is_default) {
                        src = &app->audio.sources[i];
                        break;
                    }
                if (!src && app->audio.source_count > 0)
                    src = &app->audio.sources[0];
                if (!src)
                    snprintf(value, value_size, "不可用");
                else if (src->muted)
                    snprintf(value, value_size,
                             i18n_language() == 1 ? "Muted (%d%%)"
                                                  : "静音（%d%%）",
                             src->percent);
                else
                    snprintf(value, value_size, "%d%%", src->percent);
                *kind = 4;
                break;
            }
            case 7: {
                snprintf(title, title_size, "麦克风静音");
                const AudioNode *src = NULL;
                for (int i = 0; i < app->audio.source_count; i++)
                    if (app->audio.sources[i].is_default) {
                        src = &app->audio.sources[i];
                        break;
                    }
                if (!src && app->audio.source_count > 0)
                    src = &app->audio.sources[0];
                if (!src)
                    snprintf(value, value_size, "不可用");
                else
                    snprintf(value, value_size, "%s",
                             src->muted ? "已静音" : "关闭");
                *kind = 2;
                break;
            }
            default: return false;
        }
        return true;
    }
    if (app->settings_cat == 3) {
        switch (row) {
            case 0: {
                const char *cl = backend_button_confirm_label(&app->backend);
                const char *cc = backend_button_cancel_label(&app->backend);
                if (i18n_language() == 1)
                    snprintf(title, title_size, "Swap %s / %s", cl, cc);
                else
                    snprintf(title, title_size, "%s / %s 互换", cl, cc);
                snprintf(value, value_size, "%s", app->config.swap_ab ? "任天堂式" : "标准");
                *kind = 2; break;
            }
            case 1: {
                const char *cl = backend_button_west_label(&app->backend);
                const char *cc = backend_button_north_label(&app->backend);
                if (i18n_language() == 1)
                    snprintf(title, title_size, "Swap %s / %s", cl, cc);
                else
                    snprintf(title, title_size, "%s / %s 互换", cl, cc);
                snprintf(value, value_size, "%s", app->config.swap_xy ? "已互换" : "标准");
                *kind = 2; break;
            }
            case 2:
                snprintf(title, title_size, i18n_language() == 1
                                               ? "Swap PS × / ○"
                                               : "PS × / ○ 互换");
                snprintf(value, value_size, "%s", app->config.swap_ps ? "已互换" : "标准");
                *kind = 2; break;
            case 3: snprintf(title, title_size, "手柄按键检测"); value[0] = '\0'; *kind = 1; break;
            case 4: snprintf(title, title_size, "已连接手柄"); {
                const char *name = backend_controller_name(&app->backend);
                snprintf(value, value_size, "%s", name && *name ? name : "未连接");
                *kind = 1;
            } break;
            case 5: {
                snprintf(title, title_size, "手柄预设");
                if (gamepad_profile_switching()) {
                    snprintf(value, value_size, "正在切换…");
                } else {
                    int cur = gamepad_profile_current_id();
                    snprintf(value, value_size, "%s",
                             cur >= 0 ? gamepad_profile_label(cur) : "未检测到");
                }
                *kind = 1;
            } break;
            case 6: snprintf(title, title_size, "恢复默认按键"); value[0] = '\0'; *kind = 1; break;
            default: return false;
        }
        return true;
    }
    return false;
}

static void app_cycle_render_scale(App *app, int dir)
{
    static const int vals[] = {100, 75, 67, 50};
    int idx = 0;
    for (int i = 0; i < 4; i++)
        if (vals[i] == app->config.render_scale) idx = i;
    idx = (idx + dir + 4) % 4;
    app->config.render_scale = vals[idx];
    app_save_settings(app);
    backend_set_render_scale(&app->backend, app->config.render_scale);
    if (app->screen == SCREEN_SETTINGS) ui_update_settings(app);
    else app_rebuild(app);
}

/* ── OOBE setters ─────────────────────────────────────────────────────────── */

void app_oobe_apply_language(App *app, int lang)
{
    app->config.language = lang == 1 ? 1 : 0;
    i18n_set_language(app->config.language);
}

void app_oobe_apply_theme(App *app, int preset, bool auto_mode)
{
    if (auto_mode) {
        app->config.theme_auto = true;
    } else {
        if (preset < 0 || preset >= theme_preset_count()) preset = 0;
        app->config.theme_auto = false;
        app->config.theme = preset;
    }
    app_apply_theme_style(app);
}

void app_oobe_apply_layout(App *app, int index)
{
    if (index <= 0) app->config.layout_name[0] = '\0';
    else snprintf(app->config.layout_name, sizeof(app->config.layout_name),
                  "%s", theme_layout_name(index - 1));
    app_apply_theme_style(app);
}

void app_oobe_cycle_ui_scale(App *app, int dir)
{
    int steps[16];
    int max = app_ui_scale_max(app);
    int sn = app_ui_scale_values(steps, 16, max);
    int avail[17];
    int n = 0;
    avail[n++] = 0;
    for (int i = sn - 1; i >= 0; i--) avail[n++] = steps[i];
    int idx = 0;
    if (!app->config.ui_scale_auto) {
        for (int i = 1; i < n; i++)
            if (avail[i] == app->config.ui_scale) { idx = i; break; }
    }
    idx = (idx + dir + n) % n;
    if (avail[idx] == 0) {
        app->config.ui_scale_auto = true;
    } else {
        app->config.ui_scale_auto = false;
        app->config.ui_scale = avail[idx];
    }
    app_apply_system_scale(app);
    app_rebuild(app);
}

void app_oobe_cycle_refresh(App *app, int dir)
{
    if (g_refresh_modes_n == 0) app_refresh_modes_load(app);
    int vals[APP_REFRESH_MODES_MAX + 1];
    int n = app_refresh_options(vals, APP_REFRESH_MODES_MAX + 1);
    int idx = 0;
    for (int i = 1; i < n; i++)
        if (vals[i] == app->config.refresh_hz) idx = i;
    idx = (idx + dir + n) % n;
    app->config.refresh_hz = vals[idx];
    backend_set_refresh_limit(&app->backend, app->config.refresh_hz);
    app_rebuild(app);
}

void app_oobe_cycle_render(App *app, int dir)
{
    static const int vals[] = {100, 75, 67, 50};
    int idx = 0;
    for (int i = 0; i < 4; i++)
        if (vals[i] == app->config.render_scale) idx = i;
    idx = (idx + dir + 4) % 4;
    app->config.render_scale = vals[idx];
    backend_set_render_scale(&app->backend, app->config.render_scale);
    app_rebuild(app);
}

static int oobe_days_in_month(int year, int month)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 31;
    if (month == 2) {
        bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        return leap ? 29 : 28;
    }
    return days[month - 1];
}

void app_oobe_date_open(App *app)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    app->oobe_date[0] = tm.tm_year + 1900;
    app->oobe_date[1] = tm.tm_mon + 1;
    app->oobe_date[2] = tm.tm_mday;
    app->oobe_date[3] = tm.tm_hour;
    app->oobe_date[4] = tm.tm_min;
    app->oobe_date_field = 0;
    app->modal = MODAL_OOBE_DATE;
    ui_build_modal(app);
}

void app_oobe_date_set_field(App *app, int field)
{
    if (field < 0 || field > 4) return;
    app->oobe_date_field = field;
    if (app->ui.oobe_date_boxes[field])
        ui_oobe_date_focus_update(app);
    else
        ui_refresh_modal(app);
}

void app_oobe_date_apply(App *app)
{
    char error[256] = {0};
    if (!system_datetime_set(app->oobe_date[0], app->oobe_date[1],
                             app->oobe_date[2], app->oobe_date[3],
                             app->oobe_date[4], error, sizeof(error))) {
        ui_toast(app, error[0] ? error : "修改日期失败");
        return;
    }
    app_close_modal(app);
    if (app->screen == SCREEN_SETTINGS) ui_update_settings(app);
    ui_toast(app, tr("日期与时间已设置"));
}

static void oobe_date_clamp(App *app)
{
    if (app->oobe_date[0] < 1970) app->oobe_date[0] = 1970;
    if (app->oobe_date[0] > 2100) app->oobe_date[0] = 2100;
    if (app->oobe_date[1] < 1) app->oobe_date[1] = 12;
    if (app->oobe_date[1] > 12) app->oobe_date[1] = 1;
    int max_day = oobe_days_in_month(app->oobe_date[0], app->oobe_date[1]);
    if (app->oobe_date[2] < 1) app->oobe_date[2] = max_day;
    if (app->oobe_date[2] > max_day) app->oobe_date[2] = 1;
    if (app->oobe_date[3] < 0) app->oobe_date[3] = 23;
    if (app->oobe_date[3] > 23) app->oobe_date[3] = 0;
    if (app->oobe_date[4] < 0) app->oobe_date[4] = 59;
    if (app->oobe_date[4] > 59) app->oobe_date[4] = 0;
}

static void app_oobe_date_input(App *app, InputAction action)
{
    int field = app->oobe_date_field;
    if (field < 0) field = 0;
    if (field > 4) field = 4;

    if (action == IN_CANCEL || action == IN_B) {
        app_close_modal(app);
        return;
    }
    if (action == IN_LEFT) {
        app->oobe_date_field = field > 0 ? field - 1 : 4;
        ui_refresh_modal(app);
        audio_play(SND_NAV);
        return;
    }
    if (action == IN_RIGHT) {
        app->oobe_date_field = field < 4 ? field + 1 : 0;
        ui_refresh_modal(app);
        audio_play(SND_NAV);
        return;
    }
    if (action == IN_UP || action == IN_DOWN) {
        int delta = action == IN_UP ? 1 : -1;
        app->oobe_date[field] += delta;
        oobe_date_clamp(app);
        ui_refresh_modal(app);
        audio_play(SND_NAV);
        return;
    }
    if (action == IN_CONFIRM || action == IN_A) app_oobe_date_apply(app);
}

void app_oobe_cycle_paused(App *app, int dir)
{
    app->config.max_paused_apps += dir;
    if (app->config.max_paused_apps < 1) app->config.max_paused_apps = 6;
    if (app->config.max_paused_apps > 6) app->config.max_paused_apps = 1;
    app_rebuild(app);
}

/* 还原太极设置：配置文件、游戏库缓存和运行期状态都回到出厂默认，
 * 然后立刻重走初始设置。用户自己的游戏文件不会被删除。 */
static void app_clear_icon_cache(void)
{
    char dir[4096];
    snprintf(dir, sizeof(dir), "%s/icons", taiji_config_dir());
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
                continue;
            char *path = path_join(dir, ent->d_name);
            if (path) {
                unlink(path);
                free(path);
            }
        }
        closedir(d);
        rmdir(dir);
    }
}

void app_reset_settings(App *app)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/config.ini", taiji_config_dir());
    unlink(path);
    snprintf(path, sizeof(path), "%s/library.tsv", taiji_config_dir());
    unlink(path);
    snprintf(path, sizeof(path), "%s/library.db", taiji_config_dir());
    unlink(path);
    snprintf(path, sizeof(path), "%s/apps.tsv", taiji_config_dir());
    unlink(path);
    snprintf(path, sizeof(path), "%s/shares.tsv", taiji_config_dir());
    unlink(path);
    snprintf(path, sizeof(path), "%s/.desktop-imported", taiji_config_dir());
    unlink(path);
    app_clear_icon_cache();
    {
        char aerr[160] = "";
        if (user_avatar_reset(aerr, sizeof(aerr))) app->avatar_path[0] = '\0';
    }

    /* 本地 SMB 共享也一起清掉，恢复到出厂状态。 */
    smb_local_refresh(app);
    int guard = 0;
    while (app->smb_ui.local_count > 0 && guard++ < 64) {
        /* smb_local_remove 会重新载入列表，先复制名字再删除。 */
        char name[128];
        snprintf(name, sizeof(name), "%s", app->smb_ui.local[0].name);
        char err[160] = "";
        if (!smb_local_remove(app, name, err, sizeof(err))) break;
    }
    smb_local_refresh(app);
    app->smb_ui.local_count = 0;
    app->smb_ui.focus = 0;
    app->share_count = 0;

    library_free(&app->library);
    library_init(&app->library);
    apps_free(&app->apps);
    apps_init(&app->apps);
    apps_load(&app->apps);
#ifdef __linux__
    desktop_import_auto(&app->apps);
#endif
    if (app->screen == SCREEN_EDITOR) editor_close(app);
    app_files_favorites_reset();

    config_free(&app->config);
    config_init(&app->config);
    app->config.theme_auto = true;

    app_apply_theme_style(app);
    app_apply_theme(app, false);
    i18n_set_language(app->config.language);
    system_language_export(app->config.language);
    app_apply_gamepad_config(app);
    audio_set_enabled(app->config.sound);
    audio_set_volume(app->config.volume);
    present_set_reduce_motion(app->config.reduce_motion);
    app_apply_focus_style(app);
    app_apply_system_scale(app);
    backend_set_refresh_limit(&app->backend, app->config.refresh_hz);
    backend_set_render_scale(&app->backend, app->config.render_scale);

    app->config_missing = true;
    app->settings_about = false;
    app->settings_license = false;
    app->settings_on_rail = false;
    app->settings_row = 0;
    app->settings_cat = 5;
    app->status_on_bar = false;
    app->nav_on_bar = false;
    app->grid_columns = app->config.grid_columns;
    app->sort_mode = SORT_NAME;
    app->filter_mode = FILTER_ALL;
    app->game_focus = 0;
    app->game_page = 0;
    app->home_focus = 0;
    app->app_focus = 0;
    app->app_page = 0;
    app->app_cat_focus = 0;
    app->app_on_categories = false;
    snprintf(app->app_cat, sizeof(app->app_cat), "all");
    snprintf(app->collection_id, sizeof(app->collection_id), "all");
    app->selected_game_id[0] = '\0';
    app->files_show_hidden = true;
    oobe_start(app, false);
}


static void app_cycle_refresh(App *app, int dir)
{
    if (g_refresh_modes_n == 0) app_refresh_modes_load(app);
    int vals[APP_REFRESH_MODES_MAX + 1];
    int n = app_refresh_options(vals, APP_REFRESH_MODES_MAX + 1);
    int idx = 0;
    for (int i = 1; i < n; i++)
        if (vals[i] == app->config.refresh_hz) idx = i;
    idx = (idx + dir + n) % n;
    app->config.refresh_hz = vals[idx];
    app_save_settings(app);
    backend_set_refresh_limit(&app->backend, app->config.refresh_hz);
    if (app->screen == SCREEN_SETTINGS) ui_update_settings(app);
    else app_rebuild(app);
}

static void app_toggle_ntp(App *app)
{
    bool ntp = false;
    char err[160] = "";
    if (!system_ntp_get(&ntp)) {
        ui_toast(app, "系统不支持时间同步");
        return;
    }
    if (system_ntp_set(!ntp, err, sizeof(err))) {
        ui_toast(app, !ntp ? "自动时间同步已开启" : "自动时间同步已关闭");
        if (app->screen == SCREEN_SETTINGS) ui_update_settings(app);
    } else {
        ui_toast(app, err[0] ? err : "修改自动时间同步失败");
    }
}

void app_settings_activate(App *app, int row)
{
    int kind = 0;
    char t[256], v[512];
    if (!app_settings_row_info(app, row, t, sizeof(t), v, sizeof(v), &kind)) return;
    if (kind == 4) {
        app->settings_adjust_row = row;
        ui_update_settings(app);
        return;
    }
    app->settings_adjust_row = -1;
    if (app->settings_cat == 11) {
        int id = jl_row_id(app, row);
        if (id < 0) return;
        if (id == JL_ROW_TOGGLE) {
            if (!app->jl.supported) {
                ui_toast(app, "当前设备不支持摇杆灯");
                return;
            }
            bool ok = app_jl_toggle_power(app, !app->jl.any_on);
            jl_feedback(app, ok, app->jl.any_on ? "摇杆灯已开启" : "摇杆灯已关闭");
            return;
        }
        if (id == JL_ROW_STATUS || id == JL_ROW_REFRESH) {
            app_jl_refresh(app, true);
            if (!app->jl.supported) {
                ui_toast(app, app->jl.error[0] ? app->jl.error
                                               : "当前设备不支持摇杆灯");
            } else {
                ui_toast(app, "已刷新摇杆灯状态");
            }
            jl_ui_refresh(app);
            return;
        }
        if (id == JL_ROW_VALIDATE) {
            char msg[256] = "";
            bool ok = app_jl_validate(app, msg, sizeof(msg));
            ui_toast(app, msg[0] ? msg : (ok ? "配置校验通过" : "配置校验失败"));
            return;
        }
        if (!app->jl.supported) {
            ui_toast(app, "当前设备不支持摇杆灯");
            return;
        }
        if (id == JL_ROW_SCOPE) {
            app_settings_open_submenu(app, CHOICE_JL_SCOPE, "应用范围", 0);
        } else if (id == JL_ROW_STATIC_COLOR) {
            app_settings_open_submenu(app, CHOICE_JL_COLOR, "静态颜色", 0);
        } else if (id == JL_ROW_BRIGHTNESS) {
            app->settings_adjust_row = row;
            ui_update_settings(app);
        } else if (id == JL_ROW_EFFECT) {
            app_settings_open_submenu(app, CHOICE_JL_EFFECT, "选择灯效", 0);
        } else if (id == JL_ROW_SIDE) {
            app_settings_open_submenu(app, CHOICE_JL_SIDE, "输出侧", 0);
        } else if (id >= JL_ROW_PARAM_BASE && id < JL_ROW_PARAM_BASE + JL_PARAM_COUNT) {
            int param = id - JL_ROW_PARAM_BASE;
            if (param == JL_PARAM_COLOR) {
                app_settings_open_submenu(app, CHOICE_JL_COLOR, "主色", 1);
            } else if (param == JL_PARAM_COLOR2) {
                app_settings_open_submenu(app, CHOICE_JL_COLOR, "辅色", 2);
            } else if (param == JL_PARAM_DIRECTION) {
                app_settings_open_submenu(app, CHOICE_JL_DIRECTION, "方向", 0);
            } else if (param == JL_PARAM_COLOR_MODE) {
                app_settings_open_submenu(app, CHOICE_JL_COLOR_MODE, "颜色模式", 0);
            } else {
                jl_open_param_text(app, param);
            }
        } else if (id == JL_ROW_APPLY_EFFECT) {
            bool ok = app_jl_apply_effect(app);
            jl_feedback(app, ok, "灯效已应用并持久保存");
        } else if (id == JL_ROW_PREVIEW_EFFECT) {
            app_jl_preview_effect(app);
            ui_toast(app, "正在预览灯效（3 秒）");
        } else if (id == JL_ROW_PRESET_LIST) {
            if (!app->jl.presets_loaded) app_jl_refresh(app, true);
            if (app->jl.preset_count <= 0)
                ui_toast(app, "没有可用预设");
            else
                app_settings_open_submenu(app, CHOICE_JL_PRESET, "应用预设", 0);
        } else if (id == JL_ROW_PRESET_SAVE) {
            app_open_text(app, TEXT_JOYSTICK_PRESET, 0, "保存当前为预设", "",
                          "输入预设名称（字母、数字、点、下划线、短横线）");
        } else if (id == JL_ROW_PRESET_DELETE) {
            if (!app->jl.presets_loaded) app_jl_refresh(app, true);
            if (jl_user_preset_count(app) <= 0)
                ui_toast(app, "没有可删除的用户预设");
            else
                app_settings_open_submenu(app, CHOICE_JL_PRESET_DELETE, "删除预设", 0);
        } else if (id == JL_ROW_RESET) {
            bool ok = app_jl_reset(app);
            if (ok) {
                snprintf(app->config.jl_scope_side, sizeof(app->config.jl_scope_side), "both");
                snprintf(app->config.jl_scope_zone, sizeof(app->config.jl_scope_zone), "all");
            }
            jl_feedback(app, ok, "已恢复默认灯效");
        } else if (id == JL_ROW_IDENTIFY) {
            app_jl_identify(app);
            ui_toast(app, "正在依次点亮灯区，结束后恢复原灯态");
        }
        return;
    }
    if (app->settings_cat == 2) {
        row = settings_row_internal(2, row);
        if (row < 0) return;
    }
    if (app->settings_cat == 0) {
        if (row == 0) app_open_rom_dir_picker(app);
        else if (row == 1) {
            app->modal = MODAL_ROOTS;
            app->roots_focus = 0;
            ui_build_modal(app);
        } else if (row == 2) app_open_media_dir_picker(app);
        else if (row == 3) {
            if (!app->config.media_dir || !app->config.media_dir[0])
                ui_toast(app, "媒体库为空");
            else
                app_open_confirm(app, CONFIRM_CLEAR_MEDIA, 0, "清空媒体库？",
                                 "仅清理数据库中的媒体目录记录与封面关联，不会修改或删除任何游戏、封面等实际文件。");
        }
        else if (row == 4) {
            app_open_confirm(app, CONFIRM_PRUNE_LIBRARY, 0, "清空游戏库数据？",
                             "将清空已导入的游戏库数据库内容并回到未导入状态。仅清理数据库记录，不会修改或删除任何游戏、封面等实际文件。");
        }
        else if (row == 5) app_rescan(app);
        else if (row == 6) {
            app->config.scan_on_start = !app->config.scan_on_start;
            app_save_settings(app);
            ui_update_settings(app);
        } else if (row == 7) {
            if (app->library.game_count > 0) app_goto_screen(app, SCREEN_GAMES);
            else ui_toast(app, "游戏库还是空的");
        } else if (row == 9) {
            if (app->library.game_count > 0) app_goto_screen(app, SCREEN_FAVORITES);
            else ui_toast(app, "游戏库还是空的");
        } else if (row == 8) {
            app->settings_cat = 1;
            app->settings_row = 0;
            app->settings_page = 0;
            app_rebuild(app);
        }
        return;
    }
    if (app->settings_cat == 1) {
        if (row < app->library.platform_count) {
            Platform *p = &app->library.platforms[row];
#ifdef __APPLE__
            const char *cmd = config_command_for(&app->config, p->id);
            char buf[1024];
            if (cmd && *cmd) {
                snprintf(buf, sizeof(buf), "%s", cmd);
            } else {
                char *def = catalog_default_command(p->id, true);
                snprintf(buf, sizeof(buf), "%s", def ? def : "");
                free(def);
            }
            app_open_text(app, TEXT_COMMAND, row, "编辑启动命令", buf,
                          "使用 %ROM% 表示游戏路径，%NAME% 表示名称，%DIR% 表示目录。");
#else
            app_open_core_picker(app, p->id, false, NULL);
#endif
        } else {
            for (int i = 0; i < app->config.command_count; i++) {
                free(app->config.commands[i].platform_id);
                free(app->config.commands[i].command);
            }
            free(app->config.commands);
            app->config.commands = NULL;
            app->config.command_count = 0;
            app_save_settings(app);
            app_rebuild(app);
            ui_toast(app, "已恢复默认启动命令");
        }
        return;
    }
    if (app->settings_cat == 2) {
        if (row == 0) app_open_choice(app, CHOICE_LAYOUT, "选择布局");
        else if (row == 1) app_open_choice(app, CHOICE_THEME, "选择主题");
        else if (row == 2) app_open_choice(app, CHOICE_UI_SCALE, "界面缩放");
        else if (row == 3) app_open_choice(app, CHOICE_APP_SCALE, "第三方应用缩放");
        else if (row == 4) app_cycle_refresh(app, 1);
        else if (row == 5) app_open_choice(app, CHOICE_COLUMNS, "游戏网格列数");
        else if (row == 6) { app->config.show_cover_panel = !app->config.show_cover_panel; app_save_settings(app); ui_update_settings(app); }
        else if (row == 9) { app->config.reduce_motion = !app->config.reduce_motion; app_save_settings(app); ui_update_settings(app); }
        else if (row == 10) { backend_toggle_fullscreen(&app->backend); ui_update_settings(app); }
        else if (row == 11) app_cycle_render_scale(app, 1);
        else if (row == 12 || row == 13) {
            bool dark = row == 12;
            int minutes = dark ? app->config.auto_dark_min : app->config.auto_light_min;
            char cur[16] = "";
            if (minutes >= 0)
                snprintf(cur, sizeof(cur), "%02d:%02d", minutes / 60, minutes % 60);
            app_open_text(app, dark ? TEXT_AUTO_DARK : TEXT_AUTO_LIGHT, 0,
                          dark ? "自动深色时间" : "自动浅色时间", cur,
                          "输入 HH:MM，例如 20:00；留空恢复默认 19:00 / 07:00。");
        }
        else if (row == 14) { app->config.low_power = !app->config.low_power; app_save_settings(app); ui_update_settings(app); }
        else if (row == 15) app_open_choice(app, CHOICE_RENDERER, "GPU 渲染后端（重启后生效）");
        else if (row == 16) {
            app->config.glass_opacity += 5;
            if (app->config.glass_opacity > 100) app->config.glass_opacity = 20;
            app_save_settings(app);
            app_rebuild(app);
        } else if (row == 17) {
            app->config.bg_dim += 10;
            if (app->config.bg_dim > 100) app->config.bg_dim = 0;
            app_save_settings(app);
            app_rebuild(app);
        } else if (row == 18) {
            app->config.glass_tint = (app->config.glass_tint + 1) % 6;
            app_save_settings(app);
            app_rebuild(app);
        } else if (row == 19) {
            app->config.glass_outline = !app->config.glass_outline;
            app_save_settings(app);
            app_rebuild(app);
        } else if (row == 20) {
            app->config.focus_gradient = (app->config.focus_gradient + 1) % 5;
            app_save_settings(app);
            ui_update_settings(app);
        } else if (row == 21) {
            app->config.icon_border = (app->config.icon_border + 1) % 3;
            app_save_settings(app);
            app_rebuild(app);
        } else if (row == 22) {
            app_open_wallpaper_picker(app, false);
        } else if (row == 23) {
            app_open_wallpaper_picker(app, true);
        } else if (row == 24) {
            bool had_home = app->config.wallpaper_path &&
                            app->config.wallpaper_path[0];
            bool had_lock = app->config.lock_wallpaper_path &&
                            app->config.lock_wallpaper_path[0];
            if (had_home || had_lock) {
                free(app->config.wallpaper_path);
                app->config.wallpaper_path = xstrdup("");
                free(app->config.lock_wallpaper_path);
                app->config.lock_wallpaper_path = xstrdup("");
                app_save_settings(app);
                app_rebuild(app);
                ui_toast(app, "已恢复 Wii U 默认壁纸");
            } else {
                ui_toast(app, "当前已是默认壁纸");
            }
        } else if (row == 25) {
            int cur = system_brightness_get();
            if (cur < 0) {
                ui_toast(app, "无法调节屏幕亮度");
            } else {
                int next = cur + 10;
                if (next > 100) next = 10;
                app_brightness_set(app, next);
            }
        } else if (row == 26) {
            app_settings_open_submenu(app, CHOICE_AUTO_SCREEN_OFF,
                                      "自动息屏", 0);
        }
        return;
    }
    if (app->settings_cat == 8) {
        if (row == 0) {
            app_control_toggle_wifi(app);
        } else if (row == 1) {
            if (!app->wifi.available || !app->wifi.enabled) {
                ui_toast(app, "Wi-Fi 不可用或已关闭");
            } else if (app->wifi.count == 0) {
                app->settings_scan_pending = 1;
                app_control_scan_wifi(app, true);
                ui_update_settings(app);
            } else {
                app_settings_open_submenu(app, CHOICE_WIFI_NETWORK,
                                          "选择 Wi-Fi 网络", 0);
            }
        } else if (row == 2) {
            if (!app->wifi.available || !app->wifi.enabled) {
                ui_toast(app, "Wi-Fi 不可用或已关闭");
            } else {
                app->settings_scan_pending = 1;
                app_control_scan_wifi(app, true);
                ui_update_settings(app);
            }
        } else if (row == 3) {
            app_control_toggle_bluetooth(app);
        } else if (row == 4) {
            if (!app->bt.available || !app->bt.enabled) {
                ui_toast(app, "蓝牙不可用或已关闭");
            } else if (app->bt.count == 0) {
                app->settings_scan_pending = 2;
                app_control_scan_bluetooth(app, true);
                ui_update_settings(app);
            } else {
                app_settings_open_submenu(app, CHOICE_BT_DEVICE,
                                          "选择蓝牙设备", 0);
            }
        } else if (row == 5) {
            if (!app->bt.available || !app->bt.enabled) {
                ui_toast(app, "蓝牙不可用或已关闭");
            } else {
                app->settings_scan_pending = 2;
                app_control_scan_bluetooth(app, true);
                ui_update_settings(app);
            }
        } else if (row == 6) {
            app_open_text(app, TEXT_SSH_USER, 0, "SSH 用户",
                          app->config.ssh_user[0] ? app->config.ssh_user
                                                  : default_ssh_user(),
                          "用于登录本机 SSH 服务的系统用户（默认当前用户）");
        } else if (row == 7) {
            app_open_text(app, TEXT_SSH_PASSWORD, 0, "SSH 密码", "",
                          "默认密码 armdeck；输入新密码可修改，留空则清除密码并使用公钥登录");
        } else if (row == 8) {
            char port[16];
            snprintf(port, sizeof(port), "%d",
                     app->config.ssh_port > 0 ? app->config.ssh_port : 22);
            app_open_text(app, TEXT_SSH_PORT, 0, "SSH 端口", port,
                          "SSH 服务端口范围 1-65535，默认 22");
        } else if (row == 9) {
            if (ssh_service_active(true)) app_ssh_service_stop(app);
            else app_ssh_service_start(app);
        }
        return;
    }
    if (app->settings_cat == 9) {
        int arg = 0;
        int kind_row = power_row_desc(app, row, &arg);
        if (kind_row == PWR_ROW_CPU) {
            if (!app->perf.available) ui_toast(app, "当前系统不支持切换性能模式");
            else app_settings_open_submenu(app, CHOICE_CPU_MODE,
                                           "CPU 性能模式", 0);
        } else if (kind_row == PWR_ROW_GPU) {
            if (!app->gpu.available) ui_toast(app, "当前系统不支持切换 GPU 性能模式");
            else app_settings_open_submenu(app, CHOICE_GPU_MODE,
                                           "GPU 频率模式", 0);
        } else if (kind_row == PWR_ROW_FAN_MODE) {
            app_control_toggle_fan(app);
        } else if (kind_row == PWR_ROW_FAN_SPEED) {
            if (!app->fan.available) {
                ui_toast(app, "风扇控制不可用");
            } else {
                int cur = app->fan.percent < 30 ? 30 : app->fan.percent;
                int next = cur + 5;
                if (next > 100) next = 30;
                app_control_set_fan(app, next);
            }
        } else if (kind_row == PWR_ROW_FAN_PERSIST) {
            app_control_toggle_fan_persist(app);
        } else if (kind_row == PWR_ROW_CPU_FREQ) {
            const PerfCluster *c = perf_cluster_at(&app->perf, arg);
            char title[64];
            const char *clabel = c && c->label[0] ? c->label : "CPU";
            if (i18n_language() == 1)
                snprintf(title, sizeof(title), "%s max frequency", clabel);
            else
                snprintf(title, sizeof(title), "%s 最高频率", clabel);
            app_settings_open_submenu(app, CHOICE_CPU_FREQ, title, arg);
        } else if (kind_row == PWR_ROW_GPU_FREQ) {
            app_settings_open_submenu(app, CHOICE_GPU_FREQ,
                                      i18n_language() == 1
                                          ? "GPU max frequency"
                                          : "GPU 最高频率", 0);
        } else if (kind_row == PWR_ROW_FREQ_PERSIST) {
            app->config.freq_persist = !app->config.freq_persist;
            if (app->config.freq_persist) app_save_tuning_config(app);
            else {
                app->config.freq_limits[0] = '\0';
                config_save(&app->config);
            }
            app_control_refresh(app);
        } else if (kind_row == PWR_ROW_SCX) {
            if (!app->scx.available) {
                ui_toast(app, "内核不支持 sched_ext");
            } else if (app->scx.running) {
                ui_toast(app, "正在切换 CPU 调度器…");
            } else {
                scx_refresh_status(app);
                app_settings_open_submenu(app, CHOICE_SCX,
                                          "CPU 调度器", 0);
            }
        } else if (kind_row == PWR_ROW_POWER_MENU) {
            app_open_power_menu(app);
        }
        return;
    }
    if (app->settings_cat == 10) {
        if (row == 1) {
            app_control_toggle_mute(app);
        } else if (row == 2) {
            app->config.sound = !app->config.sound;
            audio_set_enabled(app->config.sound);
            app_save_settings(app);
            ui_update_settings(app);
        } else if (row == 4) {
            audio_graph_poll(&app->audio);
            if (app->audio.sink_count == 0)
                ui_toast(app, "未找到音频输出设备");
            else
                app_settings_open_submenu(app, CHOICE_AUDIO_SINK,
                                          "选择输出设备", 0);
        } else if (row == 5) {
            audio_graph_poll(&app->audio);
            if (app->audio.source_count == 0)
                ui_toast(app, "未找到音频输入设备");
            else
                app_settings_open_submenu(app, CHOICE_AUDIO_SOURCE,
                                          "选择输入设备", 0);
        } else if (row == 7) {
            int id = 0;
            for (int i = 0; i < app->audio.source_count; i++)
                if (app->audio.sources[i].is_default) {
                    id = app->audio.sources[i].id;
                    break;
                }
            if (id <= 0 && app->audio.source_count > 0)
                id = app->audio.sources[0].id;
            if (id > 0) {
                audio_toggle_node_mute(id);
                audio_graph_poll(&app->audio);
                app_control_refresh(app);
            }
        }
        return;
    }
    if (app->settings_cat == 5) {
        if (row == 0) {
            app_open_choice(app, CHOICE_LANGUAGE, "选择语言");
        } else if (row == 1) {
            app_open_choice(app, CHOICE_TIMEZONE, "时区");
        } else if (row == 2) {
            app_oobe_date_open(app);
        } else if (row == 3) {
            app_toggle_ntp(app);
        } else if (row == 4) {
            app_update_check_start(app);
        } else if (row == 5) {
            app->settings_about = true;
            app->settings_license = false;
            app->settings_on_rail = false;
            app->settings_row = 0;
            app_rebuild(app);
        } else if (row == 6) {
            app->settings_about = false;
            app->settings_license = true;
            app->settings_on_rail = false;
            app->settings_row = 6;
            app_rebuild(app);
        } else if (row == 7) {
            app_open_confirm(app, CONFIRM_RERUN_OOBE, 0, "重新运行初始设置？",
                             "会重新走一遍语言、时区、主题和目录设置，完成后保存。");
        } else if (row == 8) {
            app_open_confirm(app, CONFIRM_RESET_TAIJI, 0, "还原太极设置？",
                             "所有设置会恢复默认，应用列表、文件收藏、共享书签和本地共享都会清空，游戏文件不会被删除。");
        }
        return;
    }
    if (app->settings_cat == 7) {
        if (row == 0) {
            app_open_avatar_picker(app);
        } else if (row == 2) {
            const char *home = getenv("HOME");
            if (!home || !*home) home = "/home";
            if (!dir_exists(home)) {
                ui_toast(app, "用户目录不可用");
            } else {
                snprintf(app->files_cwd, sizeof(app->files_cwd), "%s", home);
                app->files_focus = 0;
                app->files_panel = FILES_PANEL_LIST;
                app->files_mtp_panel = false;
                app->files_on_sidebar = false;
                app->files_message[0] = '\0';
                app_goto_screen(app, SCREEN_FILES);
            }
        } else if (row == 3) {
            power_lock_request_lock(app, "user-settings");
        } else if (row == 4) {
            app_reset_avatar(app);
        } else if (row == 5) {
            app_open_confirm(app, CONFIRM_LOGOUT, 0, "退出当前用户？",
                             "将退出太极并返回用户选择界面，未保存的应用内容可能会关闭。");
        }
        return;
    }
    if (app->settings_cat == 4) {
        if (row == 0) { app_goto_screen(app, SCREEN_APPS); return; }
        else if (row == 1) {
            app_desktop_scan_start(app, true);
            ui_toast(app, "正在扫描桌面应用...");
            return;
        }
        else if (row == 2) { app->config.app_mode = (app->config.app_mode + 1) % 3; app_save_settings(app); ui_update_settings(app); return; }
        else if (row == 3) { app->config.max_paused_apps = app->config.max_paused_apps % 6 + 1; app_save_settings(app); ui_update_settings(app); return; }
        else if (row == 4) { app->config.low_power = !app->config.low_power; app_save_settings(app); ui_update_settings(app); return; }
        else if (row == 5 || row == 6 || row == 7 || row == 8) {
            char line[300];
            snprintf(line, sizeof(line), "%s：%s", t, v);
            ui_toast(app, line);
            return;
        }
        app_save_settings(app);
        app_rebuild(app);
        return;
    }
    if (app->settings_cat == 3) {
        if (row == 0) { app->config.swap_ab = !app->config.swap_ab; app_save_settings(app); ui_update_settings(app); }
        else if (row == 1) { app->config.swap_xy = !app->config.swap_xy; app_save_settings(app); ui_update_settings(app); }
        else if (row == 2) { app->config.swap_ps = !app->config.swap_ps; app_save_settings(app); ui_update_settings(app); }
        else if (row == 3 || row == 4) {
            app->modal = MODAL_GAMEPAD;
            ui_build_modal(app);
        } else if (row == 5) {
            app_settings_open_submenu(app, CHOICE_GAMEPAD_PROFILE,
                                      "手柄预设", 0);
        } else if (row == 6) {
            app->config.custom_mapping = false;
            app->config.map_confirm = app->config.map_cancel = -1;
            app->config.map_menu1 = app->config.map_menu2 = -1;
            app->config.swap_ab = app->config.swap_xy = false;
            app->config.swap_ps = false;
            app_save_settings(app);
            ui_update_settings(app);
            ui_toast(app, "已恢复默认按键");
        }
        return;
    }
}

static void app_cycle_entry_scale(AppEntry *a, int dir)
{
    if (!a) return;
    int steps[16];
    int sn = app_ui_scale_values(steps, 16, 200);
    int avail[17];
    int n = 0;
    avail[n++] = 0;
    for (int i = sn - 1; i >= 0; i--) avail[n++] = steps[i];
    int idx = 0;
    if (a->scale >= 100) {
        for (int i = 1; i < n; i++) {
            if (avail[i] == a->scale) { idx = i; break; }
        }
    }
    idx = (idx + dir + n) % n;
    a->scale = avail[idx];
}

static void app_cycle_app_scale(App *app, int dir)
{
    int steps[16];
    int sn = app_ui_scale_values(steps, 16, 200);
    int avail[17];
    int n = 0;
    avail[n++] = 0;
    for (int i = sn - 1; i >= 0; i--) avail[n++] = steps[i];
    int idx = 0;
    if (app->config.app_scale >= 100) {
        for (int i = 1; i < n; i++) {
            if (avail[i] == app->config.app_scale) { idx = i; break; }
        }
    }
    idx = (idx + dir + n) % n;
    app->config.app_scale = avail[idx];
    app_save_settings(app);
    app_apply_system_scale(app);
}

void app_settings_adjust(App *app, int row, int dir)
{
    int kind = 0;
    char t[256], v[512];
    if (!app_settings_row_info(app, row, t, sizeof(t), v, sizeof(v), &kind)) return;
    if (kind == 4) {
        if (app->settings_cat == 11) {
            if (!app->jl.supported) {
                ui_toast(app, "当前设备不支持摇杆灯");
                return;
            }
            if (jl_row_id(app, row) != JL_ROW_BRIGHTNESS) return;
            bool ok = app_jl_adjust_brightness(app, dir * 5);
            if (!ok)
                ui_toast(app, app->jl.error[0] ? app->jl.error : "亮度调整失败");
            else
                ui_update_settings(app);
            return;
        }
        if (app->settings_cat == 2) {
            int r = settings_row_internal(2, row);
            if (r == 25) {
                int cur = system_brightness_get();
                if (cur >= 0) {
                    int next = cur + dir * 5;
                    if (next < 1) next = 1;
                    if (next > 100) next = 100;
                    app_brightness_set(app, next);
                }
            }
            return;
        }
        if (app->settings_cat == 9) {
            int arg = 0;
            if (power_row_desc(app, row, &arg) != PWR_ROW_FAN_SPEED) return;
            if (!app->fan.available) {
                ui_toast(app, "风扇控制不可用");
                return;
            }
            int next = app->fan.percent + dir * 5;
            if (next < 5) next = 5;
            if (next > 100) next = 100;
            app_control_set_fan(app, next);
            return;
        }
        if (app->settings_cat == 10) {
            if (row == 0) {
                if (!app->sysvol.available) system_volume_poll(&app->sysvol);
                if (!app->sysvol.available) {
                    ui_toast(app, "系统音量不可用（需要 PipeWire / wpctl）");
                    return;
                }
                app_control_volume(app, dir * 5);
                return;
            }
            if (row == 3) {
                app->config.volume += dir * 5;
                if (app->config.volume < 0) app->config.volume = 0;
                if (app->config.volume > 100) app->config.volume = 100;
                audio_set_volume(app->config.volume);
                app_save_settings(app);
                ui_update_settings(app);
                return;
            }
            const AudioNode *src = NULL;
            if (row == 6) {
                for (int i = 0; i < app->audio.source_count; i++)
                    if (app->audio.sources[i].is_default) {
                        src = &app->audio.sources[i];
                        break;
                    }
                if (!src && app->audio.source_count > 0)
                    src = &app->audio.sources[0];
                if (!src) {
                    ui_toast(app, "未找到音频输入设备");
                    return;
                }
                app_control_audio_node_step(app, src->id, src->percent, dir * 5);
                return;
            }
            if (row >= 8) {
                int ai = row - 8;
                if (ai >= 0 && ai < app->audio.app_count && ai < 24) {
                    const AudioNode *an = &app->audio.apps[ai];
                    app_control_audio_node_step(app, an->id, an->percent,
                                                dir * 5);
                }
                return;
            }
        }
        return;
    }
    if (app->settings_cat == 2) {
        row = settings_row_internal(2, row);
        if (row < 0) return;
    }
    if (app->settings_cat == 5 && row == 0) {
        app_set_language(app, app->config.language == 1 ? 0 : 1);
        return;
    }
    if (app->settings_cat == 5 && row == 3) {
        app_toggle_ntp(app);
        return;
    }
    if (app->settings_cat == 2) {
        if (row == 4) { app_cycle_refresh(app, dir); return; }
        if (row == 11) { app_cycle_render_scale(app, dir); return; }
        if (row == 3) {
            app_cycle_app_scale(app, dir);
            app_rebuild(app);
            return;
        }
        if (row == 16) {
            app->config.glass_opacity += dir * 5;
            if (app->config.glass_opacity < 20) app->config.glass_opacity = 20;
            if (app->config.glass_opacity > 100) app->config.glass_opacity = 100;
            app_save_settings(app);
            app_rebuild(app);
            return;
        }
        if (row == 17) {
            app->config.bg_dim += dir * 5;
            if (app->config.bg_dim < 0) app->config.bg_dim = 0;
            if (app->config.bg_dim > 100) app->config.bg_dim = 100;
            app_save_settings(app);
            app_rebuild(app);
            return;
        }
        if (row == 18) {
            app->config.glass_tint = (app->config.glass_tint + dir + 6) % 6;
            app_save_settings(app);
            app_rebuild(app);
            return;
        }
        if (row == 19) {
            app->config.glass_outline = !app->config.glass_outline;
            app_save_settings(app);
            app_rebuild(app);
            return;
        }
        if (row == 20) {
            app->config.focus_gradient = (app->config.focus_gradient + dir + 5) % 5;
            app_save_settings(app);
            ui_update_settings(app);
            return;
        }
        if (row == 21) {
            app->config.icon_border = (app->config.icon_border + dir + 3) % 3;
            app_save_settings(app);
            app_rebuild(app);
            return;
        }
    }
    if (kind == 2) {
        if (app->settings_cat == 0 && row == 6)
            app->config.scan_on_start = !app->config.scan_on_start;
        else if (app->settings_cat == 2 && row == 6)
            app->config.show_cover_panel = !app->config.show_cover_panel;
        else if (app->settings_cat == 2 && row == 9)
            app->config.reduce_motion = !app->config.reduce_motion;
        else if (app->settings_cat == 2 && row == 10) {
            backend_toggle_fullscreen(&app->backend);
            app_rebuild(app);
            return;
        }
        else if (app->settings_cat == 2 && row == 14) {
            app->config.low_power = !app->config.low_power;
            app_save_settings(app);
            app_rebuild(app);
            return;
        }
        else if (app->settings_cat == 3 && row == 0)
            app->config.swap_ab = !app->config.swap_ab;
        else if (app->settings_cat == 3 && row == 1)
            app->config.swap_xy = !app->config.swap_xy;
        else if (app->settings_cat == 3 && row == 2)
            app->config.swap_ps = !app->config.swap_ps;
        else if (app->settings_cat == 4 && row == 4)
            app->config.low_power = !app->config.low_power;
        app_save_settings(app);
        app_rebuild(app);
        return;
    }
    if (app->settings_cat == 2 && row == 2) {
        /* Auto first, then descending so Right from Auto increases (or keeps)
         * the effective size instead of jumping to the smallest value. */
        int steps[16];
        int max = app_ui_scale_max(app);
        int sn = app_ui_scale_values(steps, 16, max);
        int avail[17];
        int n = 0;
        avail[n++] = 0;
        for (int i = sn - 1; i >= 0; i--) avail[n++] = steps[i];
        int idx = 0;
        if (!app->config.ui_scale_auto) {
            for (int i = 1; i < n; i++) {
                if (avail[i] == app->config.ui_scale) { idx = i; break; }
            }
        }
        idx = (idx + dir + n) % n;
        if (avail[idx] == 0) {
            app->config.ui_scale_auto = true;
        } else {
            app->config.ui_scale_auto = false;
            app->config.ui_scale = avail[idx];
        }
        app_save_settings(app);
        app_apply_system_scale(app);
        app_rebuild(app);
        return;
    }
    if (app->settings_cat == 2 && row == 0) {
        int n = theme_layout_count() + 1;
        int idx = 0;
        if (app->config.layout_name[0]) {
            for (int i = 0; i < n - 1; i++) {
                if (strcmp(theme_layout_name(i), app->config.layout_name) == 0) {
                    idx = i + 1;
                    break;
                }
            }
        }
        idx = (idx + dir + n) % n;
        if (idx == 0) app->config.layout_name[0] = '\0';
        else snprintf(app->config.layout_name, sizeof(app->config.layout_name),
                      "%s", theme_layout_name(idx - 1));
        app_save_settings(app);
        app_apply_theme_style(app);
        app_rebuild(app);
        return;
    }
    if (app->settings_cat == 2 && row == 5) {
        int vals[] = {0, 4, 5, 6, 7, 8};
        int idx = 0;
        for (int i = 0; i < 6; i++) if (vals[i] == app->grid_columns) idx = i;
        idx = (idx + dir + 6) % 6;
        app->grid_columns = vals[idx];
        app->config.grid_columns = vals[idx];
        app_save_settings(app);
        app_rebuild(app);
        return;
    }
    if (app->settings_cat == 4 && (row == 2 || row == 3)) {
        if (row == 2) app->config.app_mode = (app->config.app_mode + dir + 3) % 3;
        else {
            app->config.max_paused_apps += dir;
            if (app->config.max_paused_apps < 1) app->config.max_paused_apps = 6;
            if (app->config.max_paused_apps > 6) app->config.max_paused_apps = 1;
        }
        app_save_settings(app);
        app_rebuild(app);
        return;
    }
    if (app->settings_cat == 2 && row == 1) {
        int allowed = theme_allowed_count();
        if (allowed > 0) {
            bool auto_ok = theme_auto_choice_available();
            int total = allowed + (auto_ok ? 1 : 0);
            int cur;
            if (auto_ok && app->config.theme_auto) {
                cur = 0;
            } else {
                cur = theme_allowed_index_of(app_theme_preset(app));
                if (cur < 0) cur = 0;
                cur += auto_ok ? 1 : 0;
            }
            cur = (cur + dir + total) % total;
            if (auto_ok && cur == 0) {
                app->config.theme_auto = true;
            } else {
                int idx = cur - (auto_ok ? 1 : 0);
                if (idx < 0) idx = 0;
                app->config.theme_auto = false;
                app->config.theme = theme_allowed_preset(idx);
            }
            app->config.theme_name[0] = '\0';
        } else {
            int n = theme_builtin_count() + 1;
            int idx = app->config.theme_auto ? 0 : app->config.theme + 1;
            idx = (idx + dir + n) % n;
            if (idx == 0) app->config.theme_auto = true;
            else {
                app->config.theme_auto = false;
                app->config.theme = idx - 1;
            }
        }
        app_save_settings(app);
        app_apply_theme(app, true);
    }
}

/* ── Menu ─────────────────────────────────────────────────────────────────── */

static Game *menu_game_selected(App *app)
{
    if (!app || !app->menu_game_id[0]) return NULL;
    return library_find_game(&app->library, app->menu_game_id);
}

void app_open_game_menu(App *app, Game *game)
{
    if (!app) return;
    if (!game) { ui_toast(app, "没有可操作的游戏"); return; }
    snprintf(app->menu_game_id, sizeof(app->menu_game_id), "%s", game->id);
    app->modal = MODAL_MENU;
    app->menu_focus = 0;
    ui_build_modal(app);
}

void app_open_tool_menu(App *app)
{
    if (!app) return;
    app->menu_game_id[0] = '\0';
    app->modal = MODAL_MENU;
    app->menu_focus = 0;
    ui_build_modal(app);
}

Game *app_home_game_at_focus(App *app)
{
    if (!app) return NULL;
    const LayoutPlugin *plugin = layout_find(theme_style()->layout);
    if (plugin && plugin->focused_game) return plugin->focused_game(app);
    return NULL;
}

void app_home_sidebar_preview(App *app, int index)
{
    preview_side_page(app, index);
}

void app_home_sidebar_preview_cancel(void)
{
    side_preview_cancel();
}

static void app_home_clamp(App *app)
{
    if (!app) return;
    const LayoutPlugin *plugin = layout_find(theme_style()->layout);
    if (plugin && plugin->clamp) plugin->clamp(app);
}

static bool app_layout_engine_active(const char *engine)
{
    const ThemeStyle *st = theme_style();
    if (!st) return false;
    const char *id = st->layout;
    if (id && strcmp(id, "game_desktop") == 0) return false;
    if (id && strcmp(id, "switch_home") == 0)
        return strcmp(engine, "switch") == 0;
    if (id && strcmp(id, "iisu_home") == 0)
        return strcmp(engine, "iisu") == 0;
    const char *e = st->layout_ui.home_engine;
    if (e && *e) return strcmp(e, engine) == 0;
    return (!id || !*id) && strcmp(engine, "iisu") == 0;
}

static bool app_layout_is_iisu(void)
{
    return app_layout_engine_active("iisu");
}

static bool app_layout_is_switch(void)
{
    return app_layout_engine_active("switch");
}

void app_menu_labels(App *app, const char **labels, MenuAction *actions, int *count)
{
    int n = 0;
    if (app->menu_game_id[0]) {
        Game *g = menu_game_selected(app);
        if (g) {
            if (app->screen == SCREEN_HOME && app_layout_is_iisu()) {
                labels[n] = "移动图标"; actions[n++] = MENU_MOVE_HOME_ICON;
            }
            labels[n] = "开始游戏"; actions[n++] = MENU_GAME_LAUNCH;
            labels[n] = "调整模拟器核心…"; actions[n++] = MENU_GAME_CORE;
            if (app_layout_is_iisu()) {
                labels[n] = "图标大小…"; actions[n++] = MENU_GAME_ICON_SIZE;
            }
            labels[n] = g->fixed ? "从主页移除" : "固定到主页";
            actions[n++] = MENU_FIX;
            labels[n] = g->favorite ? "取消收藏" : "收藏";
            actions[n++] = MENU_GAME_FAVORITE;
            labels[n] = "编辑启动命令…"; actions[n++] = MENU_GAME_COMMAND;
            *count = n;
            return;
        }
        app->menu_game_id[0] = '\0';
    }
    if (app->screen == SCREEN_HOME ||
        ((app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES) &&
         app_layout_is_iisu())) {
        labels[n] = "搜索游戏"; actions[n++] = MENU_SEARCH;
        labels[n] = "立即扫描游戏库"; actions[n++] = MENU_SCAN;
        labels[n] = "添加游戏目录"; actions[n++] = MENU_ADD_ROOT;
        if (app->screen == SCREEN_HOME) {
            labels[n] = "排序与筛选"; actions[n++] = MENU_SORT;
        } else {
            labels[n] = "排序"; actions[n++] = MENU_SORT;
            labels[n] = "筛选"; actions[n++] = MENU_FILTER;
        }
        labels[n] = "切换主题"; actions[n++] = MENU_THEME;
        labels[n] = "前端设置"; actions[n++] = MENU_SETTINGS;
        labels[n] = "文件管理器"; actions[n++] = MENU_FILES;
        labels[n] = "操作帮助"; actions[n++] = MENU_HELP;
        labels[n] = "退出应用"; actions[n++] = MENU_QUIT;
    } else if (app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES || app->screen == SCREEN_RECENT) {
        Game *sel = app_selected_game(app);
        labels[n] = "搜索游戏"; actions[n++] = MENU_SEARCH;
        labels[n] = "立即扫描游戏库"; actions[n++] = MENU_SCAN;
        labels[n] = sel && sel->fixed ? "从主页移除" : "固定到主页";
        actions[n++] = MENU_FIX;
        labels[n] = "排序"; actions[n++] = MENU_SORT;
        labels[n] = "筛选"; actions[n++] = MENU_FILTER;
        labels[n] = "切换主题"; actions[n++] = MENU_THEME;
        labels[n] = "文件管理器"; actions[n++] = MENU_FILES;
        labels[n] = "操作帮助"; actions[n++] = MENU_HELP;
        labels[n] = "返回游戏库"; actions[n++] = MENU_BACK;
        labels[n] = "退出应用"; actions[n++] = MENU_QUIT;
    } else if (app->screen == SCREEN_APPS) {
        labels[n] = "添加应用"; actions[n++] = MENU_ADD_APP;
        labels[n] = "扫描桌面应用"; actions[n++] = MENU_IMPORT_DESKTOP;
        labels[n] = "第三方应用缩放（全局）"; actions[n++] = MENU_APP_SCALE;
        labels[n] = "切换主题"; actions[n++] = MENU_THEME;
        labels[n] = "文件管理器"; actions[n++] = MENU_FILES;
        labels[n] = "操作帮助"; actions[n++] = MENU_HELP;
        labels[n] = "返回游戏库"; actions[n++] = MENU_BACK;
        labels[n] = "退出应用"; actions[n++] = MENU_QUIT;
    } else if (app->screen == SCREEN_FILES) {
        bool has_sel = !app->files_on_sidebar && app->files_focus >= 0 &&
                       app->files_focus < app->files_list.count;
        FsEntry *sel = has_sel ? &app->files_list.items[app->files_focus] : NULL;
        bool is_dir = sel && sel->is_dir;
        bool is_archive = sel && !sel->is_dir && files_is_archive(sel->name);
        char fav_path[PATH_MAX];
        bool has_fav_path = app_files_favorite_path(app, fav_path, sizeof(fav_path));
        bool is_fav = has_fav_path && app_files_favorite_contains(fav_path);
        bool fav_current = !app->files_on_sidebar && (!sel || !is_dir);

        labels[n] = is_fav ? (fav_current ? "取消收藏当前文件夹" : "从收藏移除")
                           : (fav_current ? "收藏当前文件夹" : "添加到收藏");
        actions[n++] = MENU_FILE_FAVORITE;
        if (sel && !is_dir) {
            labels[n] = "打开"; actions[n++] = MENU_FILE_OPEN;
            labels[n] = "打开方式..."; actions[n++] = MENU_FILE_OPEN_WITH;
            if (is_archive) {
                labels[n] = "解压到此处"; actions[n++] = MENU_FILE_EXTRACT;
            }
        }
        if (sel) {
            labels[n] = "压缩..."; actions[n++] = MENU_FILE_COMPRESS;
            labels[n] = "重命名"; actions[n++] = MENU_FILE_RENAME;
            labels[n] = "复制"; actions[n++] = MENU_FILE_COPY;
            labels[n] = "剪切"; actions[n++] = MENU_FILE_CUT;
        }
        labels[n] = "粘贴"; actions[n++] = MENU_FILE_PASTE;
        if (sel) {
            labels[n] = "移到回收站"; actions[n++] = MENU_FILE_TRASH;
            labels[n] = "永久删除"; actions[n++] = MENU_FILE_DELETE;
        }
        labels[n] = "新建文件夹"; actions[n++] = MENU_FILE_NEW;
        labels[n] = "新建文本文件"; actions[n++] = MENU_FILE_NEW_TEXT;
        labels[n] = "共享…"; actions[n++] = MENU_FILE_SHARE;
        if (sel) {
            labels[n] = "属性"; actions[n++] = MENU_FILE_PROPERTIES;
        }
    } else {
        labels[n] = "立即扫描游戏库"; actions[n++] = MENU_SCAN;
        labels[n] = "添加游戏目录"; actions[n++] = MENU_ADD_ROOT;
        labels[n] = "切换主题"; actions[n++] = MENU_THEME;
        labels[n] = "文件管理器"; actions[n++] = MENU_FILES;
        labels[n] = "操作帮助"; actions[n++] = MENU_HELP;
        labels[n] = "退出应用"; actions[n++] = MENU_QUIT;
    }
    *count = n;
}

void app_run_menu_action(App *app, MenuAction action)
{
    Game *game = menu_game_selected(app);
    app_close_modal(app);
    if (action >= MENU_FILE_NEW && action <= MENU_FILE_PROPERTIES) {
        app_files_menu_action(app, action);
        return;
    }
    if (action == MENU_GAME_LAUNCH) {
        if (game) app_launch_game(app, game);
        return;
    }
    if (action == MENU_GAME_CORE) {
        if (game) app_open_core_picker(app, game->platform_id, false, NULL);
        return;
    }
    if (action == MENU_GAME_ICON_SIZE) {
        if (game) {
            snprintf(app->choice_game_id, sizeof(app->choice_game_id), "%s",
                     game->id);
            app_open_choice(app, CHOICE_ICON_SIZE, "图标大小");
        }
        return;
    }
    if (action == MENU_GAME_FAVORITE) {
        if (game) app_toggle_favorite(app, game);
        return;
    }
    if (action == MENU_GAME_COMMAND) {
        if (game) app_open_text(app, TEXT_GAME_COMMAND, 0, "游戏启动命令",
                                game->command,
                                "留空则使用平台默认命令。%ROM% 表示游戏路径。");
        return;
    }
    if (action == MENU_MOVE_HOME_ICON) {
        layout_home_ii_move_start(app);
        return;
    }
    if (action == MENU_GAME_DETAIL) {
        if (game) {
            snprintf(app->selected_game_id, sizeof(app->selected_game_id), "%s", game->id);
            app->modal = MODAL_DETAIL;
            ui_build_modal(app);
        }
        return;
    }
    if (action == MENU_SEARCH) {
        app->modal = MODAL_SEARCH;
        app->search_buf[0] = '\0';
        app->search_focus = 0;
        ui_set_input_active(true);
        ui_build_modal(app);
    } else if (action == MENU_SCAN) app_rescan(app);
    else if (action == MENU_ADD_ROOT) app_open_rom_dir_picker(app);
    else if (action == MENU_FIX) {
        Game *g = game ? game : app_selected_game(app);
        if (g) app_toggle_fixed(app, g);
    }
    else if (action == MENU_SORT) app_open_choice(app, CHOICE_SORT, "排序方式");
    else if (action == MENU_FILTER) app_open_choice(app, CHOICE_FILTER, "筛选游戏");
    else if (action == MENU_THEME) app_open_choice(app, CHOICE_THEME, "选择主题");
    else if (action == MENU_APP_SCALE) app_open_choice(app, CHOICE_APP_SCALE, "第三方应用缩放（全局）");
    else if (action == MENU_SETTINGS) {
        if (app->screen == SCREEN_SETTINGS) app_goto_screen(app, SCREEN_HOME);
        else app_goto_screen(app, SCREEN_SETTINGS);
    } else if (action == MENU_ADD_APP) {
        int idx = apps_add(&app->apps, "新应用", "true");
        if (idx >= 0) {
            app_set_app_category(app, "all");
            app->app_focus = app->app_filter_count > 0 ? app->app_filter_count - 1 : 0;
            app_open_app_editor(app, idx);
        }
    } else if (action == MENU_FILES) {
        if (app_files_available()) {
            app_goto_screen(app, SCREEN_FILES);
            return;
        }
        const char *env = getenv("TAIJI_FILES_BIN");
        char *path = env && *env ? xstrdup(env)
                                 : xstrdup("/usr/libexec/taiji/taiji-files");
        if (access(path, X_OK) == 0) {
            const char *argv[] = {path, "--mode", "manager", NULL};
            spawn_detached(argv);
        } else {
            ui_toast(app, "文件管理器未安装");
        }
        free(path);
    } else if (action == MENU_IMPORT_DESKTOP) {
        app_desktop_scan_start(app, true);
        ui_toast(app, "正在扫描桌面应用...");
    } else if (action == MENU_BACK) {
        app_goto_screen(app, SCREEN_HOME);
    } else if (action == MENU_HELP) {
        app->modal = MODAL_HELP;
        ui_build_modal(app);
    } else if (action == MENU_QUIT) {
        app_open_confirm(app, CONFIRM_QUIT, 0, "退出太极？", "游戏进度会先保存，随后返回桌面。");
    }
}

/* ── Scan ─────────────────────────────────────────────────────────────────── */

static void scan_progress(void *ud, const char *message, int percent)
{
    (void)ud; (void)message; (void)percent;
}

static void *library_scan_worker(void *ud)
{
    App *app = ud;
    app->scan_ok = library_scan(&app->scan_result, &app->config,
                                scan_progress, app);
    app->scan_done = true;
    return NULL;
}

void app_rescan(App *app)
{
    if (app->scan_running) return;
    library_init(&app->scan_result);
    app->scan_running = true;
    app->scan_done = false;
    app->scan_ok = false;
    app->modal = MODAL_SCAN;
    app->scan_pending = false;
    if (pthread_create(&app->scan_thread, NULL, library_scan_worker, app) != 0) {
        app->scan_running = false;
        library_free(&app->scan_result);
        app->modal = MODAL_NONE;
        ui_toast(app, "无法启动扫描");
        return;
    }
    ui_build_modal(app);
}

void app_start_background_scan(App *app)
{
    if (!app || app->scan_running) return;
    library_init(&app->scan_result);
    app->scan_running = true;
    app->scan_done = false;
    app->scan_ok = false;
    app->scan_background = true;
    if (pthread_create(&app->scan_thread, NULL, library_scan_worker, app) != 0) {
        app->scan_running = false;
        app->scan_background = false;
        library_free(&app->scan_result);
    }
}

static void *desktop_scan_worker(void *ud)
{
    App *app = ud;
    DesktopImportStats st = desktop_import_apps(&app->desktop_scan_result);
    app->desktop_added = st.added;
    app->desktop_updated = st.updated;
    app->desktop_removed = st.removed;
    app->desktop_scan_done = true;
    return NULL;
}

static void app_desktop_scan_start(App *app, bool notify)
{
    if (app->desktop_scan_running) return;
    app->desktop_scan_result = app->apps;
    app->desktop_scan_notify = notify;
    app->desktop_added = app->desktop_updated = app->desktop_removed = 0;
    app->desktop_scan_done = false;
    app->desktop_scan_running = true;
    if (pthread_create(&app->desktop_scan_thread, NULL,
                       desktop_scan_worker, app) != 0) {
        app->desktop_scan_running = false;
        app->desktop_scan_done = false;
    }
}

static void app_desktop_scan_poll(App *app)
{
    if (!app->desktop_scan_running || !app->desktop_scan_done) return;
    pthread_join(app->desktop_scan_thread, NULL);
    app->desktop_scan_running = false;
    app->desktop_scan_done = false;
    app->apps = app->desktop_scan_result;
    memset(&app->desktop_scan_result, 0, sizeof(app->desktop_scan_result));
    int added = app->desktop_added;
    int updated = app->desktop_updated;
    int removed = app->desktop_removed;
    if (!added && !updated && !removed) {
        if (app->desktop_scan_notify)
            ui_toast(app, "没有发现新的桌面应用");
        app->desktop_recheck_at = lv_tick_get() + 3000;
        return;
    }
    app_filter_apps(app);
    ui_invalidate_all();
    if (app->screen == SCREEN_APPS && app->modal == MODAL_NONE) {
        if (app->app_focus >= app->app_filter_count)
            app->app_focus = app->app_filter_count > 0 ?
                             app->app_filter_count - 1 : 0;
        app->app_badge = false;
        app->apps_refresh_pending = false;
        app_rebuild(app);
        ui_update_app_badge(app);
    } else if (added || updated) {
        app->app_badge = true;
        if (app->screen == SCREEN_APPS)
            app->apps_refresh_pending = true;
        ui_update_app_badge(app);
    }
    if (app->desktop_scan_notify) {
        char msg[160];
        snprintf(msg, sizeof(msg), "桌面应用：新增 %d / 更新 %d / 删除 %d",
                 added, updated, removed);
        ui_toast(app, msg);
    }
    app->desktop_recheck_at = lv_tick_get() + 3000;
}

static void app_scan_poll(App *app)
{
    if (!app->scan_running || !app->scan_done) return;
    pthread_join(app->scan_thread, NULL);
    app->scan_running = false;
    app->scan_done = false;
    bool background = app->scan_background;
    app->scan_background = false;
    /* The scan runs into a fresh library, so merge user state from the
     * currently visible library before replacing it.  Without this every
     * rescan (including importing a media library) wiped favourites,
     * play counts and per-game launch overrides. */
    for (int i = 0; i < app->scan_result.game_count; i++) {
        Game *ng = &app->scan_result.games[i];
        for (int j = 0; j < app->library.game_count; j++) {
            Game *og = &app->library.games[j];
            if (!og->rom_path || !ng->rom_path ||
                strcmp(og->rom_path, ng->rom_path) != 0) continue;
            ng->favorite = og->favorite;
            ng->fixed = og->fixed;
            ng->icon_size = og->icon_size;
            if (ng->cover_aspect <= 0.0f && og->cover_aspect > 0.0f &&
                ng->cover_path && og->cover_path &&
                strcmp(ng->cover_path, og->cover_path) == 0)
                ng->cover_aspect = og->cover_aspect;
            ng->hidden = og->hidden;
            ng->last_played = og->last_played;
            ng->play_count = og->play_count;
            ng->play_seconds = og->play_seconds;
            free(ng->command);
            ng->command = xstrdup(og->command ? og->command : "");
            break;
        }
    }
    library_free(&app->library);
    app->library = app->scan_result;
    memset(&app->scan_result, 0, sizeof(app->scan_result));
    library_save_cache(&app->library);
    ui_glass_home_invalidate();
    if (app->modal == MODAL_SCAN) {
        app->modal = MODAL_NONE;
        ui_close_modal_visual(app);
        /* The scan sheet is drawn by the taiji-dialog layer; closing the
         * in-app model alone left the compositor dialog up forever. */
        dialog_overlay_send("hide");
    }
    clamp_after_scan(app);
    ui_invalidate_all();
    app_rebuild(app);
    char msg[256];
    if (i18n_language() == 1)
        snprintf(msg, sizeof(msg), "%s / %d platforms / %d games",
                 background ? "Library updated" : "Scan complete",
                 app->library.platform_count, app->library.game_count);
    else
        snprintf(msg, sizeof(msg), "%s / %d 个平台 / %d 个游戏",
                 background ? "游戏库已更新" : "扫描完成",
                 app->library.platform_count, app->library.game_count);
    ui_toast(app, msg);
}

/* ── Text edit helpers ────────────────────────────────────────────────────── */

static void utf8_pop(char *s)
{
    size_t n = strlen(s);
    if (n == 0) return;
    size_t i = n - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    s[i] = '\0';
}

static void text_append(App *app, const char *text)
{
    size_t cur = strlen(app->input_buf);
    size_t add = strlen(text);
    if (cur + add >= sizeof(app->input_buf)) add = sizeof(app->input_buf) - cur - 1;
    memcpy(app->input_buf + cur, text, add);
    app->input_buf[cur + add] = '\0';
    app->input_cursor = (int)strlen(app->input_buf);
}

static bool parse_hhmm(const char *s, int *out)
{
    int h = 0, m = 0;
    char tail = 0;
    if (!s || sscanf(s, "%d:%d%c", &h, &m, &tail) != 2) return false;
    if (h < 0 || h > 23 || m < 0 || m > 59) return false;
    *out = h * 60 + m;
    return true;
}

static void finish_text(App *app)
{
    if (app->text_purpose == TEXT_EDITOR_LINE) {
        int idx = app->modal_arg;
        editor_set_line(app, idx, app->input_buf);
        app->editor.focus = idx;
        app->editor.col = (int)strlen(app->input_buf);
        app->editor.want_col = app->editor.col;
        app->modal = MODAL_NONE;
        app->modal_closing = false;
        ui_set_input_active(false);
        ui_close_modal_visual(app);
        app_rebuild(app);
        editor_edit_line(app, idx + 1);
        return;
    }
    if (app->text_purpose == TEXT_ROOT) {
        char *abs = path_absolute(app->input_buf);
        if (!dir_exists(abs)) {
            ui_toast(app, "目录不存在，请检查路径");
            free(abs);
            return;
        }
        config_add_root(&app->config, abs);
        free(abs);
        app_save_settings(app);
        app_close_modal(app);
        ui_toast(app, "目录已添加，正在扫描...");
        app_rescan(app);
    } else if (app->text_purpose == TEXT_MEDIA_DIR) {
        char *abs = path_absolute(app->input_buf);
        if (!dir_exists(abs)) {
            ui_toast(app, "目录不存在，请检查路径");
            free(abs);
            return;
        }
        free(app->config.media_dir);
        app->config.media_dir = abs;
        app_save_settings(app);
        app_close_modal(app);
        ui_toast(app, "媒体库已导入，正在刷新封面...");
        app_rescan(app);
    } else if (app->text_purpose == TEXT_WALLPAPER) {
        char *abs = path_absolute(app->input_buf);
        if (!abs || !file_exists(abs) || !util_is_image_path(abs)) {
            free(abs);
            ui_toast(app, "图片不存在或格式不支持");
            return;
        }
        char **slot = app->wallpaper_lock ? &app->config.lock_wallpaper_path
                                          : &app->config.wallpaper_path;
        free(*slot);
        *slot = abs;
        app_save_settings(app);
        app_close_modal(app);
        ui_toast(app, "壁纸已更新");
        app_rebuild(app);
    } else if (app->text_purpose == TEXT_AVATAR) {
        char *abs = path_absolute(app->input_buf);
        if (!abs || !file_exists(abs) || !util_is_image_path(abs)) {
            free(abs);
            ui_toast(app, "图片不存在或格式不支持");
            return;
        }
        app_close_modal(app);
        app_apply_avatar_file(app, abs);
        free(abs);
    } else if (app->text_purpose == TEXT_FILE_NAME) {
        app_files_text_done(app);
        return;
    } else if (app->text_purpose >= TEXT_SMB_HOST &&
               app->text_purpose <= TEXT_SMB_PASS) {
        app_files_smb_text_done(app);
        return;
    } else if (app->text_purpose == TEXT_SMB_SHARE_PATH ||
               app->text_purpose == TEXT_SMB_SHARE_NAME) {
        app_files_share_text_done(app);
        return;
    } else if (app->text_purpose == TEXT_SMB_AUTH_USER ||
               app->text_purpose == TEXT_SMB_AUTH_PASS) {
        app_files_smb_auth_done(app);
        return;
    } else if (app->text_purpose == TEXT_OOBE_ROM) {
        app_oobe_rom_done(app);
        return;
    } else if (app->text_purpose == TEXT_COMMAND) {
        char pending[80];
        snprintf(pending, sizeof(pending), "%s", app->core_pending_game_id);
        if (app->modal_arg >= 0 && app->modal_arg < app->library.platform_count) {
            Platform *p = &app->library.platforms[app->modal_arg];
            config_set_command(&app->config, p->id, app->input_buf);
            app_save_settings(app);
            app_close_modal(app);
            app_rebuild(app);
            if (pending[0]) {
                Game *g = library_find_game(&app->library, pending);
                if (g) {
                    app_launch_game_now(app, g, NULL);
                    return;
                }
            }
            ui_toast(app, "启动命令已保存");
        } else app_close_modal(app);
    } else if (app->text_purpose == TEXT_GAME_COMMAND) {
        Game *g = library_find_game(&app->library, app->selected_game_id);
        if (g) {
            free(g->command);
            g->command = xstrdup(app->input_buf);
            library_save_cache(&app->library);
        }
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "游戏启动命令已保存");
    } else if (app->text_purpose == TEXT_WIFI_PASSWORD) {
        char ssid[128];
        snprintf(ssid, sizeof(ssid), "%s", app->wifi_connect_ssid);
        char password[2048];
        snprintf(password, sizeof(password), "%s", app->input_buf);
        app_close_modal(app);
        app_do_wifi_connect(app, ssid, password);
        return;
    } else if (app->text_purpose == TEXT_SSH_USER) {
        const char *raw = str_trim(app->input_buf);
        if (!ssh_user_valid(raw)) {
            ui_toast(app, "SSH 用户名格式无效");
            return;
        }
        struct passwd *pw = getpwnam(raw);
        if (!pw) {
            ui_toast(app, "该用户不存在");
            return;
        }
        if (pw->pw_uid != geteuid()) {
            ui_toast(app, "SSH 用户只能使用当前用户");
            return;
        }
        snprintf(app->config.ssh_user, sizeof(app->config.ssh_user), "%s", raw);
        app_save_settings(app);
        app_close_modal(app);
        ui_update_settings(app);
    } else if (app->text_purpose == TEXT_SSH_PORT) {
        const char *raw = str_trim(app->input_buf);
        char *end = NULL;
        long port = *raw ? strtol(raw, &end, 10) : 0;
        if (!*raw || !end || *end || port < 1 || port > 65535) {
            ui_toast(app, "端口范围应为 1-65535");
            return;
        }
        app->config.ssh_port = (int)port;
        app_save_settings(app);
        app_close_modal(app);
        ui_update_settings(app);
    } else if (app->text_purpose == TEXT_SSH_PASSWORD) {
        const char *raw = app->input_buf;
        if (strlen(raw) >= sizeof(app->config.ssh_password)) {
            ui_toast(app, "SSH 密码过长");
            return;
        }
        if (raw[0] && strpbrk(raw, "\n\r:")) {
            ui_toast(app, "SSH 密码不能包含换行或冒号");
            return;
        }
        if (raw[0]) {
            size_t rl = strlen(raw);
            if (raw[0] == ' ' || raw[0] == '\t' ||
                raw[rl - 1] == ' ' || raw[rl - 1] == '\t') {
                ui_toast(app, "SSH 密码不能以空格开头或结尾");
                return;
            }
        }
        snprintf(app->config.ssh_password, sizeof(app->config.ssh_password),
                 "%s", raw);
        app_save_settings(app);
        app_close_modal(app);
        ui_update_settings(app);
        ui_toast(app, raw[0] ? "SSH 密码已保存，启动 SSH 服务后生效"
                             : "SSH 密码已留空，可使用公钥登录");
    } else if (app->text_purpose == TEXT_ARMDECK_UPDATE_PATH) {
        const char *raw = str_trim(app->input_buf);
        bool valid = raw && raw[0] == '/';
        if (valid) {
            for (const unsigned char *p = (const unsigned char *)raw; *p; p++)
                if (*p < 0x20 || *p == 0x7f) { valid = false; break; }
        }
        if (valid && strstr(raw, "..")) valid = false;
        if (!valid || strlen(raw) >= sizeof(app->armdeck_update_scan_source)) {
            ui_toast(app, "路径必须为绝对路径，且不能包含 .. 或控制字符");
            return;
        }
        char pathbuf[512];
        snprintf(pathbuf, sizeof(pathbuf), "%s", raw);
        app_close_modal(app);
        if (app->screen == SCREEN_SETTINGS && app->settings_cat == 5)
            app->settings_submenu = CHOICE_UPDATE_CENTER;
        app_armdeck_update_scan_start(app, pathbuf);
    } else if (app->text_purpose == TEXT_JOYSTICK_PARAM) {
        const char *raw = str_trim(app->input_buf);
        int arg = app->modal_arg;
        bool ok = false;
        if (arg >= JL_TEXT_COLOR_STATIC) {
            ok = app_jl_set_color(app, arg - JL_TEXT_COLOR_STATIC, raw);
        } else {
            ok = app_jl_set_numeric(app, arg, raw);
        }
        if (!ok) {
            ui_toast(app, app->jl.error[0] ? app->jl.error : "参数无效");
            return;
        }
        app_close_modal(app);
        jl_feedback(app, true, "参数已更新");
    } else if (app->text_purpose == TEXT_JOYSTICK_PRESET) {
        const char *raw = str_trim(app->input_buf);
        if (!*raw) {
            ui_toast(app, "预设名称不能为空");
            return;
        }
        bool ok = app_jl_preset_save(app, raw);
        if (!ok) {
            ui_toast(app, app->jl.error[0] ? app->jl.error : "保存预设失败");
            return;
        }
        app_close_modal(app);
        jl_feedback(app, true, "预设已保存");
    } else if (app->text_purpose == TEXT_TIMEZONE) {
        const char *raw = str_trim(app->input_buf);
        if (!*raw) {
            app_close_modal(app);
            return;
        }
        char error[256] = {0};
        if (!system_timezone_set(raw, error, sizeof(error))) {
            ui_toast(app, error[0] ? error : "时区设置失败");
            return;
        }
        app_close_modal(app);
        app_rebuild(app);
        char msg[256];
        if (i18n_language() == 1)
            snprintf(msg, sizeof(msg), "Time zone set to %s", raw);
        else
            snprintf(msg, sizeof(msg), "时区已设置为 %s", raw);
        ui_toast(app, msg);
    } else if (app->text_purpose == TEXT_AUTO_DARK ||
               app->text_purpose == TEXT_AUTO_LIGHT) {
        const char *raw = str_trim(app->input_buf);
        int minutes = -1;
        if (*raw && !parse_hhmm(raw, &minutes)) {
            ui_toast(app, "时间格式应为 HH:MM");
            return;
        }
        bool dark = app->text_purpose == TEXT_AUTO_DARK;
        if (*raw) {
            if (dark) app->config.auto_dark_min = minutes;
            else app->config.auto_light_min = minutes;
            if (dark && app->config.auto_light_min < 0)
                app->config.auto_light_min = 7 * 60;
            if (!dark && app->config.auto_dark_min < 0)
                app->config.auto_dark_min = 20 * 60;
        } else {
            app->config.auto_dark_min = -1;
            app->config.auto_light_min = -1;
        }
        app_save_settings(app);
        app_close_modal(app);
        app_apply_theme(app, false);
        app_rebuild(app);
        ui_toast(app, app->config.auto_dark_min < 0 ?
                        "已恢复默认 19:00 / 07:00" : "自动切换时间已保存");
    } else if (app->text_purpose == TEXT_APP_NAME ||
               app->text_purpose == TEXT_APP_COMMAND ||
               app->text_purpose == TEXT_APP_ICON) {
        int idx = app->app_edit_index;
        if (idx >= 0 && idx < app->apps.count) {
            AppEntry *a = &app->apps.apps[idx];
            if (app->text_purpose == TEXT_APP_NAME) {
                snprintf(a->name, sizeof(a->name), "%.*s", (int)sizeof(a->name) - 1,
                         app->input_buf[0] ? app->input_buf : a->name);
            } else if (app->text_purpose == TEXT_APP_COMMAND) {
                snprintf(a->command, sizeof(a->command), "%.*s",
                         (int)sizeof(a->command) - 1, app->input_buf);
            } else {
                snprintf(a->icon, sizeof(a->icon), "%.*s",
                         (int)sizeof(a->icon) - 1, app->input_buf);
            }
            apps_save(&app->apps);
        }
        app_close_modal(app);
        app->modal = MODAL_APP;
        app->app_edit_from_text = true;
        ui_build_modal(app);
        /* app_rebuild() starts by cancelling any open modal, which closed the
         * editor we just reopened.  Refresh the grid in place instead. */
        ui_update_apps(app);
    }
}

/* ── Confirm execution ────────────────────────────────────────────────────── */

static void run_confirm(App *app)
{
    if (app->confirm_purpose == CONFIRM_QUIT) {
        app->backend.running = false;
        return;
    }
    if (app->confirm_purpose == CONFIRM_UPDATE_INSTALL) {
        app_close_modal(app);
        app_update_install_start(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_UPDATE_RESTART) {
        app_close_modal(app);
        app_update_restart_session(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_ARMDECK_UPDATE_INSTALL) {
        app_close_modal(app);
        app_armdeck_update_install_start(
            app, app->armdeck_update_pending_path,
            app->armdeck_update_pending_mode,
            app->armdeck_update_pending_version,
            app->armdeck_update_pending_online);
        return;
    }
    if (app->confirm_purpose == CONFIRM_ARMDECK_UPDATE_REBOOT) {
        app_close_modal(app);
        app_armdeck_update_reboot_start(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_ARMDECK_UPDATE_INFO) {
        app_close_modal(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_REMOVE_ROOT) {
        if (app->modal_arg >= 0 && app->modal_arg < app->config.root_count) {
            config_remove_root(&app->config, app->modal_arg);
            app_save_settings(app);
        }
        app->modal = MODAL_ROOTS;
        app->roots_focus = 0;
        ui_build_modal(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_RESCAN) {
        app_rescan(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_CLEAR_MEDIA) {
        app_close_modal(app);
        char *old_dir = app->config.media_dir ? xstrdup(app->config.media_dir) : NULL;
        if (app->config.media_dir) {
            free(app->config.media_dir);
            app->config.media_dir = xstrdup("");
        }
        app_save_settings(app);
        library_clear_media(&app->library, old_dir ? old_dir : "");
        free(old_dir);
        ui_glass_home_invalidate();
        if (app->screen == SCREEN_SETTINGS) app_rebuild(app);
        else app_rebuild(app);
        ui_toast(app, "媒体库已清空（仅清理数据库记录）");
        return;
    }
    if (app->confirm_purpose == CONFIRM_PRUNE_LIBRARY) {
        app_close_modal(app);
        library_clear_data(&app->library);
        app->home_focus = 0;
        app->game_focus = 0;
        app->game_page = 0;
        app->selected_game_id[0] = '\0';
        ui_glass_home_invalidate();
        clamp_after_scan(app);
        app_rebuild(app);
        ui_toast(app, "游戏库数据已清空（仅清理数据库记录）");
        return;
    }
    if (app->confirm_purpose == CONFIRM_EDITOR_DISCARD) {
        editor_leave(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_RERUN_OOBE) {
        app_close_modal(app);
        oobe_start(app, true);
        return;
    }
    if (app->confirm_purpose == CONFIRM_RESET_TAIJI) {
        app_close_modal(app);
        app_reset_settings(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_LOGOUT) {
        app_power_action(app, 3);
        return;
    }
    if (app->confirm_purpose == CONFIRM_RESET_MAP) {
        app->config.custom_mapping = false;
        app->config.swap_ab = app->config.swap_xy = false;
        app_save_settings(app);
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "已恢复默认按键");
        return;
    }
    if (app->confirm_purpose == CONFIRM_FILE_DELETE_PERM) {
        app_close_modal(app);
        app_files_delete_permanent(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_PASTE_OVERWRITE) {
        app_close_modal(app);
        app_files_paste_now(app);
        return;
    }
    if (app->confirm_purpose == CONFIRM_PAUSE_LIMIT) {
        if (app->pending_evict_id[0]) {
            const char *env = getenv("TAIJI_CLOSE_HELPER");
            char *path = env && *env ? xstrdup(env)
                                     : xstrdup("/usr/libexec/taiji/taiji-close-task");
            if (access(path, X_OK) == 0) {
                const char *argv[] = {path, app->pending_evict_id, NULL};
                spawn_detached(argv);
            }
            free(path);
        }
        AppEntry *entry = app->pending_app_id[0]
            ? apps_find(&app->apps, app->pending_app_id) : NULL;
        app->pending_app_id[0] = '\0';
        app->pending_evict_id[0] = '\0';
        dialog_overlay_send("hide");
        app->modal = MODAL_NONE;
        app->modal_closing = false;
        app->control_closing = false;
        ui_set_input_active(false);
        ui_close_modal_visual(app);
        if (entry) {
            for (int i = 0; i < app->app_filter_count; i++) {
                if (strcmp(app->apps.apps[app->app_filter[i]].id, entry->id) == 0) {
                    app->app_focus = i;
                    break;
                }
            }
            launch_external_entry(app, entry);
        } else {
            ui_toast(app, "没有找到待启动的应用");
        }
        return;
    }
    if (app->confirm_purpose == CONFIRM_DELETE_APP) {
        int idx = app->modal_arg;
        if (idx >= 0 && idx < app->apps.count) {
            char removed_id[sizeof(app->apps.apps[idx].id)];
            snprintf(removed_id, sizeof(removed_id), "%s", app->apps.apps[idx].id);
            apps_remove(&app->apps, idx);
            if (removed_id[0]) app_pinned_set(app, removed_id, false);
            app_filter_apps(app);
        }
        app->app_edit_index = -1;
        app->app_edit_from_home = false;
        app_close_modal(app);
        app_rebuild(app);
        ui_toast(app, "应用已删除");
    }
}

/* ── Modal input ──────────────────────────────────────────────────────────── */

static void search_open_selected(App *app)
{
    GameList list = library_query(&app->library, "all", SORT_NAME, FILTER_ALL, app->search_buf);
    if (list.count == 0) { game_list_free(&list); return; }
    int idx = app->search_focus;
    if (idx < 0) idx = 0;
    if (idx >= list.count) idx = list.count - 1;
    char id[80];
    snprintf(id, sizeof(id), "%s", list.items[idx]->id);
    game_list_free(&list);
    app_close_modal(app);
    app_open_game(app, id);
}

static void modal_text_input(App *app, InputAction action, const char *text)
{
    if (action == IN_TEXT && text) { text_append(app, text); ui_refresh_modal(app); return; }
    if (action == IN_BACKSPACE) { utf8_pop(app->input_buf); app->input_cursor = (int)strlen(app->input_buf); ui_refresh_modal(app); return; }
    if ((action == IN_Y || action == IN_START) &&
        app->text_purpose != TEXT_EDITOR_LINE && app_files_pick_supported(app)) {
        app_files_pick_start(app);
        return;
    }
    if (action == IN_CONFIRM) { finish_text(app); return; }
    if (action == IN_CANCEL) {
        if (app->text_purpose == TEXT_EDITOR_LINE) {
            editor_set_line(app, app->modal_arg, app->input_buf);
            app->editor.focus = app->modal_arg;
            app->editor.col = (int)strlen(app->input_buf);
            app->editor.want_col = app->editor.col;
            external_osk_hide(app);
            app->modal = MODAL_NONE;
            app->modal_closing = false;
            ui_set_input_active(false);
            ui_close_modal_visual(app);
            app_rebuild(app);
            return;
        }
        if ((app->text_purpose == TEXT_APP_NAME ||
             app->text_purpose == TEXT_APP_COMMAND ||
             app->text_purpose == TEXT_APP_ICON) &&
            app->app_edit_index >= 0 &&
            app->app_edit_index < app->apps.count) {
            /* B from an app-field edit cancels the text change but must
             * return to the app editor, not the app library. */
            app_close_modal(app);
            app->modal = MODAL_APP;
            ui_build_modal(app);
            return;
        }
        app_close_modal(app);
        return;
    }
}

static void modal_search_input(App *app, InputAction action, const char *text)
{
    if (action == IN_TEXT && text) {
        size_t cur = strlen(app->search_buf);
        size_t add = strlen(text);
        if (cur + add >= sizeof(app->search_buf)) add = sizeof(app->search_buf) - cur - 1;
        memcpy(app->search_buf + cur, text, add);
        app->search_buf[cur + add] = '\0';
        app->search_focus = 0;
        ui_refresh_modal(app);
        return;
    }
    if (action == IN_BACKSPACE) { utf8_pop(app->search_buf); app->search_focus = 0; ui_refresh_modal(app); return; }
    if (action == IN_UP) { if (app->search_focus > 0) app->search_focus--; ui_refresh_modal(app); return; }
    if (action == IN_DOWN) {
        GameList list = library_query(&app->library, "all", SORT_NAME, FILTER_ALL, app->search_buf);
        int max = list.count < 7 ? list.count : 7;
        if (app->search_focus + 1 < max) app->search_focus++;
        game_list_free(&list);
        ui_refresh_modal(app);
        return;
    }
    if (action == IN_CONFIRM) { search_open_selected(app); return; }
    if (action == IN_CANCEL) { app_close_modal(app); return; }
}

int app_volume_rows(App *app, VolRow *out, int max)
{
    int n = 0;
#define ADD_ROW(k, i) do {     if (out && n < max) { out[n].kind = (k); out[n].index = (i); }     n++; } while (0)
    ADD_ROW(VOL_ROW_MASTER, 0);
    ADD_ROW(VOL_ROW_OUTPUT, 0);
    if (app->vol_out_open)
        for (int i = 0; i < app->audio.sink_count; i++)
            ADD_ROW(VOL_ROW_SINK, i);
    ADD_ROW(VOL_ROW_APPS, 0);
    if (app->vol_apps_open)
        for (int i = 0; i < app->audio.app_count; i++)
            ADD_ROW(VOL_ROW_APP, i);
    ADD_ROW(VOL_ROW_INPUT, 0);
    if (app->vol_in_open)
        for (int i = 0; i < app->audio.source_count; i++)
            ADD_ROW(VOL_ROW_SOURCE, i);
#undef ADD_ROW
    return n;
}

static int control_volume_default_source(App *app)
{
    for (int i = 0; i < app->audio.source_count; i++)
        if (app->audio.sources[i].is_default) return i;
    return 0;
}

static void control_volume_focus_kind(App *app, VolRowKind kind)
{
    VolRow rows[64];
    int n = app_volume_rows(app, rows, 64);
    for (int i = 0; i < n && i < 64; i++) {
        if (rows[i].kind == kind) {
            app->control_focus = i;
            return;
        }
    }
    if (app->control_focus >= n) app->control_focus = n > 0 ? n - 1 : 0;
}

static void control_volume_adjust_node(App *app, int id, int pct, int delta)
{
    int v = pct + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    if (audio_set_node_volume(id, v))
        audio_graph_poll(&app->audio);
    ui_refresh_control_modal(app);
}

static void control_volume_pane_input(App *app, InputAction action)
{
    if (action == IN_Y) {
        app_control_toggle_mute(app);
        return;
    }
    VolRow rows[64];
    int n = app_volume_rows(app, rows, 64);
    if (n < 1) n = 1;
    if (app->control_focus < 0) app->control_focus = 0;
    if (app->control_focus >= n) app->control_focus = n - 1;
    int f = app->control_focus;
    VolRow row = (f < n) ? rows[f] : (VolRow){VOL_ROW_MASTER, 0};

    if (action == IN_UP || action == IN_DOWN) {
        int step = action == IN_DOWN ? 1 : -1;
        app->control_focus = (f + step + n) % n;
        ui_refresh_control_modal(app);
        return;
    }

    if (action == IN_LEFT || action == IN_RIGHT) {
        int delta = action == IN_RIGHT ? 5 : -5;
        /* Container rows have no slider: RIGHT expands their list, LEFT
         * collapses it. */
        if (row.kind == VOL_ROW_OUTPUT || row.kind == VOL_ROW_APPS ||
            row.kind == VOL_ROW_INPUT) {
            bool *open = row.kind == VOL_ROW_OUTPUT ? &app->vol_out_open :
                         row.kind == VOL_ROW_APPS ? &app->vol_apps_open
                                                   : &app->vol_in_open;
            if (action == IN_RIGHT && !*open) {
                *open = true;
                control_volume_focus_kind(app, row.kind);
                ui_refresh_control_modal(app);
            } else if (action == IN_LEFT && *open) {
                *open = false;
                control_volume_focus_kind(app, row.kind);
                ui_refresh_control_modal(app);
            }
            return;
        }
        if (row.kind == VOL_ROW_MASTER) {
            system_volume_delta(&app->sysvol, delta);
        } else if (row.kind == VOL_ROW_MIC) {
            int si = control_volume_default_source(app);
            if (app->audio.source_count > 0)
                control_volume_adjust_node(app, app->audio.sources[si].id,
                                           app->audio.sources[si].percent, delta);
            return;
        } else if (row.kind == VOL_ROW_APP) {
            int ai = row.index;
            if (ai >= 0 && ai < app->audio.app_count)
                control_volume_adjust_node(app, app->audio.apps[ai].id,
                                           app->audio.apps[ai].percent, delta);
            return;
        } else if (row.kind == VOL_ROW_SINK) {
            int si = row.index;
            if (si >= 0 && si < app->audio.sink_count)
                control_volume_adjust_node(app, app->audio.sinks[si].id,
                                           app->audio.sinks[si].percent, delta);
            return;
        } else if (row.kind == VOL_ROW_SOURCE) {
            int si = row.index;
            if (si >= 0 && si < app->audio.source_count)
                control_volume_adjust_node(app, app->audio.sources[si].id,
                                           app->audio.sources[si].percent, delta);
            return;
        }
        ui_refresh_control_modal(app);
        return;
    }

    if (action == IN_CONFIRM || action == IN_A) {
        switch (row.kind) {
        case VOL_ROW_MASTER:
            system_volume_toggle_mute(&app->sysvol);
            break;
        case VOL_ROW_OUTPUT:
            if (app->audio.sink_count > 0) {
                app->vol_out_open = !app->vol_out_open;
                control_volume_focus_kind(app, VOL_ROW_OUTPUT);
            }
            break;
        case VOL_ROW_SINK: {
            int si = row.index;
            if (si >= 0 && si < app->audio.sink_count) {
                audio_set_default_sink(app->audio.sinks[si].id);
                audio_graph_poll(&app->audio);
            }
            app->vol_out_open = false;
            control_volume_focus_kind(app, VOL_ROW_OUTPUT);
            break;
        }
        case VOL_ROW_INPUT:
            if (app->audio.source_count > 0) {
                app->vol_in_open = !app->vol_in_open;
                control_volume_focus_kind(app, VOL_ROW_INPUT);
            }
            break;
        case VOL_ROW_SOURCE: {
            int si = row.index;
            if (si >= 0 && si < app->audio.source_count) {
                audio_set_default_sink(app->audio.sources[si].id);
                audio_graph_poll(&app->audio);
            }
            app->vol_in_open = false;
            control_volume_focus_kind(app, VOL_ROW_INPUT);
            break;
        }
        case VOL_ROW_APPS:
            if (app->audio.app_count > 0) {
                app->vol_apps_open = !app->vol_apps_open;
                control_volume_focus_kind(app, VOL_ROW_APPS);
            }
            break;
        case VOL_ROW_MIC:
        case VOL_ROW_MIC_MUTE: {
            int si = control_volume_default_source(app);
            if (app->audio.source_count > 0) {
                audio_toggle_node_mute(app->audio.sources[si].id);
                audio_graph_poll(&app->audio);
            }
            break;
        }
        case VOL_ROW_APP: {
            int ai = row.index;
            if (ai >= 0 && ai < app->audio.app_count) {
                audio_toggle_node_mute(app->audio.apps[ai].id);
                audio_graph_poll(&app->audio);
            }
            break;
        }
        }
        ui_refresh_control_modal(app);
        return;
    }
}

static void control_gamepad_pane_input(App *app, InputAction action)
{
    if (action == IN_Y) {
        gamepad_profile_refresh_status();
        ui_refresh_control_modal(app);
        return;
    }
    if (action == IN_LEFT) {
        app->control_col = 0;
        ui_refresh_control_modal(app);
        return;
    }
    if (action == IN_UP || action == IN_DOWN) {
        int step = action == IN_DOWN ? 1 : -1;
        int cur = app->control_focus;
        if (cur < 0 || cur >= GPAD_PROFILE_COUNT) cur = 0;
        cur = (cur + step + GPAD_PROFILE_COUNT) % GPAD_PROFILE_COUNT;
        app->control_focus = cur;
        ui_refresh_control_modal(app);
        return;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        if (gamepad_profile_switching()) {
            ui_toast(app, "手柄预设正在切换中…");
            return;
        }
        int id = app->control_focus;
        if (id < 0 || id >= GPAD_PROFILE_COUNT) id = 0;
        if (gamepad_profile_begin_switch(id)) {
            ui_toast(app, "正在切换手柄预设…");
        } else {
            ui_toast(app, "无法启动 armdeck-gamepad-profile");
        }
        ui_refresh_control_modal(app);
    }
}

static const char *const k_cl_light_colors[6] = {
    "#ffffff", "#ff0000", "#00ff00", "#0000ff", "#ffff00", "#2be0d8"
};
static const char *const k_cl_light_effects[4] = {
    "rainbow", "breath", "chase", "fire"
};
#define CONTROL_LIGHT_ITEMS 13

static void control_light_open_settings(App *app)
{
    if (!app) return;
    app_close_modal(app);
    app_goto_screen(app, SCREEN_SETTINGS);
    app->settings_cat = 11;
    app->settings_row = 0;
    app->settings_on_rail = false;
    app->settings_submenu = -1;
    app->settings_about = false;
    app->settings_license = false;
    app_settings_category_entered(app, 11);
    app_rebuild(app);
}

void app_open_joystick_light_settings(App *app)
{
    if (!app) return;
    if (app->modal != MODAL_NONE) app_close_modal(app);
    app_goto_screen(app, SCREEN_SETTINGS);
    app->settings_cat = 11;
    app->settings_row = 0;
    app->settings_on_rail = false;
    app->settings_submenu = -1;
    app->settings_about = false;
    app->settings_license = false;
    app_settings_category_entered(app, 11);
    app_rebuild(app);
}

static int jl_ctrl_rows(bool flat, int *starts, int *lens)
{
    int n = 0;
    starts[n] = 0; lens[n] = 1; n++;
    starts[n] = 1; lens[n] = 1; n++;
    if (flat) {
        starts[n] = 2; lens[n] = 3; n++;
        starts[n] = 5; lens[n] = 3; n++;
        starts[n] = 8; lens[n] = 2; n++;
        starts[n] = 10; lens[n] = 2; n++;
    } else {
        starts[n] = 2; lens[n] = 6; n++;
        starts[n] = 8; lens[n] = 4; n++;
    }
    starts[n] = 12; lens[n] = 1; n++;
    return n;
}

static void control_light_pane_input(App *app, InputAction action)
{
    if (!app) return;
    if (action == IN_Y) {
        app_jl_refresh(app, true);
        ui_refresh_control_modal(app);
        return;
    }
    bool flat = app_layout_is_switch() || app_layout_is_iisu();
    int starts[8], lens[8];
    int rows = jl_ctrl_rows(flat, starts, lens);
    int cur = app->control_focus;
    if (cur < 0 || cur >= CONTROL_LIGHT_ITEMS) cur = 0;
    int row = 0;
    for (int r = 0; r < rows; r++) {
        if (cur >= starts[r] && cur < starts[r] + lens[r]) { row = r; break; }
    }
    int col = cur - starts[row];
    if (action == IN_LEFT || action == IN_RIGHT) {
        if (app->control_focus == 1) {
            if (!app->jl.supported) return;
            bool ok = app_jl_adjust_brightness(app, action == IN_RIGHT ? 5 : -5);
            if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
            ui_refresh_control_modal(app);
            return;
        }
        if (action == IN_LEFT && col == 0) {
            app->control_col = 0;
            ui_refresh_control_modal(app);
            return;
        }
        int next_col = action == IN_LEFT ? col - 1 : col + 1;
        if (next_col >= 0 && next_col < lens[row]) {
            app->control_focus = starts[row] + next_col;
            ui_refresh_control_modal(app);
        }
        return;
    }
    if (action == IN_UP || action == IN_DOWN) {
        int step = action == IN_DOWN ? 1 : -1;
        int nr = (row + step + rows) % rows;
        int nc = col;
        if (nc >= lens[nr]) nc = lens[nr] - 1;
        app->control_focus = starts[nr] + nc;
        ui_refresh_control_modal(app);
        return;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        if (!app->jl.supported) {
            ui_toast(app, "当前设备不支持摇杆灯");
            return;
        }
        int idx = app->control_focus;
        if (idx < 0 || idx >= CONTROL_LIGHT_ITEMS) idx = 0;
        bool ok = true;
        if (idx == 0) {
            ok = app_jl_toggle_power(app, !app->jl.any_on);
        } else if (idx == 1) {
            ok = app_jl_adjust_brightness(app, 5);
        } else if (idx >= 2 && idx <= 7) {
            ok = app_jl_set_color(app, 0, k_cl_light_colors[idx - 2]);
        } else if (idx >= 8 && idx <= 11) {
            app_jl_set_effect_selection(app, k_cl_light_effects[idx - 8]);
            ok = app_jl_apply_effect(app);
        } else if (idx == 12) {
            control_light_open_settings(app);
            return;
        }
        if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
        ui_refresh_control_modal(app);
    }
}

static void modal_input(App *app, InputAction action, const char *text)
{
    if (action == IN_FULLSCREEN) { backend_toggle_fullscreen(&app->backend); return; }
    if (app->modal == MODAL_OOBE_DATE) { app_oobe_date_input(app, action); return; }
    if (app->modal == MODAL_TEXT) { modal_text_input(app, action, text); return; }
    if (app->modal == MODAL_APP) { modal_app_input(app, action); return; }
    if (app->modal == MODAL_CONTROL) {
        /* The SCX scheduler sub-page lives inside the control centre: it
         * handles its own back/left/up/down/confirm, while R2/Start still
         * dismiss the whole panel. */
        if (app->scx.pane > 0) {
            if (action == IN_START || action == IN_RT) {
                app_close_modal(app);
                return;
            }
            scx_control_input(app, (int)action);
            return;
        }
        /* B backs out one level: from the right-hand pane it returns to the
         * option column, and only closes the control centre from that column.
         * R2 and Start still dismiss the whole panel from anywhere. */
        if (action == IN_CANCEL || action == IN_B) {
            if (app->control_col == 1) {
                app->control_col = 0;
                ui_refresh_control_modal(app);
                return;
            }
            app_close_modal(app);
            return;
        }
        if (action == IN_START || action == IN_RT) {
            app_close_modal(app);
            return;
        }
        if (app->control_row == 5 && app->control_col == 1) {
            control_light_pane_input(app, action);
            return;
        }
        if (app->control_view == STATUS_BATTERY &&
            (app->perf.available || app->gpu.available)) {
            bool has_cpu = app->perf.available;
            bool has_gpu = app->gpu.available;
            int modules = (has_cpu ? 1 : 0) + (has_gpu ? 1 : 0);
            if (modules > 1 && (action == IN_UP || action == IN_DOWN)) {
                app->power_module = app->power_module ? 0 : 1;
                if (app->power_module == 1 && !has_gpu) app->power_module = 0;
                if (app->power_module == 0 && !has_cpu) app->power_module = 1;
                app->control_focus = app->power_module == 1 ?
                    mode_index_of(app->gpu.modes, app->gpu.mode) :
                    mode_index_of(app->perf.modes, app->perf.mode);
                ui_refresh_control_modal(app);
                return;
            }
            int count = app->power_module == 1 ? gpu_mode_count(&app->gpu) :
                                                 perf_mode_count(&app->perf);
            if (count > 0) {
                if (action == IN_LEFT) {
                    if (app->control_focus > 0) app->control_focus--;
                    ui_refresh_control_modal(app);
                    return;
                }
                if (action == IN_RIGHT) {
                    if (app->control_focus + 1 < count) app->control_focus++;
                    ui_refresh_control_modal(app);
                    return;
                }
                if (action == IN_CONFIRM || action == IN_A) {
                    if (app->power_module == 1) {
                        int mode = gpu_mode_at(&app->gpu, app->control_focus);
                        if (mode != GPU_MODE_NONE) app_control_set_gpu(app, mode);
                    } else {
                        int mode = perf_mode_at(&app->perf, app->control_focus);
                        if (mode != PERF_MODE_NONE) app_control_set_perf(app, mode);
                    }
                    return;
                }
            }
        }
        if (app->control_row == 4 && app->control_col == 1 &&
            app->control_view == STATUS_WIFI) {
            control_gamepad_pane_input(app, action);
            return;
        }
        if (app->control_row == 3 && app->control_col == 1 &&
            app->control_view == STATUS_WIFI) {
            control_volume_pane_input(app, action);
            return;
        }
        if (app->control_view == STATUS_VOLUME) {
            if (action == IN_LEFT || action == IN_DOWN)
                app_control_volume(app, -5);
            else if (action == IN_RIGHT || action == IN_UP)
                app_control_volume(app, 5);
            return;
        }
        if (app->control_view == STATUS_WIFI) {
            int count = app->control_expanded ?
                (app->control_radio == 1 ? app->bt.count : app->wifi.count) : 0;
            if (app->control_row == 2 && app->control_col == 1) {
                bool has_gpu = app->gpu.available;
                bool has_bright = system_brightness_available();
                int ncpu = 0;
                for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
                    const PerfCluster *c = perf_cluster_at(&app->perf, i);
                    if (c && c->freq_count > 0) ncpu++;
                }
                int adv_count = ncpu + (gpu_has_freq_control(&app->gpu) ? 1 : 0) + 2;
                if (action == IN_LEFT) {
                    bool at_left = false;
                    if (app->power_row == 0 || app->power_row == 1)
                        at_left = app->control_focus <= 0;
                    else if (app->power_row == 2)
                        at_left = system_brightness_get() <= 1;
                    else if (app->power_row == 3)
                        at_left = app->fan.percent <= 5;
                    else if (app->power_row == 4)
                        at_left = true;
                    else if (app->power_row == 6)
                        at_left = true;
                    else if (app->power_row == 5) {
                        if (!app->power_adv_open || app->adv_focus < 0)
                            at_left = true;
                        else {
                            int af = 0;
                            at_left = true;
                            for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
                                const PerfCluster *c = perf_cluster_at(&app->perf, i);
                                if (!c || c->freq_count <= 0) continue;
                                if (app->adv_focus == af) {
                                    int idx = 0;
                                    for (int k = 0; k < c->freq_count; k++)
                                        if (c->freqs[k] <= c->max_freq) idx = k;
                                    at_left = idx <= 0;
                                    break;
                                }
                                af++;
                            }
                            if (gpu_has_freq_control(&app->gpu) && app->adv_focus == af) {
                                at_left = gpu_freq_current_index(&app->gpu) <= 0;
                            } else if (app->adv_focus > af) {
                                at_left = true;
                            }
                        }
                    }
                    if (at_left) {
                        app->control_col = 0;
                        ui_refresh_control_modal(app);
                        return;
                    }
                }
                if (action == IN_UP || action == IN_DOWN) {
                    int step = action == IN_DOWN ? 1 : -1;
                    if (app->power_row == 5 && app->power_adv_open && adv_count > 0) {
                        if (app->adv_focus < 0) {
                            if (step > 0) app->adv_focus = 0;
                            else app->power_row = 4;
                        } else {
                            app->adv_focus += step;
                            if (app->adv_focus < 0) app->adv_focus = -1;
                            else if (app->adv_focus >= adv_count) app->adv_focus = adv_count - 1;
                        }
                    } else {
                        int next = app->power_row + step;
                        if (next < 0) next = 0;
                        if (next > 6) next = 6;
                        if (step > 0) {
                            if (next == 1 && !has_gpu) next = 2;
                            if (next == 2 && !has_bright) next = 3;
                        } else {
                            if (next == 2 && !has_bright) next = has_gpu ? 1 : 0;
                            if (next == 1 && !has_gpu) next = 0;
                        }
                        app->power_row = next;
                        if (app->power_row == 0) app->power_module = 0;
                        if (app->power_row == 1) app->power_module = 1;
                        if (app->power_row == 5 && app->power_adv_open)
                            app->adv_focus = -1;
                    }
                    if (app->power_row == 0)
                        app->control_focus = mode_index_of(app->perf.modes, app->perf.mode);
                    if (app->power_row == 1)
                        app->control_focus = mode_index_of(app->gpu.modes, app->gpu.mode);
                    ui_refresh_control_modal(app);
                    return;
                }
                if (app->power_row == 0 || app->power_row == 1) {
                    int modes = app->power_row == 1 ? gpu_mode_count(&app->gpu)
                                                    : perf_mode_count(&app->perf);
                    if (action == IN_LEFT && app->control_focus > 0) {
                        app->control_focus--;
                        ui_refresh_control_modal(app);
                        return;
                    }
                    if (action == IN_RIGHT && app->control_focus + 1 < modes) {
                        app->control_focus++;
                        ui_refresh_control_modal(app);
                        return;
                    }
                    if (action == IN_CONFIRM || action == IN_A) {
                        if (app->power_row == 1) {
                            int mode = gpu_mode_at(&app->gpu, app->control_focus);
                            if (mode != GPU_MODE_NONE) app_control_set_gpu(app, mode);
                        } else {
                            int mode = perf_mode_at(&app->perf, app->control_focus);
                            if (mode != PERF_MODE_NONE) app_control_set_perf(app, mode);
                        }
                    }
                    return;
                }
                if (app->power_row == 2) {
                    if (action == IN_LEFT || action == IN_RIGHT) {
                        app_brightness_step(app, action == IN_RIGHT ? 5 : -5);
                        ui_refresh_control_modal(app);
                    }
                    return;
                }
                if (app->power_row == 3) {
                    if (action == IN_LEFT || action == IN_RIGHT) {
                        app_control_set_fan(app, app->fan.percent +
                                                 (action == IN_RIGHT ? 5 : -5));
                    } else if (action == IN_CONFIRM || action == IN_A) {
                        app_control_toggle_fan(app);
                    }
                    return;
                }
                if (app->power_row == 4) {
                    if (action == IN_CONFIRM || action == IN_A)
                        app_control_toggle_fan_persist(app);
                    return;
                }
                if (app->power_row == 5) {
                    if (!app->power_adv_open) {
                        if (action == IN_CONFIRM || action == IN_A || action == IN_RIGHT) {
                            app->power_adv_open = true;
                            app->adv_focus = -1;
                            ui_refresh_control_modal(app);
                        }
                        return;
                    }
                    if (app->adv_focus < 0 &&
                        (action == IN_CONFIRM || action == IN_A)) {
                        app->power_adv_open = false;
                        app->adv_focus = -1;
                        ui_refresh_control_modal(app);
                        return;
                    }
                    int af = 0;
                    for (int i = 0; i < perf_cluster_count(&app->perf); i++) {
                        const PerfCluster *c = perf_cluster_at(&app->perf, i);
                        if (!c || c->freq_count <= 0) continue;
                        if (app->adv_focus == af) {
                            int idx = 0;
                            for (int k = 0; k < c->freq_count; k++)
                                if (c->freqs[k] <= c->max_freq) idx = k;
                            if (action == IN_LEFT) idx--;
                            else if (action == IN_RIGHT) idx++;
                            if (idx < 0) idx = 0;
                            if (idx >= c->freq_count) idx = c->freq_count - 1;
                            char err[160] = {0};
                            if (!perf_set_cluster_max(&app->perf, i, c->freqs[idx],
                                                      err, sizeof(err)) && err[0])
                                ui_toast(app, err);
                            if (app->config.freq_persist) app_save_tuning_config(app);
                            ui_refresh_control_modal(app);
                            return;
                        }
                        af++;
                    }
                    if (gpu_has_freq_control(&app->gpu) && app->adv_focus == af) {
                        int idx = gpu_freq_current_index(&app->gpu);
                        if (action == IN_LEFT) idx--;
                        else if (action == IN_RIGHT) idx++;
                        if (idx < 0) idx = 0;
                        if (idx >= gpu_freq_count(&app->gpu)) idx = gpu_freq_count(&app->gpu) - 1;
                        char err[160] = {0};
                        if (!gpu_set_max_freq(&app->gpu, idx, err, sizeof(err)) && err[0])
                            ui_toast(app, err);
                        if (app->config.freq_persist) app_save_tuning_config(app);
                        ui_refresh_control_modal(app);
                        return;
                    }
                    if (gpu_has_freq_control(&app->gpu)) af++;
                    if (app->adv_focus == af &&
                        (action == IN_CONFIRM || action == IN_A)) {
                        char err[160] = {0};
                        bool ok = true;
                        for (int i = 0; i < perf_cluster_count(&app->perf); i++)
                            if (!perf_restore_cluster_max(&app->perf, i, err, sizeof(err)))
                                ok = false;
                        if (gpu_has_freq_control(&app->gpu))
                            if (!gpu_restore_max_freq(&app->gpu, err, sizeof(err)))
                                ok = false;
                        if (!ok && err[0]) ui_toast(app, err);
                        app->config.freq_limits[0] = '\0';
                        if (app->config.freq_persist) app_save_tuning_config(app);
                        else config_save(&app->config);
                        ui_refresh_control_modal(app);
                        return;
                    }
                    if (app->adv_focus == af + 1 &&
                        (action == IN_CONFIRM || action == IN_A)) {
                        app->config.freq_persist = !app->config.freq_persist;
                        if (app->config.freq_persist) app_save_tuning_config(app);
                        else {
                            app->config.freq_limits[0] = '\0';
                            config_save(&app->config);
                        }
                        ui_refresh_control_modal(app);
                        return;
                    }
                    return;
                }
                if (app->power_row == 6) {
                    if (action == IN_CONFIRM || action == IN_A ||
                        action == IN_RIGHT) {
                        scx_control_open(app);
                        ui_refresh_control_modal(app);
                    }
                    return;
                }
                return;
            }
            if (action == IN_LEFT || action == IN_RIGHT) {
                if (app->control_row < 2) {
                    if (action == IN_RIGHT) {
                        /* Right enters the device list; Left returns to the
                         * option column, matching the home-screen logic. */
                        app->control_col = 1;
                        if (app->control_focus >= count)
                            app->control_focus = count > 0 ? count - 1 : 0;
                        if (count > 0) app->control_expanded = true;
                        if (app->control_radio == 1)
                            bluetooth_scan_async(true);
                        ui_refresh_control_modal(app);
                    } else if (action == IN_LEFT && app->control_col == 1) {
                        app->control_col = 0;
                        ui_refresh_control_modal(app);
                    }
                } else if (action == IN_RIGHT) {
                    app_control_open_section(app, app->control_row);
                }
            }
            else if (action == IN_UP || action == IN_DOWN) {
                if (app->control_col == 0) {
                    /* 左侧六行：Wi-Fi / 蓝牙 / 电源 / 音量 / 手柄 / 灯效。 */
                    int step = action == IN_DOWN ? 1 : -1;
                    app->control_row =
                        (app->control_row + step + 6) % 6;
                    app->control_focus = 0;
                    if (app->control_row == 5) {
                        app->control_col = 0;
                        app_jl_refresh(app, false);
                    }
                    if (app->control_row == 4) {
                        gamepad_profile_refresh_if_stale(1000);
                        int cur = gamepad_profile_current_id();
                        if (cur >= 0) app->control_focus = cur;
                    }
                    if (app->control_row < 2) {
                        app->control_radio = app->control_row;
                        app->control_expanded = true;
                        if (app->control_radio == 1) {
                            snprintf(app->bt.message, sizeof(app->bt.message), "正在扫描蓝牙...");
                            bluetooth_scan_async(true);
                        }
                    }
                } else if (count > 0) {
                    if (action == IN_UP) {
                        if (app->control_focus > 0) app->control_focus--;
                    } else if (app->control_focus + 1 < count) {
                        app->control_focus++;
                    }
                }
                ui_refresh_control_modal(app);
            }
            else if (action == IN_CONFIRM || action == IN_A) app_control_activate(app);
            else if (action == IN_X) {
                if (app->control_row == 1) app_control_toggle_bluetooth(app);
                else if (app->control_row == 0) app_control_toggle_wifi(app);
                else app_control_open_section(app, app->control_row);
            }
            else if (action == IN_Y) {
                if (app->control_row < 2) {
                    app_control_rescan_wifi(app);
                } else if (app->control_row == 2) {
                    app_open_power_menu(app);
                } else if (app->control_row == 3) {
                    app_control_toggle_mute(app);
                } else if (app->control_row == 4) {
                    gamepad_profile_refresh_status();
                    ui_refresh_control_modal(app);
                } else if (app->control_row == 5) {
                    app_jl_refresh(app, true);
                    ui_refresh_control_modal(app);
                }
            }
        }
        return;
    }
    if (app->modal == MODAL_GAMEPAD) {
        if (action == IN_CANCEL || action == IN_B) app_close_modal(app);
        return;
    }
    if (app->modal == MODAL_POWER) {
        int last = app->power_submenu ? 2 : 3;
        if (action == IN_UP) {
            if (app->power_focus > 0) app->power_focus--;
            ui_update_power_focus(app);
        } else if (action == IN_DOWN) {
            if (app->power_focus < last) app->power_focus++;
            ui_update_power_focus(app);
        } else if (action == IN_CONFIRM || action == IN_A) {
            app_power_menu_activate(app, app->power_focus);
        } else if (action == IN_CANCEL || action == IN_B || action == IN_START) {
            if (app->power_submenu) {
                app->power_submenu = 0;
                app->power_focus = 1;
                ui_build_modal(app);
            } else {
                app_close_modal(app);
            }
        }
        return;
    }
    if (app->modal == MODAL_SEARCH) { modal_search_input(app, action, text); return; }
    if (app->modal == MODAL_CONFIRM) {
        if (action == IN_UP || action == IN_DOWN ||
            action == IN_LEFT || action == IN_RIGHT) {
            app->confirm_focus = 1 - app->confirm_focus;
            ui_refresh_modal(app);
            audio_play(SND_NAV);
        }
        else if (action == IN_CONFIRM) { if (app->confirm_focus == 0) run_confirm(app); else app_close_modal(app); }
        else if (action == IN_CANCEL) app_close_modal(app);
        return;
    }
    if (app->modal == MODAL_CHOICE) {
        int values[512], n = 0;
        if (app->choice_purpose == CHOICE_THEME) {
            if (theme_allowed_count() > 0)
                n = theme_allowed_count() +
                    (theme_auto_choice_available() ? 1 : 0);
            else n = theme_builtin_count() + 1;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_LAYOUT) {
            n = theme_layout_count() + 1;
            if (n > 64) n = 64;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_COLUMNS) {
            int vals[] = {0, 4, 5, 6, 7, 8};
            n = 6;
            for (int i = 0; i < n; i++) values[i] = vals[i];
        } else if (app->choice_purpose == CHOICE_SORT) {
            n = 4;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_LANGUAGE) {
            n = 2;
            values[0] = 0;
            values[1] = 1;
        } else if (app->choice_purpose == CHOICE_RENDERER) {
            n = 4;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_EXTRACT_TARGET) {
            n = 2;
            values[0] = 0;
            values[1] = 1;
        } else if (app->choice_purpose == CHOICE_OPEN_WITH) {
            n = app->files_open_with_count + (app->files_open_with_builtin ? 1 : 0);
            if (n > 64) n = 64;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_ARCHIVE_FORMAT) {
            n = 3;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_TIMEZONE) {
            n = app_timezone_option_count(app);
            if (n > 64) n = 64;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_UI_SCALE) {
            int max = app_ui_scale_max(app);
            n = app_ui_scale_values(values, 16, max);
        } else if (app->choice_purpose == CHOICE_ICON_SIZE ||
                   app->choice_purpose == CHOICE_APP_ICON_SIZE) {
            n = 3;
            values[0] = 1;
            values[1] = 2;
            values[2] = 3;
        } else if (app->choice_purpose == CHOICE_GAMEPAD_PROFILE) {
            n = GPAD_PROFILE_COUNT;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app_choice_index_count(app) >= 0) {
            n = app_choice_index_count(app);
            if (n > 64) n = 64;
            if (n < 1) n = 1;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_APP_SCALE ||
                   app->choice_purpose == CHOICE_APP_SCALE_ITEM) {
            int steps[16];
            int sn = app_ui_scale_values(steps, 16, 200);
            values[0] = 0;
            for (int i = 0; i < sn; i++) values[i + 1] = steps[i];
            n = sn + 1;
        } else if (app->choice_purpose == CHOICE_AVATAR) {
            int nb = user_avatar_builtin_count();
            if (nb > 62) nb = 62;
            n = nb + 2;
            for (int i = 0; i < n; i++) values[i] = i;
        } else if (app->choice_purpose == CHOICE_CORE) {
            n = app->core_item_count;
            if (n < 1) n = 1;
            if (n > 64) n = 64;
            for (int i = 0; i < n; i++) values[i] = i;
        } else {
            n = 4;
            for (int i = 0; i < n; i++) values[i] = i;
        }
        if (app->choice_purpose == CHOICE_OPEN_WITH && action == IN_Y) {
            int display = app->choice_focus;
            if (display >= 0 && display < app->files_open_with_count) {
                int app_index = app->files_open_with_apps[display];
                app_close_modal(app);
                app_files_open_with(app, app_index, true);
            }
            return;
        }
        if (app->choice_purpose == CHOICE_AVATAR) {
            int nb = user_avatar_builtin_count();
            if (nb > 62) nb = 62;
            int total = nb + 2;
            int idx = app->choice_focus;
            if (idx < 0) idx = 0;
            if (idx >= total) idx = total - 1;
            int cols = 4;
            int rows = (nb + cols - 1) / cols;
            if (rows < 1) rows = 1;
            if (action == IN_LEFT) {
                if (idx < nb) {
                    if (idx % cols > 0) idx--;
                } else {
                    idx = nb + ((idx - nb + 1) % 2);
                }
            } else if (action == IN_RIGHT) {
                if (idx < nb) {
                    if (idx % cols < cols - 1 && idx + 1 < nb) idx++;
                } else {
                    idx = nb + ((idx - nb + 1) % 2);
                }
            } else if (action == IN_UP) {
                if (idx < nb) {
                    if (idx >= cols) idx -= cols;
                } else {
                    int col = idx == nb ? 1 : 2;
                    int bottom = (rows - 1) * cols;
                    int target = bottom + col;
                    if (target >= nb) target = nb - 1;
                    if (target < 0) target = 0;
                    idx = target;
                }
            } else if (action == IN_DOWN) {
                if (idx < nb) {
                    int col = idx % cols;
                    int next = idx + cols;
                    if (next < nb) idx = next;
                    else idx = nb + (col >= 2 ? 1 : 0);
                }
            } else if (action == IN_CONFIRM || action == IN_A) {
                app_do_choice(app, idx, idx);
                return;
            } else if (action == IN_CANCEL || action == IN_B) {
                app_close_modal(app);
                return;
            }
            if (idx != app->choice_focus) {
                app->choice_focus = idx;
                ui_choice_focus_update(app);
                audio_play(SND_NAV);
            }
            return;
        }
        if (action == IN_UP) { app->choice_focus = (app->choice_focus - 1 + n) % n; ui_choice_focus_update(app); }
        else if (action == IN_DOWN) { app->choice_focus = (app->choice_focus + 1) % n; ui_choice_focus_update(app); }
        else if (action == IN_CONFIRM) app_do_choice(app, app->choice_focus, values[app->choice_focus]);
        else if (action == IN_CANCEL || action == IN_B) {
            if (app->choice_purpose == CHOICE_CORE && app->core_picker_all)
                core_picker_show_compatible(app);
            else
                app_close_modal(app);
        }
        return;
    }
    if (app->modal == MODAL_MENU) {
        if (app->menu_info) {
            if (action == IN_CONFIRM || action == IN_A || action == IN_CANCEL ||
                action == IN_B || action == IN_Y || action == IN_START)
                app_close_modal(app);
            return;
        }
        const char *labels[20];
        MenuAction acts[20];
        int n = 0;
        app_menu_labels(app, labels, acts, &n);
        if (action == IN_UP) { app->menu_focus = (app->menu_focus - 1 + n) % n; ui_refresh_modal(app); }
        else if (action == IN_DOWN) { app->menu_focus = (app->menu_focus + 1) % n; ui_refresh_modal(app); }
        else if (action == IN_CONFIRM) { if (app->menu_focus >= 0 && app->menu_focus < n) app_run_menu_action(app, acts[app->menu_focus]); }
        else if (action == IN_CANCEL || action == IN_B ||
                 action == IN_X || action == IN_START)
            app_close_modal(app);
        return;
    }
    if (app->modal == MODAL_ROOTS) {
        if (action == IN_UP) { if (app->roots_focus > 0) app->roots_focus--; ui_refresh_modal(app); }
        else if (action == IN_DOWN) { if (app->roots_focus + 1 < app->config.root_count) app->roots_focus++; ui_refresh_modal(app); }
        else if (action == IN_CONFIRM) {
            if (app->config.root_count > 0)
                app_open_confirm(app, CONFIRM_REMOVE_ROOT, app->roots_focus,
                                 "移除这个目录？", app->config.roots[app->roots_focus]);
        } else if (action == IN_CANCEL) app_close_modal(app);
        else if (action == IN_X) {
            app_open_rom_dir_picker(app);
        }
        return;
    }
    if (app->modal == MODAL_MAPPING) {
        if (action == IN_CANCEL) {
            backend_set_capture(false);
            app_close_modal(app);
        }
        return;
    }
    if (app->modal == MODAL_DETAIL) {
        Game *g = library_find_game(&app->library, app->selected_game_id);
        if (action == IN_CONFIRM) { if (g) app_launch_game(app, g); }
        else if (action == IN_CANCEL) app_close_modal(app);
        else if (action == IN_Y && g) app_toggle_favorite(app, g);
        else if (action == IN_RT && g) { app_toggle_fixed(app, g); ui_build_modal(app); }
        else if (action == IN_X && g) {
            app_close_modal(app);
            app_open_text(app, TEXT_GAME_COMMAND, 0, "游戏启动命令", g->command,
                          "留空则使用平台默认命令。%ROM% 表示游戏路径。");
        }
        return;
    }
    if (app->modal == MODAL_HELP) {
        if (action == IN_UP && app->ui.modal_scroll)
            lv_obj_scroll_by(app->ui.modal_scroll, 0, 40, LV_ANIM_ON);
        else if (action == IN_DOWN && app->ui.modal_scroll)
            lv_obj_scroll_by(app->ui.modal_scroll, 0, -40, LV_ANIM_ON);
        else if (action == IN_CANCEL || action == IN_CONFIRM)
            app_close_modal(app);
        return;
    }
    if (app->modal == MODAL_SMB_SHARE) {
        SmbUi *ui = &app->smb_ui;
        if (action == IN_UP || action == IN_DOWN) {
            ui->edit_focus = ui->edit_focus ? 0 : 1;
            ui_refresh_modal(app);
        }
        else if (action == IN_CONFIRM || action == IN_A) {
            if (ui->edit_index < 0) {
                if (ui->edit_focus == 0) {
                    ui->pending_writable = !ui->pending_writable;
                    ui_refresh_modal(app);
                } else {
                    const char *base = strrchr(ui->pending_path, '/');
                    base = base ? base + 1 : ui->pending_path;
                    char name[96];
                    snprintf(name, sizeof(name), "%s", *base ? base : "share");
                    char err[192] = "";
                    if (smb_local_add(app, name, ui->pending_path,
                                      ui->pending_writable, err, sizeof(err))) {
                        ui->edit_index = -1;
                        app_close_modal(app);
                        app_rebuild(app);
                        ui_toast(app, "共享已创建，可在「管理」中开启服务");
                    } else {
                        ui_toast(app, err[0] ? err : "创建共享失败");
                    }
                }
                return;
            }
            if (ui->edit_index >= 0 && ui->edit_index < ui->local_count) {
                SmbLocalShare *sh = &ui->local[ui->edit_index];
                char err[192] = "";
                if (ui->edit_focus == 0) {
                    bool next = !sh->writable;
                    if (smb_local_set(app, sh->name, sh->path, next, err, sizeof(err)))
                        ui_toast(app, next ? "已设为访客读写" : "已设为访客只读");
                    else
                        ui_toast(app, err[0] ? err : "保存共享设置失败");
                    ui_refresh_modal(app);
                } else {
                    if (smb_local_remove(app, sh->name, err, sizeof(err))) {
                        ui->edit_index = -1;
                        app_close_modal(app);
                        app_rebuild(app);
                        ui_toast(app, "共享已删除");
                    } else {
                        ui_toast(app, err[0] ? err : "删除共享失败");
                    }
                }
            }
            return;
        }
        else if (action == IN_CANCEL || action == IN_B) app_close_modal(app);
        return;
    }
    if (app->modal == MODAL_EDITOR_HELP) {
        if (action == IN_CANCEL || action == IN_CONFIRM ||
            action == IN_A || action == IN_B || action == IN_SELECT)
            app_close_modal(app);
        return;
    }
    if (app->modal == MODAL_SCAN) return;
}

/* ── touch taps from the layer dialogs ───────────────────────────────────── */

/* taiji-dialog owns the sheet surface, so it forwards "tap <row>" here.  The
 * app sets the same focus the D-pad would and then activates the row. */
static int g_dialog_cmd_fd = -1;

static void dialog_cmd_open(void)
{
    if (g_dialog_cmd_fd >= 0) return;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/taiji", rt);
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/dialog-cmd.sock", dir);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return;
    }
    chmod(path, 0600);
    g_dialog_cmd_fd = fd;
}

static void dialog_cmd_dispatch(App *app, char *cmd)
{
    if (!app || !cmd) return;
    if (strncmp(cmd, "cancel", 6) == 0) {
        if (app->modal == MODAL_NONE || app->modal_closing) return;
        app_input(app, IN_CANCEL, NULL);
        return;
    }
    if (strncmp(cmd, "confirm", 7) == 0) {
        if (app->modal == MODAL_NONE || app->modal_closing) return;
        app_input(app, IN_CONFIRM, NULL);
        return;
    }
    if (strncmp(cmd, "tap ", 4) != 0) return;
    if (app->modal == MODAL_NONE || app->modal_closing) return;
    int row = atoi(cmd + 4);
    if (row < 0) return;
    switch (app->modal) {
    case MODAL_APP: {
        int nrows = app->app_edit_from_home ? 14 : 13;
        if (row >= nrows) return;
        app->app_edit_row = row;
        ui_update_modal_app(app);
        break;
    }
    case MODAL_POWER:
        if (row > (app->power_submenu ? 2 : 3)) return;
        app->power_focus = row;
        ui_update_power_focus(app);
        break;
    case MODAL_CONFIRM:
        if (row > 1) return;
        app->confirm_focus = row;
        ui_refresh_modal(app);
        break;
    case MODAL_CHOICE:
        if (row > 63) return;
        app->choice_focus = row;
        ui_choice_focus_update(app);
        break;
    case MODAL_MENU:
        if (row > 19) return;
        app->menu_focus = row;
        ui_refresh_modal(app);
        break;
    case MODAL_ROOTS:
        app->roots_focus = row;
        ui_refresh_modal(app);
        break;
    case MODAL_SEARCH:
        app->search_focus = row;
        ui_refresh_modal(app);
        break;
    case MODAL_SMB_SHARE:
        app->smb_ui.edit_focus = row;
        ui_refresh_modal(app);
        break;
    case MODAL_OOBE_DATE:
        if (row > 4) return;
        app->oobe_date_field = row;
        ui_refresh_modal(app);
        return;
    default:
        return;
    }
    app_input(app, IN_CONFIRM, NULL);
}

static void dialog_cmd_poll(App *app)
{
    if (g_dialog_cmd_fd < 0) return;
    for (;;) {
        char buf[256];
        ssize_t n = recv(g_dialog_cmd_fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        buf[n] = 0;
        dialog_cmd_dispatch(app, buf);
    }
}

/* ── Main input ───────────────────────────────────────────────────────────── */

static void switch_tab(App *app, int delta)
{
    if (app->files_pick != FILES_PICK_NONE) return;
    int tabs = app->ui.nav_count;
    if (tabs <= 0) return;
    int tab = nav_index_for_screen(app);
    int from_tab = tab;
    tab = (tab + delta + tabs) % tabs;
    Screen target = nav_screen_at(app, tab);
    taiji_debug_log("switch_tab screen=%d target=%d delta=%d index=%d->%d/%d",
                    (int)app->screen, (int)target, delta, from_tab, tab, tabs);
    app_goto_screen(app, target);
    audio_play(SND_NAV);
}

/* Hand game-library focus back to the left main-menu rail.  The page is a
 * framed page whose rail entry stays highlighted; UP/DOWN then previews other
 * pages, RIGHT/A re-enters this page. */
static void games_focus_menu(App *app)
{
    int side = ui_screen_side_index(app->screen);
    if (side < 0) return;
    app->menu_bar_focus = true;
    app->side_nav = false;
    app->desk_on_side = true;
    app->desk_side = side;
    audio_play(SND_NAV);
    ui_glass_home_side_focus(side);
}

static void move_game_focus(App *app, int delta)
{
    GameList list = library_query(&app->library, screen_collection(app),
                                  (SortMode)app->sort_mode, (FilterMode)app->filter_mode, NULL);
    if (list.count == 0) { game_list_free(&list); return; }
    int idx = app->game_focus + delta;
    if (idx < 0) idx = 0;
    if (idx >= list.count) idx = list.count - 1;
    if (idx != app->game_focus) {
        app->game_focus = idx;
        audio_play(SND_NAV);
        /* The whole collection is one scroller now; the focused card raises
         * itself into view and no page rebuild is needed. */
        ui_update_games(app);
    }
    game_list_free(&list);
}

static void cycle_collection(App *app, int delta)
{
    Collection cols[128];
    int n = app_collections(app, cols, 128);
    if (n <= 1) return;
    const char *cur = screen_collection(app);
    int idx = 0;
    for (int i = 0; i < n; i++) if (strcmp(cols[i].id, cur) == 0) idx = i;
    idx = (idx + delta + n) % n;
    app_enter_collection(app, cols[idx].id);
    audio_play(SND_NAV);
}

static void input_overview(App *app, InputAction action)
{
    int n = app->tasks.count;
    if (n <= 0) {
        if (action == IN_CANCEL || action == IN_B || action == IN_START)
            app_close_overview(app);
        return;
    }
    int focus = app->overview_focus;
    if (action == IN_LEFT) {
        focus = (focus - 1 + n) % n;
    } else if (action == IN_RIGHT) {
        focus = (focus + 1) % n;
    } else if (action == IN_X) {
        TaskEntry *t = &app->tasks.items[focus];
        if (t->kind == TASK_KIND_TAIJI) {
            app->overview_kill_armed = false;
            ui_toast(app, "不能关闭太极");
            return;
        }
        uint32_t now = lv_tick_get();
        if (app->overview_kill_armed && app->overview_kill_index == focus &&
            now - app->overview_kill_at < 4000) {
            app->overview_kill_armed = false;
            audio_play(SND_BACK);
            app_close_task(app, focus);
        } else {
            app->overview_kill_armed = true;
            app->overview_kill_index = focus;
            app->overview_kill_at = now;
            char msg[256];
            char hint[96];
            ui_button_hint(app, hint, sizeof(hint), "再按一次 {X} 关闭");
            snprintf(msg, sizeof(msg), "%s %s", hint, t->title);
            ui_toast(app, msg);
            audio_play(SND_NAV);
        }
        return;
    } else if (action == IN_CONFIRM || action == IN_A) {
        app->overview_kill_armed = false;
        audio_play(SND_ENTER);
        app_activate_task(app, focus);
        return;
    } else if (action == IN_CANCEL || action == IN_B || action == IN_START) {
        app->overview_kill_armed = false;
        audio_play(SND_BACK);
        app_close_overview(app);
        return;
    } else {
        return;
    }
    if (focus != app->overview_focus) {
        /* Slide direction follows the actual layout shift: old layout equals
         * the new layout shifted right by (focus - old_focus) slots. */
        int old_focus = app->overview_focus;
        app->overview_slide_dir = (focus >= old_focus) ? 1 : -1;
        app->overview_focus = focus;
        app->overview_kill_armed = false;
        audio_play(SND_NAV);
        /* Rebuild only the task cards; a full page rebuild would tear down
         * the wallpaper, chrome and stage every key press and stutter. */
        ui_build_overview_focus(app);
    }
}


static void desk_refresh(App *app)
{
    app_rebuild(app);
}

/* Controller menu preview.
 *
 * UP/DOWN used to call app_goto_screen() synchronously, rebuilding the whole
 * page before the focus frame moved.  Move the frame first, then switch the
 * preview page once the user stops moving.  A/RIGHT commits immediately. */
static lv_timer_t *g_side_preview_timer;
static App *g_side_preview_app;
static int g_side_preview_index;

static void side_preview_done(lv_timer_t *t)
{
    (void)t;
    g_side_preview_timer = NULL;
    App *app = g_side_preview_app;
    int idx = g_side_preview_index;
    if (!app || !app->desk_on_side || !app->menu_bar_focus) return;
    g_side_preview_active = true;
    if (idx == 0) app_goto_screen(app, SCREEN_HOME);
    else ui_glass_home_activate_side(app, idx);
    g_side_preview_active = false;
}

static void side_preview_cancel(void)
{
    if (!g_side_preview_timer) return;
    lv_timer_delete(g_side_preview_timer);
    g_side_preview_timer = NULL;
}

static void side_preview_schedule(App *app, int idx)
{
    g_side_preview_app = app;
    g_side_preview_index = idx;
    if (!g_side_preview_timer) {
        g_side_preview_timer = lv_timer_create(side_preview_done, 35, NULL);
    } else {
        lv_timer_reset(g_side_preview_timer);
    }
    if (g_side_preview_timer)
        lv_timer_set_repeat_count(g_side_preview_timer, 1);
}

/* Live preview: moving the main-menu highlight shows the target page itself.
 * Cached pages swap instantly; a page not seen yet is built once. */
static void preview_side_page(App *app, int index)
{
    int sides = ui_glass_home_side_count();
    if (!app || sides <= 0) return;
    index = (index % sides + sides) % sides;
    int target = ui_glass_home_side_screen(index);
    if (target < 0) return;
    if (target == (int)app->screen) {
        app->desk_side = index;
        app->desk_on_side = true;
        app->menu_bar_focus = true;
        app->side_nav = true;
        ui_glass_home_side_focus(index);
        return;
    }
    g_side_preview_active = true;
    app_goto_screen(app, (Screen)target);
    g_side_preview_active = false;
    /* app_goto_screen resets per-page focus; keep the menu in preview mode so
     * the next UP/DOWN continues walking the menu instead of the content. */
    app->desk_side = index;
    app->desk_on_side = true;
    app->menu_bar_focus = true;
    app->side_nav = true;
    ui_glass_home_side_focus(index);
    g_last_input_ms = lv_tick_get();
}

/* Page prebuilding used to populate every side page while idle.  That kept
 * several full widget trees and their icon/image caches resident; pages now
 * build on demand and the page cache keeps only a few recent screens. */

/* ── Catalog ↔ library mapping for the A key ─────────────────────────────
 * Normalise both sides to lower-case ASCII alphanumerics plus raw UTF-8
 * bytes, dropping punctuation/spaces, then compare the catalog's zh/en/
 * original titles with the library display name, pretty ROM name and ROM
 * basename.  Matches (and misses) are cached per catalog id until the
 * library size changes. */





/* LT/RT: cycle the selected game's versions.  A single-version game (or a
 * non-cartridge tab) denies without rebuilding. */





static void input_games(App *app, InputAction action)
{
    GameList list = library_query(&app->library, screen_collection(app),
                                  (SortMode)app->sort_mode, (FilterMode)app->filter_mode, NULL);
    int count = list.count;
    int cols = game_columns(app);
    game_list_free(&list);
    if (count == 0 &&
        (action == IN_LEFT || action == IN_RIGHT ||
         action == IN_UP || action == IN_DOWN)) {
        /* Empty library/favorites/recent: the only focusable item is the
         * "add folder" button.  Directions move the focus frame to the main
         * menu rail instead of silently doing nothing. */
        games_focus_menu(app);
        return;
    }
    if (action == IN_LEFT) {
        if (count > 0 && cols > 0 && (app->game_focus % cols) == 0)
            games_focus_menu(app);
        else
            move_game_focus(app, -1);
    }
    else if (action == IN_RIGHT) move_game_focus(app, 1);
    else if (action == IN_UP) move_game_focus(app, -cols);
    else if (action == IN_DOWN) move_game_focus(app, cols);
    else if (action == IN_LB && theme_style()->layout_ui.game_lr_collections)
        cycle_collection(app, -1);
    else if (action == IN_RB && theme_style()->layout_ui.game_lr_collections)
        cycle_collection(app, 1);
    else if (action == IN_CONFIRM || action == IN_A) {
        if (count == 0) {
            audio_play(SND_ENTER);
            app_open_rom_dir_picker(app);
        } else {
            Game *g = app_selected_game(app);
            if (g) { audio_play(SND_ENTER); app_launch_game(app, g); }
        }
    } else if (action == IN_CANCEL || action == IN_B) {
        audio_play(SND_BACK);
        /* Back leaves the collection page for the desktop (same as the app
         * library) instead of being a navigation dead end. */
        app_goto_screen(app, SCREEN_HOME);
    } else if (action == IN_X) {
        if (theme_style()->layout_ui.game_x_menu) {
            Game *g = app_selected_game(app);
            if (g) app_open_game_menu(app, g);
        } else {
            app->modal = MODAL_DETAIL;
            ui_build_modal(app);
            audio_play(SND_NAV_STRONG);
        }
    } else if (action == IN_Y) {
        if (theme_style()->layout_ui.game_y_search) {
            app->modal = MODAL_SEARCH;
            app->search_buf[0] = '\0';
            app->search_focus = 0;
            ui_set_input_active(true);
            ui_build_modal(app);
        } else {
            Game *g = app_selected_game(app);
            if (g) app_toggle_favorite(app, g);
        }
    } else if (action == IN_RT) {
        Game *g = app_selected_game(app);
        if (g) app_toggle_fixed(app, g);
    } else if (action == IN_START) {
        app_open_tool_menu(app);
    } else if (action == IN_SELECT) {
        app->modal = MODAL_HELP;
        ui_build_modal(app);
    } else if (action == IN_LB) switch_tab(app, -1);
    else if (action == IN_RB) switch_tab(app, 1);
    else if (action == IN_UP) {
        if (count == 0) {}
    }
}

static int app_category_count(App *app, const char *id)
{
    int n = 0;
    for (int i = 0; i < app->apps.count; i++) {
        if (apps_category_matches(&app->apps.apps[i], id)) n++;
    }
    return n;
}

static void input_apps(App *app, InputAction action)
{
    int count = app->app_filter_count;
    /* Columns actually rendered: count the cards that share the first row.
     * Layout structs are recomputed several times during startup (960 -> 1920),
     * so a cached column count can disagree with what is on screen and make
     * up/down jump around. */
    int cols = 0;
    if (app->ui.app_card_count > 0 && app->ui.app_cards[0]) {
        int y0 = (int)lv_obj_get_y(app->ui.app_cards[0]);
        for (int i = 0; i < app->ui.app_card_count; i++) {
            if (!app->ui.app_cards[i]) break;
            { int yi = (int)lv_obj_get_y(app->ui.app_cards[i]);
              if (yi < y0 - 2 || yi > y0 + 2) break; }
            cols++;
        }
    }
    if (cols < 1)
        cols = app->app_cols_rendered > 0 ? app->app_cols_rendered
               : (app->layout.app_cols > 0 ? app->layout.app_cols : 3);
    if (getenv("TGD_NAV_DEBUG")) {
        fprintf(stderr, "[apps] cols=%d rendered=%d cards=%d focus=%d\n",
                cols, app->app_cols_rendered, app->ui.app_card_count, app->app_focus);
        for (int i = 0; i < app->ui.app_card_count && i < 8; i++) {
            if (!app->ui.app_cards[i]) continue;
            lv_area_t a; lv_obj_get_coords(app->ui.app_cards[i], &a);
            fprintf(stderr, "[apps] card %d at %d,%d %dx%d\n", i, (int)a.x1, (int)a.y1,
                    (int)(a.x2 - a.x1), (int)(a.y2 - a.y1));
        }
    }
    int cats = apps_category_count();
    int focus_before = app->app_focus;

    if (action == IN_LB || action == IN_RB) {
        /* One switch per 220 ms: holding the shoulder used to queue a full
         * page rebuild per event and the UI felt stuck. */
        static int64_t last_cat_ms;
        int64_t now = lv_tick_get();
        if (now - last_cat_ms < 220 && last_cat_ms != 0) return;
        last_cat_ms = now;
        int step = action == IN_LB ? -1 : 1;
        int cat = apps_category_index(app->app_cat);
        int chosen = cat;
        for (int i = 0; i < cats; i++) {
            cat = (cat + step + cats) % cats;
            if (app_category_count(app, apps_category_id(cat)) > 0) {
                chosen = cat;
                break;
            }
        }
        app_set_app_category(app, apps_category_id(chosen));
        app->app_on_categories = false;
        audio_play(SND_NAV);
        return;
    }

    if (app->app_on_categories) {
        if (action == IN_LEFT) {
            app->app_cat_focus = (app->app_cat_focus - 1 + cats) % cats;
            app_rebuild(app);
            audio_play(SND_NAV);
            return;
        }
        if (action == IN_RIGHT) {
            app->app_cat_focus = (app->app_cat_focus + 1) % cats;
            app_rebuild(app);
            audio_play(SND_NAV);
            return;
        }
        if (action == IN_CONFIRM || action == IN_A || action == IN_DOWN) {
            app_set_app_category(app, apps_category_id(app->app_cat_focus));
            audio_play(SND_NAV_STRONG);
            return;
        }
        if (action == IN_CANCEL || action == IN_B) {
            app->app_on_categories = false;
            app_rebuild(app);
            return;
        }
        if (action == IN_Y || action == IN_START) {
            int idx = apps_add(&app->apps, "新应用", "true");
            if (idx >= 0) {
                app_set_app_category(app, "all");
                app->app_focus = app->app_filter_count > 0 ? app->app_filter_count - 1 : 0;
                app_open_app_editor(app, idx);
            }
            return;
        }
        return;
    }

    if (action == IN_UP) {
        int up = app_focus_vertical(app, -1);
        if (up >= 0) {
            app->app_focus = up;
            app->app_focus_want = up;
            ui_update_apps(app);
            if (app->ui.app_cards[up]) ui_scroll_into_view(app->ui.app_cards[up], false);
            audio_play(SND_NAV);
            return;
        }
        if (app->app_focus < cols) {
            /* The focus frame stays in the app grid; categories are switched
             * with LB/RB or touch, not by moving the ring onto the chip bar. */
            return;
        }
        app->app_focus -= cols;
    }
    if (action == IN_LEFT) {
        if (cols > 0 && (app->app_focus % cols) == 0) {
            /* Leftmost column: hand the focus back to the main menu so the
             * next UP/DOWN switches pages. */
            app->menu_bar_focus = true;
            app->desk_side = ui_screen_side_index(SCREEN_APPS);
            audio_play(SND_BACK);
            return;
        }
        if (app->app_focus > 0) app->app_focus--;
    }
    else if (action == IN_RIGHT && app->app_focus + 1 < count) app->app_focus++;
    else if (action == IN_DOWN) {
        int down = app_focus_vertical(app, 1);
        if (down >= 0) {
            app->app_focus = down;
            app->app_focus_want = down;
            ui_update_apps(app);
            if (app->ui.app_cards[down]) ui_scroll_into_view(app->ui.app_cards[down], false);
            audio_play(SND_NAV);
            return;
        }
    }
    else if (action == IN_CONFIRM || action == IN_A) {
        audio_play(SND_ENTER);
        app_launch_external(app);
        return;
    } else if (action == IN_X) {
        int idx = app_selected_app_index(app);
        if (idx >= 0) app_open_app_editor(app, idx);
        return;
    } else if (action == IN_Y) {
        int idx = apps_add(&app->apps, "新应用", "true");
        if (idx >= 0) {
            app_set_app_category(app, "all");
            app->app_focus = app->app_filter_count > 0 ? app->app_filter_count - 1 : 0;
            app_open_app_editor(app, idx);
        }
        return;
    } else if (action == IN_CANCEL || action == IN_B) {
        audio_play(SND_BACK);
        /* Back from the app library returns to the desktop instead of doing
         * nothing, so the page is not a navigation dead end. */
        app_goto_screen(app, SCREEN_HOME);
        return;
    } else if (action == IN_START) {
        app_open_tool_menu(app);
        return;
    } else if (action == IN_SELECT) {
        app->modal = MODAL_HELP;
        ui_build_modal(app);
        return;
    }

    if (app->app_focus >= count) app->app_focus = count > 0 ? count - 1 : 0;
    if (app->app_focus < 0) app->app_focus = 0;
    taiji_debug_log("apps action=%d focus=%d count=%d cat=%s cols=%d",
                    (int)action, app->app_focus, count, app->app_cat, cols);
    if (app->app_focus != focus_before) {
        app->app_focus_want = app->app_focus;
        ui_update_apps(app);
        /* Render this step immediately. The display refresh timer runs much
         * slower than the input on this device, so without this several
         * moves collapse into one frame and the UI appears to jump back. */
        audio_play(SND_NAV);
    }
}

static void modal_app_input(App *app, InputAction action)
{
    if (app->app_edit_index < 0 || app->app_edit_index >= app->apps.count) {
        app_close_modal(app);
        return;
    }
    AppEntry *a = &app->apps.apps[app->app_edit_index];
    bool from_home = app->app_edit_from_home;
    int nrows = from_home ? 14 : 13;
    int del_row = nrows - 1;
    if (action == IN_UP) {
        if (app->app_edit_row > 0) app->app_edit_row--;
        audio_play(SND_NAV);
        ui_update_modal_app(app);
        return;
    }
    if (action == IN_DOWN) {
        if (app->app_edit_row < nrows - 1) app->app_edit_row++;
        audio_play(SND_NAV);
        ui_update_modal_app(app);
        return;
    }
    if (action == IN_CANCEL || action == IN_B) {
        apps_save(&app->apps);
        app_close_modal(app);
        app->app_edit_from_home = false;
        if (from_home) {
            app_rebuild(app);
        } else {
            /* Update the existing cards in place.  Rebuilding the page here
             * reset the app library to its first view (category/page/focus). */
            ui_update_apps(app);
        }
        ui_toast(app, "应用设置已保存");
        return;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        if (from_home && app->app_edit_row == 0) {
            app_close_modal(app);
            app->app_edit_from_home = false;
            layout_home_ii_move_start(app);
            return;
        }
        if (app->app_edit_row == del_row) {
            app_open_confirm(app, CONFIRM_DELETE_APP, app->app_edit_index,
                             "删除这个应用？", a->name);
            return;
        }
        int cfg_row = from_home ? app->app_edit_row - 1 : app->app_edit_row;
        switch (cfg_row) {
            case 0: app_open_text(app, TEXT_APP_NAME, 0, "应用名称", a->name, "显示在应用网格中的名称"); break;
            case 1: app_open_text(app, TEXT_APP_COMMAND, 0, "启动命令", a->command, "例如 mpv --fullscreen %FILE% 或 retroarch"); break;
            case 2: app_open_text(app, TEXT_APP_ICON, 0, "图标路径", a->icon, "PNG/JPG 路径，留空则使用文字图标"); break;
            case 3: {
                int cat = apps_cycle_category(a->category, 1);
                snprintf(a->category, sizeof(a->category), "%s", apps_category_id(cat));
                if (!a->on_return_custom)
                    a->on_return = strcmp(a->category, "media") == 0 ?
                                   APP_ON_RETURN_RUN : APP_ON_RETURN_PAUSE;
                apps_save(&app->apps);
                app_filter_apps(app);
                ui_update_modal_app(app);
                break;
            }
            case 4: a->mode = apps_cycle_mode(a->mode, 1); apps_save(&app->apps); ui_update_modal_app(app); break;
            case 5: a->on_return = apps_cycle_return(a->on_return, 1);
                a->on_return_custom = true;
                apps_save(&app->apps); ui_update_modal_app(app); break;
            case 6: a->backend = apps_cycle_backend(a->backend, 1); apps_save(&app->apps); ui_update_modal_app(app); break;
            case 7: a->heavy = !a->heavy; apps_save(&app->apps); ui_update_modal_app(app); break;
            case 8: a->background = !a->background; apps_save(&app->apps); ui_update_modal_app(app); break;
            case 9:
                a->terminal = (a->terminal + 1) % 3;
                a->terminal_custom = true;
                apps_save(&app->apps);
                ui_update_modal_app(app);
                break;
            case 10:
                app_open_choice(app, CHOICE_APP_SCALE_ITEM, "第三方应用缩放");
                break;
            case 11:
                app_open_choice(app, CHOICE_APP_ICON_SIZE, "图标大小");
                break;
        }
        return;
    }
    if (action == IN_LEFT || action == IN_RIGHT) {
        int d = action == IN_RIGHT ? 1 : -1;
        int cfg_row = from_home ? app->app_edit_row - 1 : app->app_edit_row;
        if (cfg_row == 3) {
            int cat = apps_cycle_category(a->category, d);
            snprintf(a->category, sizeof(a->category), "%s", apps_category_id(cat));
            if (!a->on_return_custom)
                a->on_return = strcmp(a->category, "media") == 0 ?
                               APP_ON_RETURN_RUN : APP_ON_RETURN_PAUSE;
            app_filter_apps(app);
        }
        else if (cfg_row == 4) a->mode = apps_cycle_mode(a->mode, d);
        else if (cfg_row == 5) {
            a->on_return = apps_cycle_return(a->on_return, d);
            a->on_return_custom = true;
        }
        else if (cfg_row == 6) a->backend = apps_cycle_backend(a->backend, d);
        else if (cfg_row == 7) a->heavy = !a->heavy;
        else if (cfg_row == 8) a->background = !a->background;
        else if (cfg_row == 9) {
            a->terminal = (a->terminal + d + 3) % 3;
            a->terminal_custom = true;
        }
        else if (cfg_row == 10) {
            app_cycle_entry_scale(a, d);
            apps_save(&app->apps);
            audio_play(SND_NAV);
            ui_update_modal_app(app);
            return;
        }
        else if (cfg_row == 11) {
            int cur = a->icon_size;
            if (cur < 1 || cur > 3) {
                int fp = -1;
                for (int i = 0; i < app->app_filter_count; i++) {
                    if (app->app_filter[i] == app->app_edit_index) {
                        fp = i;
                        break;
                    }
                }
                cur = (fp == 0) ? 2 : 1;
            }
            cur += d;
            if (cur < 1) cur = 3;
            if (cur > 3) cur = 1;
            a->icon_size = cur;
            apps_save(&app->apps);
            audio_play(SND_NAV);
            ui_update_modal_app(app);
            return;
        }
        apps_save(&app->apps);
        audio_play(SND_NAV);
        ui_update_modal_app(app);
        return;
    }
}

static void input_settings(App *app, InputAction action)
{
    if (app->settings_license) {
        lv_obj_t *body = app->ui.settings_license_body;
        if (action == IN_CANCEL || action == IN_B) {
            app->settings_license = false;
            app->settings_on_rail = false;
            app->settings_row = 6;
            app_rebuild(app);
            audio_play(SND_BACK);
        } else if (action == IN_UP) {
            if (body) lv_obj_scroll_by(body, 0, -48, LV_ANIM_ON);
        } else if (action == IN_DOWN) {
            if (body) lv_obj_scroll_by(body, 0, 48, LV_ANIM_ON);
        } else if (action == IN_LEFT) {
            if (body) lv_obj_scroll_by(body, 0, -180, LV_ANIM_ON);
        } else if (action == IN_RIGHT) {
            if (body) lv_obj_scroll_by(body, 0, 180, LV_ANIM_ON);
        }
        return;
    }
    if (app->settings_about) {
        lv_obj_t *body = app->ui.settings_about_body;
        if (action == IN_CANCEL || action == IN_B) {
            app->settings_about = false;
            app->settings_on_rail = false;
            app_rebuild(app);
            audio_play(SND_BACK);
        } else if (action == IN_UP) {
            if (body) lv_obj_scroll_by(body, 0, -48, LV_ANIM_ON);
        } else if (action == IN_DOWN) {
            if (body) lv_obj_scroll_by(body, 0, 48, LV_ANIM_ON);
        } else if (action == IN_LEFT) {
            if (body) lv_obj_scroll_by(body, 0, -180, LV_ANIM_ON);
        } else if (action == IN_RIGHT) {
            if (body) lv_obj_scroll_by(body, 0, 180, LV_ANIM_ON);
        }
        return;
    }
    if (app->settings_submenu >= 0) {
        int n = app_settings_submenu_count(app);
        if (n < 1) n = 1;
        int f = app->settings_submenu_focus;
        if (f < 0) f = 0;
        if (f >= n) f = n - 1;
        if (action == IN_UP) {
            f = (f - 1 + n) % n;
            app->settings_submenu_focus = f;
            ui_update_settings(app);
            audio_play(SND_NAV);
        } else if (action == IN_DOWN) {
            f = (f + 1) % n;
            app->settings_submenu_focus = f;
            ui_update_settings(app);
            audio_play(SND_NAV);
        } else if (action == IN_CONFIRM || action == IN_A) {
            app_settings_submenu_click(app, f);
            audio_play(SND_NAV_STRONG);
        } else if (action == IN_CANCEL || action == IN_B) {
            app_settings_submenu_back(app);
        } else if (action == IN_START || action == IN_Y) {
            app_open_tool_menu(app);
        }
        return;
    }
    int cats = app_settings_rail_count();
    int total = 0;
    app_settings_rows(app, &total);
    bool themed_settings = ui_settings_layout_active(app);

    if (app->settings_on_rail) {
        app->settings_adjust_row = -1;
        if (action == IN_UP || action == IN_DOWN) {
            int idx = app_settings_rail_index(app->settings_cat);
            idx = (idx + (action == IN_DOWN ? 1 : -1) + cats) % cats;
            app->settings_cat = app_settings_rail_cat(idx);
            app->settings_row = 0;
            app->settings_page = 0;
            app_settings_category_entered(app, app->settings_cat);
            app_rebuild(app);
            audio_play(SND_NAV);
        }
        else if (action == IN_CONFIRM || action == IN_A || action == IN_RIGHT) {
            if (total > 0) { app->settings_on_rail = false; app->settings_row = 0; ui_update_settings(app); audio_play(SND_NAV_STRONG); }
        } else if (action == IN_LEFT) {
            if (themed_settings) {
                audio_play(SND_BACK);
                app_goto_screen(app, SCREEN_HOME);
                return;
            }
            /* From the category rail: hand focus back to the main menu. */
            app->menu_bar_focus = true;
            app->desk_side = ui_screen_side_index(SCREEN_SETTINGS);
            audio_play(SND_BACK);
        } else if (action == IN_CANCEL || action == IN_B) {
            if (themed_settings) {
                audio_play(SND_BACK);
                app_goto_screen(app, SCREEN_HOME);
                return;
            }
            /* Second level -> sidebar, keeping this page highlighted. */
            app->menu_bar_focus = true;
            app->desk_side = ui_screen_side_index(SCREEN_SETTINGS);
            audio_play(SND_BACK);
        } else if (action == IN_Y || action == IN_START) {
            app_open_tool_menu(app);
        } else if (action == IN_LB) switch_tab(app, -1);
        else if (action == IN_RB) switch_tab(app, 1);
        return;
    }

    int row_kind = 0;
    {
        char t[128], v[256];
        if (app_settings_row_info(app, app->settings_row, t, sizeof(t), v,
                                  sizeof(v), &row_kind))
            ;
        else
            row_kind = 0;
    }
    if (action == IN_UP) {
        app->settings_adjust_row = -1;
        if (app->settings_row > 0) {
            app->settings_row--;
            ui_update_settings(app);
            audio_play(SND_NAV);
        }
    } else if (action == IN_DOWN) {
        app->settings_adjust_row = -1;
        if (app->settings_row + 1 < total) {
            app->settings_row++;
            ui_update_settings(app);
            audio_play(SND_NAV);
        }
    } else if (action == IN_LEFT || action == IN_RIGHT) {
        if (row_kind == 4) {
            app->settings_adjust_row = app->settings_row;
            app_settings_adjust(app, app->settings_row,
                                action == IN_RIGHT ? 1 : -1);
            ui_update_settings(app);
            audio_play(SND_NAV);
        } else if (action == IN_LEFT) {
            app->settings_adjust_row = -1;
            app->settings_on_rail = true;
            ui_update_settings(app);
            audio_play(SND_NAV);
        }
    } else if (action == IN_CONFIRM || action == IN_A) {
        if (row_kind == 4) {
            app->settings_adjust_row =
                app->settings_adjust_row == app->settings_row
                    ? -1 : app->settings_row;
            ui_update_settings(app);
        } else {
            app->settings_adjust_row = -1;
            app_settings_activate(app, app->settings_row);
        }
        audio_play(SND_NAV_STRONG);
    } else if (action == IN_CANCEL || action == IN_B) {
        if (app->settings_adjust_row >= 0) {
            app->settings_adjust_row = -1;
            ui_update_settings(app);
            audio_play(SND_BACK);
            return;
        }
        app->settings_on_rail = true;
        ui_update_settings(app);
        audio_play(SND_BACK);
    } else if (action == IN_START || action == IN_Y) {
        app_open_tool_menu(app);
    } else if (action == IN_LB) switch_tab(app, -1);
    else if (action == IN_RB) switch_tab(app, 1);
}

/* 没有左右分栏的页面，从首行可以直接进入顶部导航；
 * 有右侧内容区的页面，只有侧栏首项允许进入，右侧内容区顶部停住。 */
static bool app_at_top_edge(App *app)
{
    UiLayout *L = &app->layout;
    if (app->screen == SCREEN_HOME ||
        ((app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES) &&
         app_layout_is_iisu())) {
        const LayoutPlugin *plugin = layout_find(theme_style()->layout);
        return plugin && plugin->at_top_edge ? plugin->at_top_edge(app) : false;
    }
    if (app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES ||
        app->screen == SCREEN_RECENT) {
        int cols = L->game_cols > 0 ? L->game_cols : 4;
        int per_page = L->game_page > 0 ? L->game_page : 8;
        return (app->game_focus % per_page) < cols;
    }
    if (app->screen == SCREEN_APPS)
        return app->app_on_categories;
    if (app->screen == SCREEN_FILES) {
        if (app->files_pick != FILES_PICK_NONE || app->files_mtp_panel)
            return false;
        return app->files_on_sidebar && app->files_side_focus == 0;
    }
    if (app->screen == SCREEN_STORE) {
        if (app->store_settings || app->store_detail ||
            app->store_task_running || app->store_search_edit)
            return false;
        return app->store_on_sidebar && app->store_side_focus == 0;
    }
    if (app->screen == SCREEN_EDITOR)
        return app->editor.focus == 0;
    if (app->screen == SCREEN_OVERVIEW)
        return true;
    if (app->screen == SCREEN_SETTINGS) {
        if (app->settings_about || app->settings_license) return false;
        return app->settings_on_rail &&
               app_settings_rail_index(app->settings_cat) == 0;
    }
    return false;
}

bool app_store_available(void)
{
    const char *env = getenv("TAIJI_STORE_BIN");
    char path[PATH_MAX];
    if (env && *env) snprintf(path, sizeof(path), "%s", env);
    else snprintf(path, sizeof(path), "/usr/bin/taiji-store");
    /* 导航只检测商店主程序；helper/后端问题由商店内部提示，避免入口被误隐藏。 */
    return access(path, X_OK) == 0;
}

void app_launch_store(App *app)
{
    if (!app_store_available()) {
        ui_toast(app, "商店未安装");
        return;
    }
    const char *env = getenv("TAIJI_STORE_BIN");
    char path[PATH_MAX];
    if (env && *env) snprintf(path, sizeof(path), "%s", env);
    else snprintf(path, sizeof(path), "/usr/bin/taiji-store");
    const char *argv[] = {path, NULL};
    spawn_detached(argv);
}

static int nav_index_for_screen(App *app)
{
    Screen want = app->screen == SCREEN_EDITOR ? SCREEN_FILES : app->screen;
    for (int i = 0; i < app->ui.nav_count; i++) {
        lv_obj_t *item = app->ui.nav_items[i];
        intptr_t v = item ? (intptr_t)lv_obj_get_user_data(item) : 0;
        if (v > 0 && (Screen)(v - 1) == want) return i;
    }
    return 0;
}

static Screen nav_screen_at(App *app, int index)
{
    if (index < 0 || index >= app->ui.nav_count) return SCREEN_HOME;
    lv_obj_t *item = app->ui.nav_items[index];
    intptr_t v = item ? (intptr_t)lv_obj_get_user_data(item) : 0;
    if (v > 0) return (Screen)(v - 1);
    if (index < 8) return app->ui.nav_screens[index];
    return SCREEN_HOME;
}

static void app_input_nav(App *app, InputAction action)
{
    int n = app->ui.nav_count > 0 ? app->ui.nav_count : 4;
    bool picking = app->files_pick != FILES_PICK_NONE;
    int only = nav_index_for_screen(app);
    if (picking) {
        app->nav_focus = only;
        ui_update_nav_focus(app);
    }
    if (action == IN_LEFT) {
        if (picking) return;
        if (app->nav_focus <= 0) {
            /* 导航栏和状态栏同一层级：继续向左进入状态栏。 */
            if (app->ui.status_item_count > 0) {
                app->nav_on_bar = false;
                app->status_on_bar = true;
                app->status_focus = app->ui.status_item_count - 1;
                ui_update_nav_focus(app);
                ui_update_status_focus(app);
                audio_play(SND_NAV);
                return;
            }
        }
        app->nav_focus = (app->nav_focus - 1 + n) % n;
        ui_update_nav_focus(app);
        audio_play(SND_NAV);
    } else if (action == IN_RIGHT) {
        if (picking) return;
        if (app->nav_focus + 1 >= n) {
            /* 最后一个导航项向右进入状态栏。 */
            if (app->ui.status_item_count > 0) {
                app->nav_on_bar = false;
                app->status_on_bar = true;
                app->status_focus = 0;
                ui_update_nav_focus(app);
                ui_update_status_focus(app);
                audio_play(SND_NAV);
                return;
            }
        }
        app->nav_focus = (app->nav_focus + 1) % n;
        ui_update_nav_focus(app);
        audio_play(SND_NAV);
    } else if (action == IN_UP) {
        /* Controller navigation never enters the top-right status cluster. */
        app->nav_on_bar = false;
        app->status_on_bar = false;
        ui_update_nav_focus(app);
        audio_play(SND_BACK);
    } else if (action == IN_DOWN || action == IN_CANCEL ||
               action == IN_B) {
        app->nav_on_bar = false;
        ui_update_nav_focus(app);
        audio_play(SND_BACK);
    } else if (action == IN_CONFIRM || action == IN_A) {
        app->nav_on_bar = false;
        if (app->screen == SCREEN_EDITOR && app->editor.active &&
            app->editor.dirty) {
            ui_update_nav_focus(app);
            app_open_confirm(app, CONFIRM_EDITOR_DISCARD, 0,
                             "放弃修改？", "有未保存的修改，离开将丢失。");
            return;
        }
        if (picking) {
            ui_update_nav_focus(app);
            audio_play(SND_BACK);
            return;
        }
        Screen target = nav_screen_at(app, app->nav_focus);
        app_goto_screen(app, target);
        audio_play(SND_NAV_STRONG);
    }
}

void app_toggle_status_bar(App *app)
{
    if (!app || app->oobe) return;
    if (app->status_on_bar) {
        app->status_on_bar = false;
        app->nav_on_bar = false;
        ui_update_status_focus(app);
        ui_update_nav_focus(app);
        audio_play(SND_BACK);
    } else if (app->ui.status_item_count > 0) {
        app->status_on_bar = true;
        app->nav_on_bar = false;
        app->status_focus = app->ui.status_item_count - 1;
        ui_update_status_focus(app);
        ui_update_nav_focus(app);
        audio_play(SND_NAV);
    }
}

static void app_input_status(App *app, InputAction action)
{
    int n = app->ui.status_item_count;
    if (n <= 0) { app->status_on_bar = false; return; }
    if (action == IN_LEFT) {
        if (app->status_focus <= 0 && app->ui.nav_count > 0) {
            /* 从状态栏最左继续向左回到导航栏最后一个入口。 */
            app->status_on_bar = false;
            app->nav_on_bar = true;
            app->nav_focus = app->ui.nav_count - 1;
            ui_update_status_focus(app);
            ui_update_nav_focus(app);
            audio_play(SND_NAV);
            return;
        }
        if (app->status_focus > 0) app->status_focus--;
        ui_update_status_focus(app);
        audio_play(SND_NAV);
    } else if (action == IN_RIGHT) {
        if (app->status_focus + 1 >= n && app->ui.nav_count > 0) {
            /* 从状态栏最右继续向右回到导航栏第一个入口。 */
            app->status_on_bar = false;
            app->nav_on_bar = true;
            app->nav_focus = 0;
            ui_update_status_focus(app);
            ui_update_nav_focus(app);
            audio_play(SND_NAV);
            return;
        }
        if (app->status_focus + 1 < n) app->status_focus++;
        ui_update_status_focus(app);
        audio_play(SND_NAV);
    } else if (action == IN_CONFIRM || action == IN_A) {
        int kind = app->ui.status_kinds[app->status_focus];
        int return_focus = app->status_focus;
        app->status_on_bar = false;
        ui_update_status_focus(app);
        app_open_control_center_view(app, kind);
        app->control_return_status = true;
        app->control_return_status_focus = return_focus;
        audio_play(SND_ENTER);
    } else if (action == IN_DOWN) {
        app->status_on_bar = false;
        app->nav_on_bar = true;
        app->nav_focus = nav_index_for_screen(app);
        ui_update_status_focus(app);
        ui_update_nav_focus(app);
        audio_play(SND_BACK);
    } else if (action == IN_CANCEL || action == IN_B) {
        app->status_on_bar = false;
        app->nav_on_bar = false;
        ui_update_status_focus(app);
        ui_update_nav_focus(app);
        audio_play(SND_BACK);
    }
}

static void app_trace(const char *fmt, ...)
{
    const char *path = getenv("ARMDECK_OSK_LOG");
    if (!path || !*path) return;
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "input ");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void app_input(App *app, InputAction action, const char *text)
{
    if (!app || action == IN_NONE) return;
    if (app && lock_screen_is_active(app) && app->modal != MODAL_POWER &&
        action != IN_VOLUME_UP && action != IN_VOLUME_DOWN &&
        action != IN_VOLUME_MUTE)
        return;
    if (!lock_screen_is_active(app)) app_auto_off_note_activity(app);
    taiji_debug_log("app_input action=%d modal=%d closing=%d screen=%d guard=%lld tick=%u",
                    (int)action, (int)app->modal, app->modal_closing,
                    (int)app->screen, (long long)g_modal_cancel_guard_ms,
                    (unsigned)lv_tick_get());
    if ((action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK ||
         action == IN_PAD_CANCEL) &&
        g_modal_cancel_guard_ms &&
        lv_tick_get() - g_modal_cancel_guard_ms < 300)
        return;
    /* Physical B / Circle always closes the control centre, even when the
     * user's face-button mapping swapped A/B or a sub-pane is open. */
    if (action == IN_PAD_BACK) {
        /* Physical B / Circle is the cancel key for whatever owns the screen:
         * dialogs close, and pages handle it like Esc (files up, back out).
         * It used to be swallowed when no modal was open, which made the
         * printed B button feel dead everywhere outside dialogs. */
        action = IN_CANCEL;
    }
    /* The app editor is drawn on its own layer and sits above every in-app
     * dialog; a cancel must close it first or the dialog underneath (e.g. the
     * search box) would swallow the key and the editor could never close. */
    if (app->modal == MODAL_APP &&
        (action == IN_CANCEL || action == IN_B)) {
        taiji_debug_log("close app editor");
        app_close_modal(app);
        return;
    }
    app_trace("action=%d modal=%d ime=%d text=%s", (int)action, app->modal,
              app->ime_visible, text ? text : "");
    if (!app->ime_handling && app->ime_visible && app->ui.keyboard &&
        (app->modal == MODAL_TEXT || app->modal == MODAL_SEARCH) &&
        (action == IN_UP || action == IN_DOWN || action == IN_LEFT ||
         action == IN_RIGHT || action == IN_PAD_CONFIRM ||
         action == IN_PAD_CANCEL)) {
        ui_ime_input(app, action);
        return;
    }
    if (action == IN_PAD_CONFIRM) action = IN_CONFIRM;
    else if (action == IN_PAD_CANCEL) action = IN_CANCEL;
    if (action == IN_VOLUME_UP || action == IN_VOLUME_DOWN) {
        int delta = action == IN_VOLUME_UP ? 5 : -5;
        /* Hardware volume keys always use the compact glass OSD, both in the
         * main UI and while an app is running.  The control-centre volume
         * card is only shown when the user opens it explicitly. */
        app_control_volume(app, delta);
        system_volume_poll(&app->sysvol);
        volume_osd_send(app, app->sysvol.percent, app->sysvol.muted);
        return;
    }
    if (action == IN_VOLUME_MUTE) {
        if (system_volume_toggle_mute(&app->sysvol)) {
            ui_update_status(app);
            volume_osd_send(app, app->sysvol.percent, app->sysvol.muted);
        } else {
            ui_toast(app, "系统音量不可用（需要 PipeWire / wpctl）");
        }
        return;
    }
    if (app->shot_preview_active) {
        if (action == IN_QUIT) app->backend.running = false;
        else gallery_standalone_preview_input(app, action);
        return;
    }
    if (app->modal_closing) return;
    if (app->control_closing) return;
    if (app->ui_suspended) {
        if (action == IN_QUIT) app->backend.running = false;
        return;
    }
    if (action == IN_SCROLL_UP) action = IN_UP;
    else if (action == IN_SCROLL_DOWN) action = IN_DOWN;
    if (action == IN_QUIT) {
        app_open_confirm(app, CONFIRM_QUIT, 0, "退出太极？", "当前设置已经自动保存。");
        return;
    }
    if (action == IN_FULLSCREEN) {
        const char *kiosk = getenv("TAIJI_KIOSK");
        if (kiosk && *kiosk == '1') {
            ui_toast(app, "Kiosk 会话模式：请用 Ctrl+Q 退出");
            return;
        }
        backend_toggle_fullscreen(&app->backend);
        if (app->modal != MODAL_NONE) ui_build_modal(app);
        return;
    }
    if (action == IN_SCAN && app->modal == MODAL_NONE && !app->oobe) {
        app_rescan(app);
        return;
    }
    /* Closing the control centre can deliver the same cancel/B a second time
     * (the overlay and the page both see it).  Swallow it for a moment so the
     * page does not move its focus to the first sidebar item. */
    if (app->modal == MODAL_NONE && app->control_closed_at &&
        (action == IN_CANCEL || action == IN_B) &&
        (uint32_t)(lv_tick_get() - app->control_closed_at) < 700)
        return;
    if (app->modal != MODAL_NONE) { modal_input(app, action, text); return; }
    if (app->oobe && app->files_pick == FILES_PICK_NONE) {
        oobe_input(app, action);
        return;
    }
    /* Flat Switch-style pages have no game-desktop main-menu preview tier:
     * clear any page hand-off so UP/DOWN never switches the whole page. */
    if (theme_style()->layout_ui.no_sidebar_preview &&
        app->screen != SCREEN_HOME && app->modal == MODAL_NONE) {
        app->menu_bar_focus = false;
        app->side_nav = false;
    }
    if (app->screen == SCREEN_EDITOR &&
        (action == IN_LB || action == IN_RB)) {
        editor_input(app, action, text);
        return;
    }
    if (action == IN_LB || action == IN_RB) {
        bool library = (app->screen == SCREEN_HOME ||
                        app->screen == SCREEN_GAMES ||
                        app->screen == SCREEN_APPS ||
                        ((app->screen == SCREEN_FAVORITES ||
                          app->screen == SCREEN_GALLERY) &&
                         app_layout_is_iisu())) &&
                       !app->menu_bar_focus && !app->status_on_bar &&
                       !app->nav_on_bar;
        if (!library) {
            int dir = action == IN_LB ? -1 : 1;
            taiji_debug_log("shoulder %s", dir < 0 ? "L" : "R");
            switch_tab(app, dir);
            return;
        }
    }
    /* The Files page keeps R2/ZR as its refresh shortcut (matching the
     * toolbar hint); the global control-centre shortcut applies elsewhere. */
    if (action == IN_RT && app->screen == SCREEN_FILES &&
        app->modal == MODAL_NONE && !app->oobe &&
        !app->files_mtp_panel && app->files_panel == FILES_PANEL_LIST) {
        input_files(app, action);
        return;
    }
    /* R2 opens the control centre from every page.  If the control modal is
     * stuck while its overlay is gone (a close path missed it), R2 recovers
     * the app first so the shortcut never becomes dead. */
    if (action == IN_RT && app->modal == MODAL_CONTROL &&
        !g_control_overlay_active && !app->oobe) {
        app_control_overlay_hide();
        ui_recover_control_overlay(app);
    }
    if (action == IN_RT && app->modal == MODAL_NONE && !app->oobe) {
        app_open_control_center_view(app, STATUS_WIFI);
        audio_play(SND_ENTER);
        return;
    }
    if (action == IN_GUIDE && app->modal == MODAL_NONE && !app->oobe) {
        app_toggle_status_bar(app);
        return;
    }
    if (app->status_on_bar) { app_input_status(app, action); return; }
    if (app->nav_on_bar) { app_input_nav(app, action); return; }
    if (app->screen == SCREEN_OVERVIEW) { input_overview(app, action); return; }
    if (action == IN_UP && app_at_top_edge(app) && app->ui.nav_count > 0 &&
        !theme_style()->layout_ui.no_sidebar_preview) {
        app->nav_on_bar = true;
        app->nav_focus = nav_index_for_screen(app);
        app->status_on_bar = false;
        ui_update_status_focus(app);
        ui_update_nav_focus(app);
        audio_play(SND_NAV);
        return;
    }
    /* While previewing pages, UP/DOWN always walks the main menu even if a
     * page build or content handler cleared menu_bar_focus. */
    if (app->side_nav && app->modal == MODAL_NONE &&
        app->screen != SCREEN_HOME &&
        !theme_style()->layout_ui.no_sidebar_preview &&
        (action == IN_UP || action == IN_DOWN)) {
        int sides = ui_glass_home_side_count();
        int next = (app->desk_side + (action == IN_UP ? sides - 1 : 1)) % sides;
        preview_side_page(app, next);
        audio_play(SND_NAV);
        return;
    }
    /* Main-menu focus: any page can hand the focus back to the left menu with
     * LEFT at the content's left edge, then UP/DOWN walks the menu. */
    if (app->menu_bar_focus && app->screen != SCREEN_HOME &&
        !theme_style()->layout_ui.no_sidebar_preview) {
        if (action == IN_UP || action == IN_DOWN) {
            int sides = ui_glass_home_side_count();
            int next = (app->desk_side + (action == IN_UP ? sides - 1 : 1)) % sides;
            preview_side_page(app, next);
            audio_play(SND_NAV);
            return;
        }
        if (action == IN_RIGHT) {
            side_preview_cancel();
            app->side_nav = false;
            app->menu_bar_focus = false;
            audio_play(SND_NAV);
            app_enter_content(app);
            return;
        } else if (action == IN_CONFIRM || action == IN_A) {
            side_preview_cancel();
            app->side_nav = false;
            app->menu_bar_focus = false;
            audio_play(SND_ENTER);
            /* Selecting a page from the main menu enters its second level
             * (location/category rail) — it must not also confirm the inner
             * row, which used to jump straight to the third level (e.g.
             * opening a folder in 文件管理). */
            app_enter_content(app);
            return;
        } else if (action == IN_CANCEL || action == IN_B) {
            side_preview_cancel();
            app->side_nav = false;
            app->menu_bar_focus = false;
            audio_play(SND_BACK);
            if (app->screen == SCREEN_GAMES ||
                app->screen == SCREEN_FAVORITES ||
                app->screen == SCREEN_RECENT)
                app_rebuild(app);
            return;
        } else {
            return;
        }
    }
    if (app->screen == SCREEN_STORE) {
        input_store(app, action, text);
        return;
    }
    if (app->screen == SCREEN_FILES) { input_files(app, action); return; }
    if (app->screen == SCREEN_GALLERY) {
        if (app_layout_is_iisu()) {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if (plugin && plugin->input) plugin->input(app, action);
        } else {
            gallery_input(app, action);
        }
        return;
    }
    if (app->screen == SCREEN_EDITOR) { editor_input(app, action, text); return; }
    if (app->screen == SCREEN_HOME ||
        ((app->screen == SCREEN_GAMES || app->screen == SCREEN_APPS ||
          app->screen == SCREEN_FAVORITES) &&
         (app_layout_is_iisu() ||
          (app->screen == SCREEN_APPS && app_layout_is_switch())))) {
        const LayoutPlugin *plugin = layout_find(theme_style()->layout);
        if (plugin && plugin->input) plugin->input(app, action);
    }
    else if (app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES || app->screen == SCREEN_RECENT) input_games(app, action);
    else if (app->screen == SCREEN_APPS) input_apps(app, action);
    else input_settings(app, action);
}

/* ── App lifecycle ────────────────────────────────────────────────────────── */

static void app_test_tokens(App *app, const char *tokens)
{
    if (!tokens || !*tokens) return;
    {
        char *copy = xstrdup(tokens);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if (strcmp(tok, "down") == 0) app_input(app, IN_DOWN, NULL);
            else if (strcmp(tok, "up") == 0) app_input(app, IN_UP, NULL);
            else if (strcmp(tok, "left") == 0) app_input(app, IN_LEFT, NULL);
            else if (strcmp(tok, "right") == 0) app_input(app, IN_RIGHT, NULL);
            else if (strcmp(tok, "confirm") == 0) app_input(app, IN_CONFIRM, NULL);
            else if (strcmp(tok, "pada") == 0) app_input(app, IN_PAD_CONFIRM, NULL);
            else if (strcmp(tok, "padb") == 0) app_input(app, IN_PAD_CANCEL, NULL);
            else if (strcmp(tok, "padback") == 0) app_input(app, IN_PAD_BACK, NULL);
            else if (strcmp(tok, "back") == 0) app_input(app, IN_CANCEL, NULL);
            else if (strcmp(tok, "x") == 0) app_input(app, IN_X, NULL);
            else if (strcmp(tok, "y") == 0) app_input(app, IN_Y, NULL);
            else if (strcmp(tok, "lb") == 0) app_input(app, IN_LB, NULL);
            else if (strcmp(tok, "rb") == 0) app_input(app, IN_RB, NULL);
            else if (strcmp(tok, "lt") == 0) app_input(app, IN_LT, NULL);
            else if (strcmp(tok, "rt") == 0) app_input(app, IN_RT, NULL);
            else if (strcmp(tok, "menu") == 0) app_input(app, IN_START, NULL);
            else if (strcmp(tok, "select") == 0) app_input(app, IN_SELECT, NULL);
            else if (strcmp(tok, "guide") == 0) app_input(app, IN_GUIDE, NULL);
            else if (strcmp(tok, "avatarpick") == 0) app_open_avatar_picker(app);
            else if (strcmp(tok, "avatarfile") == 0) app_open_avatar_picker_file(app);
            else if (strcmp(tok, "avatarreset") == 0) app_reset_avatar(app);
            else if (strncmp(tok, "avatarset:", 10) == 0) app_apply_avatar_file(app, tok + 10);
            else if (strcmp(tok, "lock") == 0) lock_screen_request_lock(app);
            else if (strcmp(tok, "lockcrt") == 0) {
                lock_screen_request_lock(app);
                lock_screen_start_crt(app);
            }
            else if (strcmp(tok, "lockwake") == 0) lock_screen_wake(app);
            else if (strcmp(tok, "autooff") == 0) app_auto_screen_off_begin(app);
            else if (strcmp(tok, "idleexpire") == 0)
                lv_timer_create(test_idle_expire_cb, 500, app);
            else if (strncmp(tok, "lockbtn:", 8) == 0) {
                int b = lock_screen_raw_button_from_name(tok + 8);
                if (b >= 0) {
                    lock_screen_handle_raw_button(app, b, true);
                    lock_screen_handle_raw_button(app, b, false);
                }
            } else if (strncmp(tok, "lockdown:", 9) == 0) {
                int b = lock_screen_raw_button_from_name(tok + 9);
                if (b >= 0) lock_screen_handle_raw_button(app, b, true);
            } else if (strncmp(tok, "lockup:", 7) == 0) {
                int b = lock_screen_raw_button_from_name(tok + 7);
                if (b >= 0) lock_screen_handle_raw_button(app, b, false);
            }
            else if (strcmp(tok, "status") == 0) app_toggle_status_bar(app);
            else if (strcmp(tok, "help") == 0) { app->modal = MODAL_HELP; ui_build_modal(app); }
            else if (strcmp(tok, "detail") == 0) { app->modal = MODAL_DETAIL; ui_build_modal(app); }
            else if (strcmp(tok, "control") == 0) app_open_control_center(app);
            else if (strcmp(tok, "power") == 0) app_open_power_menu(app);
            else if (strcmp(tok, "gamepad") == 0) { app->modal = MODAL_GAMEPAD; ui_build_modal(app); }
            else if (strcmp(tok, "overview") == 0) app_open_overview(app);
            else if (strcmp(tok, "osdtest") == 0) volume_osd_send(app, 42, false);
            else if (strcmp(tok, "battery") == 0) app_open_control_center_view(app, STATUS_BATTERY);
            else if (strcmp(tok, "padcontrol") == 0) app_open_control_center_view(app, STATUS_PAD);
            else if (strcmp(tok, "volume") == 0) app_open_control_center_view(app, STATUS_VOLUME);
            else if (strcmp(tok, "volup") == 0) app_input(app, IN_VOLUME_UP, NULL);
            else if (strcmp(tok, "voldown") == 0) app_input(app, IN_VOLUME_DOWN, NULL);
            else if (strcmp(tok, "volmute") == 0) app_input(app, IN_VOLUME_MUTE, NULL);
            else if (strcmp(tok, "search") == 0) { app->modal = MODAL_SEARCH; app->search_buf[0] = '\0'; app->search_focus = 0; ui_set_input_active(true); ui_build_modal(app); }
            else if (strcmp(tok, "text") == 0) app_open_text(app, TEXT_ROOT, 0, "添加游戏目录", "", "输入 ROM 根目录路径");
            else if (strcmp(tok, "quitconfirm") == 0) app_open_confirm(app, CONFIRM_QUIT, 0, "退出太极？", "当前设置已经自动保存。");
            else if (strcmp(tok, "mapping") == 0) { app->modal = MODAL_MAPPING; app->mapping_step = 0; backend_set_capture(true); ui_build_modal(app); }
            else if (strncmp(tok, "type:", 5) == 0) app_input(app, IN_TEXT, tok + 5);
            else if (strncmp(tok, "edit:", 5) == 0) editor_open(app, tok + 5);
            else if (strcmp(tok, "connect") == 0) {
                app_goto_screen(app, SCREEN_FILES);
                app->files_panel = FILES_PANEL_CONNECT;
                app->smb_ui.focus = 0;
                app->smb_ui.view = 0;
                app_rebuild(app);
            } else if (strcmp(tok, "manage") == 0) {
                app_goto_screen(app, SCREEN_FILES);
                app->files_panel = FILES_PANEL_MANAGE;
                smb_local_refresh(app);
                smb_service_query(app);
                app->smb_ui.focus = 0;
                app_rebuild(app);
            }
            else if (strcmp(tok, "themepick") == 0)
                app_open_choice(app, CHOICE_THEME, "选择主题");
            else if (strcmp(tok, "homechip") == 0) {
                app->desk_home = true;
                app->home_section = 0;
                app->home_focus = 0;
                app->desk_on_side = false;
                app_rebuild(app);
            }
            else if (strcmp(tok, "layoutpick") == 0)
                app_open_choice(app, CHOICE_LAYOUT, "选择布局");
            else if (strcmp(tok, "tzpick") == 0)
                app_open_choice(app, CHOICE_TIMEZONE, "选择时区");
            else if (strcmp(tok, "settings") == 0) app_goto_screen(app, SCREEN_SETTINGS);
            else if (strcmp(tok, "apps") == 0) app_goto_screen(app, SCREEN_APPS);
            else if (strcmp(tok, "store") == 0) app_goto_screen(app, SCREEN_STORE);
            else if (strcmp(tok, "gallery") == 0) app_goto_screen(app, SCREEN_GALLERY);
            else if (strcmp(tok, "favorites") == 0) app_goto_screen(app, SCREEN_FAVORITES);
            else if (strcmp(tok, "home") == 0) app_goto_screen(app, SCREEN_HOME);
        }
        free(copy);
    }
}

static void test_toast_timer_cb(lv_timer_t *t)
{
    App *app = lv_timer_get_user_data(t);
    lv_timer_delete(t);
    if (!app) return;
    ui_toast(app, "测试提示：主题已更新");
    app_rebuild(app);
}

/* Test-only: force the idle deadline to expire after the UI settles, so the
 * normal auto screen-off timeout path can be exercised without waiting. */
static void test_idle_expire_cb(lv_timer_t *t)
{
    App *app = lv_timer_get_user_data(t);
    lv_timer_delete(t);
    if (!app) return;
    int sec = app->config.auto_screen_off_sec > 0
                  ? app->config.auto_screen_off_sec : 300;
    app->idle_last_activity_ms = lv_tick_get() - (uint32_t)sec * 1000u;
    app->idle_last_mouse_ms = app->backend.mouse_last;
    app->auto_off_pending = false;
}

/* Test-only: while TAIJI_TEST_APP_EDITOR_ROW is set, drive the editor to the
 * requested row and then dismiss it with B once its screenshot is taken. */
static void test_app_editor_timer_cb(lv_timer_t *t)
{
    App *app = lv_timer_get_user_data(t);
    static int ticks;
    if (!app || ++ticks < 1) return;
    int want = 0;
    const char *row = getenv("TAIJI_TEST_APP_EDITOR_ROW");
    if (!row) { lv_timer_delete(t); return; }
    if (strcmp(row, "last") == 0) want = 10;
    else want = atoi(row);
    app->app_edit_row = want;
    ui_update_modal_app(app);
    lv_timer_delete(t);
}

static void test_modal_timer_cb(lv_timer_t *t)
{
    App *app = lv_timer_get_user_data(t);
    lv_timer_delete(t);
    if (!app) return;
    const char *tm = getenv("TAIJI_TEST_MODAL");
    if (!tm || !*tm) return;
    if (strcmp(tm, "help") == 0) app->modal = MODAL_HELP;
    else if (strcmp(tm, "menu") == 0) { app->modal = MODAL_MENU; app->menu_focus = 0; }
    else if (strcmp(tm, "confirm") == 0) { app->modal = MODAL_CONFIRM; app->confirm_purpose = CONFIRM_QUIT; }
    else if (strcmp(tm, "power") == 0) app->modal = MODAL_POWER;
    else if (strcmp(tm, "search") == 0) { app->modal = MODAL_SEARCH; app->search_focus = 0; }
    else if (strcmp(tm, "text") == 0) { app->modal = MODAL_TEXT; snprintf(app->modal_title, sizeof(app->modal_title), "输入文本"); snprintf(app->modal_body, sizeof(app->modal_body), "请输入名称"); app->text_purpose = TEXT_ROOT; }
    else if (strcmp(tm, "choice") == 0) { app->modal = MODAL_CHOICE; app->choice_purpose = CHOICE_THEME; }
    else if (strcmp(tm, "roots") == 0) app->modal = MODAL_ROOTS;
    else if (strcmp(tm, "mapping") == 0) { app->modal = MODAL_MAPPING; app->mapping_step = 0; backend_set_capture(true); }
    else if (strcmp(tm, "editor_help") == 0) app->modal = MODAL_EDITOR_HELP;
    else if (strcmp(tm, "scan") == 0) app->modal = MODAL_SCAN;
    else if (strcmp(tm, "app") == 0) { app->modal = MODAL_APP; app->app_edit_row = 0; }
    else if (strcmp(tm, "control") == 0) app->modal = MODAL_CONTROL;
    else if (strcmp(tm, "gamepad") == 0) app->modal = MODAL_GAMEPAD;
    else if (strcmp(tm, "smb_share") == 0) app->modal = MODAL_SMB_SHARE;
    else if (strcmp(tm, "detail") == 0) app->modal = MODAL_DETAIL;
    else if (strcmp(tm, "oobe_date") == 0) app->modal = MODAL_OOBE_DATE;
    if (app->modal != MODAL_NONE) {
        ui_build_modal(app);
        lv_obj_invalidate(lv_screen_active());
    }
}

/* Test-only: report vertical scroll geometry and keep the scroll hint visible
 * while a device screenshot is taken.  Enabled only by TGD_SCROLL_PROBE. */
static int scroll_probe_walk(lv_obj_t *o, int *found, bool log)
{
    if (!o) return 0;
    int best = 0;
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) &&
        (lv_obj_get_scroll_dir(o) & LV_DIR_VER)) {
        int top = lv_obj_get_scroll_top(o);
        int bot = lv_obj_get_scroll_bottom(o);
        int range = top + bot;
        if (range > 0) {
            (*found)++;
            if (log) {
                fprintf(stderr,
                        "[scrollprobe] view=%dx%d at=%d,%d content_h=%d range=%d y=%d\n",
                        lv_obj_get_width(o), lv_obj_get_height(o),
                        lv_obj_get_x(o), lv_obj_get_y(o),
                        lv_obj_get_height(o) + range, range, top);
            }
            int area = lv_obj_get_width(o) * lv_obj_get_height(o);
            if (area > best) best = area;
        }
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        int a = scroll_probe_walk(lv_obj_get_child(o, i), found, log);
        if (a > best) best = a;
    }
    return best;
}

static lv_obj_t *scroll_probe_main(lv_obj_t *o)
{
    if (!o) return NULL;
    lv_obj_t *best = NULL;
    int best_area = 0;
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) &&
        (lv_obj_get_scroll_dir(o) & LV_DIR_VER) &&
        lv_obj_get_scroll_top(o) + lv_obj_get_scroll_bottom(o) > 0) {
        best = o;
        best_area = lv_obj_get_width(o) * lv_obj_get_height(o);
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = scroll_probe_main(lv_obj_get_child(o, i));
        if (!c) continue;
        int area = lv_obj_get_width(c) * lv_obj_get_height(c);
        if (area > best_area) { best = c; best_area = area; }
    }
    return best;
}

static void scroll_probe_tick(lv_timer_t *t)
{
    App *app = lv_timer_get_user_data(t);
    if (!app) return;
    static int ticks;
    int found = 0;
    if (ticks == 0) {
        scroll_probe_walk(lv_screen_active(), &found, true);
        fprintf(stderr, "[scrollprobe] scrollable=%d\n", found);
    }
    lv_obj_t *o = scroll_probe_main(lv_screen_active());
    if (o) {
        int bot = lv_obj_get_scroll_bottom(o);
        /* Alternate by a few px so every tick emits LV_EVENT_SCROLL and the
         * auto-hiding hint stays on screen for grim. */
        if (bot > 0) lv_obj_scroll_by(o, 0, -(bot > 8 ? 8 : bot), LV_ANIM_ON);
        else lv_obj_scroll_by(o, 0, 8, LV_ANIM_ON);
        if (ticks < 3)
            fprintf(stderr, "[scrollprobe] tick=%d y=%d range=%d\n", ticks,
                    lv_obj_get_scroll_top(o),
                    lv_obj_get_scroll_top(o) + lv_obj_get_scroll_bottom(o));
    }
    ticks++;
    if (ticks == 1) lv_timer_set_period(t, 300);
}

static void tgd_cycle_cb(lv_timer_t *t)
{
    App *app = lv_timer_get_user_data(t);
    lv_timer_delete(t);
    if (!app) return;
    app_set_app_category(app, "game");
}

static void app_pre_present(void *userdata)
{
    App *app = (App *)userdata;
    if (app && lock_screen_ui_visible(app)) return;
    backdrop_push_glass();
}

void app_run(App *app)
{
    if (!backend_init(&app->backend, 1280, 720, on_backend_input, app)) {
        /* A requested renderer can be listed by SDL but still fail to create a
         * context on some drivers (e.g. a broken GLES stack). Retry once with
         * SDL's automatic driver selection instead of leaving the session dead. */
        const char *requested = getenv("SDL_RENDER_DRIVER");
        if (requested && *requested) {
            fprintf(stderr, "[taiji] renderer '%s' failed to start, retrying with auto\n", requested);
            unsetenv("SDL_RENDER_DRIVER");
            if (!backend_init(&app->backend, 1280, 720, on_backend_input, app)) {
                fprintf(stderr, "failed to initialize SDL backend\n");
                return;
            }
        } else {
            fprintf(stderr, "failed to initialize SDL backend\n");
            return;
        }
    }
    backend_set_pre_present(&app->backend, app_pre_present, app);
    backend_set_lock_input(&app->backend, on_backend_lock_input, app);
    app_refresh_modes_load(app);
    if (app->config.refresh_hz > 0 &&
        !app_refresh_mode_supported(app->config.refresh_hz))
        app->config.refresh_hz = 0;
    backend_set_refresh_limit(&app->backend, app->config.refresh_hz);

    system_status_poll(&app->sys);
    system_volume_poll(&app->sysvol);
    /* The status bar uses the radio switch state (not just whether a network
     * is associated) to draw the "off" slash.  Seed it before the first frame
     * so an enabled radio never starts out looking disabled. */
    network_wifi_radio(&app->wifi.enabled, &app->wifi.available);
    bluetooth_radio(&app->bt);
    perf_poll(&app->perf);
    gpu_poll(&app->gpu);
    fan_poll(&app->fan);
    gamepad_profile_refresh_status();

    /* Kiosk / fullscreen session startup is kept in the application layer so the
     * SDL display backend itself stays unchanged. */
    const char *kiosk_env = getenv("TAIJI_KIOSK");
    const char *fs_env = getenv("TAIJI_FULLSCREEN");
    if ((kiosk_env && *kiosk_env == '1') || (fs_env && *fs_env == '1')) {
        SDL_SetWindowFullscreen(app->backend.window, SDL_WINDOW_FULLSCREEN);
        app->backend.fullscreen = true;
        if (kiosk_env && *kiosk_env == '1') {
            SDL_SetWindowBordered(app->backend.window, SDL_FALSE);
            SDL_SetWindowAlwaysOnTop(app->backend.window, SDL_TRUE);
        }
    } else {
        SDL_Rect usable;
        const char *allow_big = getenv("TAIJI_TEST_ALLOW_OVERSIZE");
        if ((!allow_big || *allow_big != '1') && SDL_GetDisplayUsableBounds(0, &usable) == 0) {
            int ww = 0, wh = 0;
            SDL_GetWindowSize(app->backend.window, &ww, &wh);
            if (ww > usable.w || wh > usable.h) {
                if (ww > usable.w) ww = usable.w;
                if (wh > usable.h) wh = usable.h;
                SDL_SetWindowSize(app->backend.window, ww, wh);
                SDL_SetWindowPosition(app->backend.window, SDL_WINDOWPOS_CENTERED,
                                      SDL_WINDOWPOS_CENTERED);
            }
        }
    }
    SDL_ShowCursor();
    backend_refresh_size(&app->backend);
    app->backend.resized = false;

    extern const char *present_backend_name(void);
    const char *gpu_name = present_backend_name();
    if (gpu_name && *gpu_name) {
        snprintf(app->renderer_name, sizeof(app->renderer_name), "%s", gpu_name);
        snprintf(app->renderer_info, sizeof(app->renderer_info), "%s", gpu_name);
        fprintf(stderr, "[taiji] GPU presenter: %s\n", app->renderer_info);
    } else {
        snprintf(app->renderer_name, sizeof(app->renderer_name), "unknown");
        app->renderer_info[0] = '\0';
    }

    theme_init();
    glass_backend_init();
    app_apply_theme_style(app);
    audio_init();
    audio_set_enabled(app->config.sound);
    audio_set_volume(app->config.volume);
    present_set_reduce_motion(app->config.reduce_motion);
    app_apply_focus_style(app);
    app_apply_system_scale(app);
    app_apply_gamepad_config(app);
    app_update_pad_labels(app);

    if (!app->oobe) {
        /* Load the cached library and show the UI immediately.  Scanning on
         * startup used to run synchronously behind a splash screen, so a slow
         * or unreachable ROM root left the whole desktop stuck on "正在更新
         * 游戏库".  Scan in the background instead and refresh when it ends. */
        bool have_cache = library_load_cache(&app->library);
        if (!have_cache) library_init(&app->library);
        if (!have_cache ||
            (app->config.scan_on_start && app->config.root_count > 0))
            app_start_background_scan(app);
    }

    /* The glass home focuses a game inside the grid, not a collection. */
    app->home_focus = 0;
    app_sync_avatar_path(app);
    app_rebuild(app);
    app_apply_saved_tuning(app);
    scx_startup(app);
    const char *start_screen = app->oobe ? NULL : getenv("TAIJI_START_SCREEN");
    if (start_screen) {
        if (strcmp(start_screen, "settings") == 0) app_goto_screen(app, SCREEN_SETTINGS);
        else if (strcmp(start_screen, "favorites") == 0) app_goto_screen(app, SCREEN_FAVORITES);
        else if (strcmp(start_screen, "recent") == 0) app_goto_screen(app, SCREEN_RECENT);
        else if (strcmp(start_screen, "apps") == 0) app_goto_screen(app, SCREEN_APPS);
        else if (strcmp(start_screen, "store") == 0) app_goto_screen(app, SCREEN_STORE);
        else if (strcmp(start_screen, "files") == 0) app_goto_screen(app, SCREEN_FILES);
        else if (strcmp(start_screen, "gallery") == 0) app_goto_screen(app, SCREEN_GALLERY);
        else if (strcmp(start_screen, "overview") == 0) app_open_overview(app);
        else if (strcmp(start_screen, "editor") == 0) {
            const char *ef = getenv("TAIJI_EDITOR_FILE");
            if (!ef || !*ef) ef = "/tmp/taiji-editor-demo.txt";
            FILE *fp = fopen(ef, "a");
            if (fp) {
                fputs("# 太极编辑器示例\n\n这是一个玻璃面板中的文本编辑区。\n", fp);
                fclose(fp);
            }
            editor_open(app, ef);
        }
        else if (strcmp(start_screen, "games") == 0) {
            const char *collection = getenv("TAIJI_START_COLLECTION");
            app_enter_collection(app, collection && *collection ? collection : "all");
            if (collection && strcmp(collection, "all") != 0) {
                /* focus the first game of the collection */
            }
        }
    }
    app_test_tokens(app, getenv("TAIJI_TEST_ACTION"));
    {
        const char *tm = getenv("TAIJI_TEST_MODAL");
        if (tm && *tm) {
            if (strcmp(tm, "help") == 0) app->modal = MODAL_HELP;
            else if (strcmp(tm, "menu") == 0) { app->modal = MODAL_MENU; app->menu_focus = 0; }
            else if (strcmp(tm, "confirm") == 0) { app->modal = MODAL_CONFIRM; app->confirm_purpose = CONFIRM_QUIT; }
            else if (strcmp(tm, "power") == 0) app->modal = MODAL_POWER;
            if (app->modal != MODAL_NONE) ui_build_modal(app);
        }
        /* Test screenshot staging: open the app editor on a chosen row so a
         * screenshot shows either the top or the scrolled-to-bottom list. */
        if (getenv("TAIJI_TEST_APP_EDITOR")) {
            app_goto_screen(app, SCREEN_APPS);
            app_rebuild(app);
            app->app_edit_index = 0;
            app->app_edit_row = 0;
            app->modal = MODAL_APP;
            ui_build_modal(app);
        }
        if (tm && *tm) lv_timer_create(test_modal_timer_cb, 800, app);
        if (getenv("TAIJI_TEST_APP_EDITOR_ROW"))
            lv_timer_create(test_app_editor_timer_cb, 900, app);
        if (getenv("TAIJI_TEST_TOAST"))
            lv_timer_create(test_toast_timer_cb, 1500, app);
    }
    {
        const char *probe = getenv("TGD_FONT_PROBE");
        if (probe && *probe == '2')
            ui_font_probe_table(app, FONT_SM,
                                "这是一个玻璃面板中的文本编辑区。");
        else if (probe && *probe == '1')
            ui_build_font_probe(app);
    }
    if (getenv("TGD_TEST_CYCLE"))
        lv_timer_create(tgd_cycle_cb, 3000, app);
    if (!getenv("TAIJI_NO_PREBUILD"))
        (void)0; /* prebuild disabled for memory */
    power_lock_startup(app);
    app->idle_last_activity_ms = lv_tick_get();
    app->idle_last_mouse_ms = app->backend.mouse_last;
    app->auto_off_pending = false;
    app->auto_off_pending_since = 0;
    if (app->exit_code == 0) app->backend.running = true;
    const char *shot_path = getenv("TAIJI_SCREENSHOT");
    uint32_t shot_start = lv_tick_get();
    const char *resize_env = getenv("TAIJI_TEST_RESIZE");
    int resize_w = 0, resize_h = 0, resize_done = 0;
    bool status_click_done = false;
    bool volume_click_done = false;
    if (resize_env && sscanf(resize_env, "%dx%d", &resize_w, &resize_h) != 2) {
        resize_w = resize_h = 0;
    }

    {
        const char *probe_scroll = getenv("TGD_SCROLL_PROBE");
        if (probe_scroll && *probe_scroll == '1')
            lv_timer_create(scroll_probe_tick, 2000, app);
    }

    uint32_t last_runtime_poll = 0;
    uint32_t last_status_poll = 0;
    uint32_t last_volume_poll = 0;
    uint32_t last_power_poll = 0;
    uint32_t last_desktop_watch = 0;
    desktop_watch_init();
    control_cmd_open();
    dialog_cmd_open();
    /* A previous Taiji instance may have exited while a compositor-layer
     * dialog or control sheet was visible; start with clean layers so no
     * stale sheet can sit above the new UI and swallow input. */
    dialog_overlay_send("hide");
    control_overlay_send("hide");
    app->desktop_recheck_at = lv_tick_get() + 3000;
    bluetooth_scan_async(false);
    while (app->backend.running) {
        backend_poll(&app->backend);
        power_lock_tick(app);
        app_auto_screen_off_tick(app);
        external_osk_poll(app);
        control_cmd_poll(app);
        dialog_cmd_poll(app);
        /* If the control-centre overlay closed (or a child dialog dismissed
         * it) without another modal taking over, resume the paused app. */
        if (app->control_app_overlay_active && app->modal == MODAL_NONE)
            app_finish_control_app_overlay(app);
        /* While the control-centre layer owns the screen, the main LVGL
         * refresh is paused, so handle a tap outside the sheet directly from
         * the raw backend pointer state and dismiss the control centre. */
        if (app->modal == MODAL_CONTROL && g_control_overlay_active &&
            !app->modal_closing && !app->control_closing &&
            app->backend.mouse_released) {
            int px = app->backend.mouse_x;
            int py = app->backend.mouse_y;
            app->backend.mouse_released = false;
            app->backend.mouse_pressed = false;
            app->backend.mouse_down = false;
            if (!app_control_point_inside_panel(app, px, py))
                app_close_modal(app);
        }
        /* Prioritize key input: finish the frame for the just-handled input
         * before background scans/polls and before the regular frame path. */
        bool early_presented = false;
        if (g_input_fresh) {
            g_input_fresh = false;
            bool ov_active_now = g_control_overlay_active &&
                                 app->modal == MODAL_CONTROL &&
                                 !app->modal_closing;
            bool power_layer_now = app->modal == MODAL_POWER &&
                                   !app->modal_closing;
            if (!app->ui_suspended && !ov_active_now && !power_layer_now) {
                ui_modal_render_tick(app);
                lv_timer_handler();
                if (!app->ui_suspended) {
                    lv_refr_now(NULL);
                    ui_tick(app);
                    if (!app->ui_suspended) {
                        lv_refr_now(NULL);
                        backend_present(&app->backend);
                        early_presented = true;
                    }
                }
            }
        }
        {
            static long cmd_off;
            const char *cmdfile = getenv("TAIJI_TEST_CMDS");
            if (cmdfile && *cmdfile) {
                int cfd = open(cmdfile, O_RDONLY | O_CLOEXEC);
                if (cfd >= 0) {
                    off_t sz = lseek(cfd, 0, SEEK_END);
                    if (sz < cmd_off) cmd_off = 0; /* file was truncated */
                    if (sz > cmd_off) {
                        char cb[512];
                        size_t want = (size_t)(sz - cmd_off);
                        if (want > sizeof(cb) - 1) want = sizeof(cb) - 1;
                        lseek(cfd, (off_t)cmd_off, SEEK_SET);
                        ssize_t got = read(cfd, cb, want);
                        if (got > 0) {
                            cb[got] = 0;
                            /* A read can split a line; keep the tail for the
                             * next pass instead of acting on half a token. */
                            size_t keep = 0;
                            for (size_t k = 0; k < (size_t)got; ++k)
                                if (cb[k] == '\n') keep = k + 1;
                            static char linebuf[512];
                            static size_t line_len;
                            memcpy(linebuf + line_len, cb, keep);
                            line_len += keep;
                            cb[keep] = 0;
                            char *save2 = NULL;
                            char partial[512];
                            size_t partial_len = (size_t)got - keep;
                            if (partial_len >= sizeof(partial)) partial_len = 0;
                            if (partial_len) memcpy(partial, cb + keep, partial_len);
                            line_len = 0;
                            for (char *ln = strtok_r(linebuf, "\n", &save2); ln;
                                 ln = strtok_r(NULL, "\n", &save2))
                                app_test_tokens(app, ln);
                            /* Keep the unterminated tail for the next read. */
                            if (partial_len) {
                                memcpy(linebuf, partial, partial_len);
                                line_len = partial_len;
                            }
                            cmd_off += got;
                        }
                    }
                    close(cfd);
                }
            }
        }
        if (!lock_screen_is_active(app)) {
            app_scan_poll(app);
            app_desktop_scan_poll(app);
            app_update_poll(app);
        }
        sig_atomic_t volume_sig = g_volume_signal;
        if (volume_sig) {
            g_volume_signal = 0;
            if (volume_sig == 1) app_input(app, IN_VOLUME_UP, NULL);
            else if (volume_sig == 2) app_input(app, IN_VOLUME_DOWN, NULL);
            else if (volume_sig == 3) app_input(app, IN_VOLUME_MUTE, NULL);
        }
        if (lv_tick_get() - last_runtime_poll > 150) {
            last_runtime_poll = lv_tick_get();
            bool lock_busy = lock_screen_is_active(app);
            if (app->oobe) ui_oobe_tick(app);
            /* Do not auto-resume/rebuild the hidden page during the brief
             * interval between taiji-overview pausing the app and its
             * explicit overview_request being consumed below: that extra
             * rebuild would commit an old Taiji frame just before the
             * overview frame and can flash the previous page. */
            char pending_req[PATH_MAX];
            bool incoming_session =
                session_request_pending("overview_request", pending_req,
                                        sizeof(pending_req)) ||
                session_request_pending("return_request", pending_req,
                                        sizeof(pending_req));
            if (!incoming_session && !lock_busy) app_refresh_runtime(app);
            if (!lock_busy) app_files_poll(app);
            if (!lock_busy) app_jl_brightness_poll(app);
#ifdef __linux__
            {
                static uint32_t last_trim;
                uint32_t now_trim = lv_tick_get();
                if (!lock_busy && now_trim - last_trim >= 8000) {
                    last_trim = now_trim;
                    malloc_trim(0);
                }
            }
#endif
            if (!lock_busy && app->jl_refresh_at &&
                (int32_t)(lv_tick_get() - app->jl_refresh_at) >= 0) {
                app->jl_refresh_at = 0;
                if (app->jl.supported) {
                    app_jl_refresh_status(app);
                    if (app->modal == MODAL_CONTROL)
                        ui_refresh_control_modal(app);
                    else if (app->screen == SCREEN_SETTINGS &&
                             app->settings_cat == 11 && app->modal == MODAL_NONE)
                        ui_update_settings(app);
                }
            }
            if (!lock_busy) {
                int scx_ev = scx_poll(app);
                if (scx_ev & (SCX_POLL_CHANGED | SCX_POLL_OK | SCX_POLL_FAIL)) {
                    if (app->modal == MODAL_CONTROL && !app->control_closing)
                        ui_refresh_control_modal(app);
                    else if (app->screen == SCREEN_SETTINGS &&
                             app->modal == MODAL_NONE &&
                             app->settings_cat == 9)
                        ui_update_settings(app);
                }
                if (scx_ev & SCX_POLL_OK) {
                    if (!app->scx.last_startup) {
                        char smsg[192];
                        snprintf(smsg, sizeof(smsg), "已切换 CPU 调度器：%s",
                                 scx_sched_label(app->scx.saved_sched));
                        ui_toast(app, smsg);
                    }
                }
                if (scx_ev & SCX_POLL_FAIL) {
                    fprintf(stderr, "[scx] switch failed: %s\n",
                            app->scx.error);
                    if (!app->scx.last_startup)
                        ui_toast(app, "CPU 调度器切换失败，已回退 EEVDF");
                    else
                        ui_toast(app, "CPU 调度器恢复失败，已回退 EEVDF");
                }
            }
            if (!lock_busy && app->screen == SCREEN_STORE) {
                app_store_poll(app);
                if (app->store_task_running) app_rebuild(app);
            }
        }
        static uint32_t last_pad_poll = 0;
        if (lv_tick_get() - last_pad_poll > 500) {
            last_pad_poll = lv_tick_get();
            app_update_pad_labels(app);
        }
        {
            /* Pick up avatar changes made by KDE/GNOME/AccountsService or
             * ~/.face from outside Taiji. */
            static uint32_t last_avatar_poll = 0;
            if (!app->oobe && lv_tick_get() - last_avatar_poll > 4000) {
                last_avatar_poll = lv_tick_get();
                if (!lock_screen_is_active(app) && !app->ui_suspended &&
                    app->modal == MODAL_NONE) {
                    char old_path[PATH_MAX];
                    snprintf(old_path, sizeof(old_path), "%s", app->avatar_path);
                    app_sync_avatar_path(app);
                    if (strcmp(old_path, app->avatar_path) != 0) {
                        ui_invalidate_all();
                        app_rebuild(app);
                    }
                }
            }
        }
        {
            static uint32_t last_wifi_poll = 0;
            if (lv_tick_get() - last_wifi_poll > 100) {
                last_wifi_poll = lv_tick_get();
                bool changed = false;
                int old_count = app->control_radio == 1 ? app->bt.count
                                                        : app->wifi.count;
                bool wifi_taken = false, bt_taken = false;
                WifiState ws;
                if (network_wifi_scan_take(&ws)) {
                    wifi_preserve_order(&ws, &app->wifi);
                    app->wifi = ws;
                    wifi_taken = true;
                    changed = true;
                }
                BtState bs;
                if (bluetooth_scan_take(&bs)) {
                    bt_preserve_order(&bs, &app->bt);
                    bt_taken = true;
                    if (memcmp(&app->bt, &bs, sizeof(bs)) != 0) {
                        app->bt = bs;
                        changed = true;
                    }
                }
                char bt_msg[256];
                if (bluetooth_action_take(bt_msg, sizeof(bt_msg))) {
                    if (bt_msg[0]) ui_toast(app, bt_msg);
                    bluetooth_scan_async(true);
                    changed = true;
                }
                if (changed) {
                    int count = app->control_row == 1 ?
                        app->bt.count : app->wifi.count;
                    if (app->control_row < 2 && app->control_focus >= count)
                        app->control_focus = count > 0 ? count - 1 : 0;
                    /* Do not rebuild the device list while the user is
                     * navigating it: a background Wi-Fi scan would reorder
                     * rows and yank the scroll position around. */
                    if (app->modal == MODAL_CONTROL && !app->modal_closing &&
                        app->control_view == STATUS_WIFI) {
                        if (app->control_col == 0 || app->control_row >= 2)
                            ui_refresh_control_modal(app);
                        else if (old_count == 0 && count > 0)
                            /* The list was empty when the user entered it; fill
                             * the overlay now that the async scan has results,
                             * without rebuilding the hidden in-app modal. */
                            app_control_overlay_update(app);
                    } else if (app->screen == SCREEN_SETTINGS &&
                               app->modal == MODAL_NONE &&
                               app->settings_cat == 8) {
                        bool live_submenu =
                            app->settings_submenu == CHOICE_WIFI_NETWORK ||
                            app->settings_submenu == CHOICE_BT_DEVICE;
                        if (live_submenu) {
                            int n = app_settings_submenu_count(app);
                            if (n <= 0)
                                app->settings_submenu_focus = 0;
                            else if (app->settings_submenu_focus >= n)
                                app->settings_submenu_focus = n - 1;
                            if (app->settings_submenu_focus < 0)
                                app->settings_submenu_focus = 0;
                            app_rebuild(app);
                        } else {
                            ui_update_settings(app);
                        }
                    }
                    ui_update_status(app);
                }
                static bool last_wifi_scanning, last_bt_scanning;
                bool wifi_scanning = network_wifi_scanning();
                bool bt_scanning = bluetooth_scanning();
                if (wifi_taken && !wifi_scanning)
                    app_settings_scan_finished(app, 1);
                if (bt_taken && !bt_scanning)
                    app_settings_scan_finished(app, 2);
                if (app->modal == MODAL_CONTROL && !app->modal_closing &&
                    app->control_view == STATUS_WIFI &&
                    (wifi_scanning != last_wifi_scanning ||
                     bt_scanning != last_bt_scanning)) {
                    if (g_control_overlay_active)
                        app_control_overlay_update(app);
                    else
                        ui_refresh_control_modal(app);
                }
                last_wifi_scanning = wifi_scanning;
                last_bt_scanning = bt_scanning;
                if (app->modal == MODAL_CONTROL && !app->modal_closing &&
                    app->control_view == STATUS_WIFI &&
                    app->control_radio == 1) {
                    static uint32_t last_bt_idle = 0;
                    if (lv_tick_get() - last_bt_idle > 5000) {
                        last_bt_idle = lv_tick_get();
                        bluetooth_scan_async(false);
                    }
                }
            }
        }
        {
            /* Guide / Home: short press opens the status bar, holding it
             * (~450 ms) opens the overview. */
            static bool prev_guide;
            static bool long_fired;
            static int64_t down_at;
            bool gd = app->backend.controller &&
                      backend_controller_button(&app->backend,
                                                SDL_CONTROLLER_BUTTON_GUIDE);
            if (lock_screen_is_active(app)) {
                prev_guide = gd;
                long_fired = false;
                down_at = 0;
            } else {
                if (gd && !prev_guide) {
                    down_at = lv_tick_get();
                    long_fired = false;
                    if (!app->oobe) app_capture_self_preview_async();
                } else if (gd && !long_fired && !app->oobe &&
                           lv_tick_get() - down_at >= 450) {
                    long_fired = true;
                    app_open_overview(app);
                    audio_play(SND_ENTER);
                } else if (!gd && prev_guide) {
                    if (!long_fired && !app->oobe && app->modal == MODAL_NONE)
                        app_toggle_status_bar(app);
                    long_fired = false;
                }
                prev_guide = gd;
            }
        }
        if (app->modal == MODAL_GAMEPAD) {
            static uint32_t last_gamepad_poll = 0;
            if (lv_tick_get() - last_gamepad_poll > 50) {
                last_gamepad_poll = lv_tick_get();
                ui_gamepad_poll(app);
            }
        }
        {
            static uint32_t last_gpad_poll = 0;
            if (lv_tick_get() - last_gpad_poll > 120) {
                last_gpad_poll = lv_tick_get();
                char gmsg[192];
                bool gstatus = gamepad_profile_poll_status();
                int gres = gamepad_profile_tick(gmsg, sizeof(gmsg));
                if (gres != 0) {
                    ui_toast(app, gmsg[0] ? gmsg : "手柄预设切换完成");
                    if (app->modal == MODAL_CONTROL) {
                        ui_refresh_control_modal(app);
                    } else if (app->modal == MODAL_CHOICE &&
                               app->choice_purpose == CHOICE_GAMEPAD_PROFILE) {
                        ui_refresh_modal(app);
                    } else if (app->screen == SCREEN_SETTINGS &&
                               app->modal == MODAL_NONE) {
                        ui_update_settings(app);
                    }
                } else if (gstatus) {
                    if (app->modal == MODAL_CONTROL) {
                        ui_refresh_control_modal(app);
                    } else if (app->modal == MODAL_CHOICE &&
                               app->choice_purpose == CHOICE_GAMEPAD_PROFILE) {
                        ui_refresh_modal(app);
                    } else if (app->screen == SCREEN_SETTINGS &&
                               app->modal == MODAL_NONE) {
                        ui_update_settings(app);
                    }
                }
            }
        }
        if (lv_tick_get() - last_power_poll > 200) {
            last_power_poll = lv_tick_get();
            char power_path[512];
            if (!app->ui_suspended &&
                power_request_pending(power_path, sizeof(power_path))) {
                unlink(power_path);
                if (app->modal != MODAL_POWER) app_open_power_menu(app);
            }
        }
        {
            static uint32_t last_session_poll = 0;
            if (lv_tick_get() - last_session_poll > 10) {
                last_session_poll = lv_tick_get();
                char req[512];
                if (app->oobe) {
                    /* 初始设置期间忽略概览/返回请求，避免盖住 OOBE 或关掉日期弹窗。 */
                    session_request_clear("overview_request");
                    session_request_clear("return_request");
                } else if (lock_screen_is_active(app)) {
                    /* Lock owns the screen: drop requests that would change or
                     * overlay the cached page underneath. */
                    static const char *const drop_reqs[] = {
                        "overview_request", "return_request", "overview_play",
                        "overview_reveal", "close_overview_request",
                        "render_overview_home", "task_open_switch",
                        "control_center_request", "shot_preview_request",
                    };
                    for (size_t di = 0;
                         di < sizeof(drop_reqs) / sizeof(drop_reqs[0]); di++)
                        session_request_clear(drop_reqs[di]);
                } else {
                    /* taiji-overview writes both requests at once.  Read them
                     * together so opening the overview is a single rebuild
                     * instead of "resume + close + rebuild". */
                    char ovreq[512];
                    bool want_overview =
                        session_request_pending("overview_request", ovreq, sizeof(ovreq));
                    if (want_overview) session_request_clear("overview_request");
                    bool want_return =
                        session_request_pending("return_request", req, sizeof(req));
                    if (want_return) session_request_clear("return_request");
                    char playreq[512];
                    if (session_request_pending("overview_play", playreq, sizeof(playreq))) {
                        session_request_clear("overview_play");
                        ui_overview_play_zoom(app);
                    }
                    if (app->screen == SCREEN_OVERVIEW &&
                        app->overview_zoom_pending && g_overview_opened_at &&
                        lv_tick_get() - g_overview_opened_at > 1500) {
                        /* The helper never asked to play (or died); drop the
                         * paused transition so the overview is usable. */
                        ui_overview_play_zoom(app);
                    }
                    if (session_request_pending("overview_reveal", req, sizeof(req))) {
                        session_request_clear("overview_reveal");
                        if (app->screen == SCREEN_OVERVIEW) {
                            app->overview_transition = false;
                            ui_overview_reveal();
                        }
                    }
                    if (session_request_pending("close_overview_request", req, sizeof(req))) {
                        session_request_clear("close_overview_request");
                        if (app->screen == SCREEN_OVERVIEW) {
                            /* Only leave the page here; the helper changes the
                             * output scale under the cover and then asks for
                             * the native home to be built. */
                            app_close_overview_finish(app, false, false);
                            g_overview_task_busy = false;
                            overview_write_ack("overview_close_ready");
                        }
                    }
                    if (session_request_pending("render_overview_home", req, sizeof(req))) {
                        session_request_clear("render_overview_home");
                        if (app->screen != SCREEN_OVERVIEW) {
                            app_rebuild(app);
                            g_close_home_present_pending = true;
                        }
                    }
                    if (session_request_pending("task_open_switch", req, sizeof(req))) {
                        session_request_clear("task_open_switch");
                        if (app->screen == SCREEN_OVERVIEW) app_task_open_switch(app);
                        else g_overview_task_busy = false;
                    }
                    if (want_return || want_overview) {
                        if (app->ui_suspended)
                            app_set_ui_suspended_ex(app, false, !want_overview);
                        if (want_return && !want_overview &&
                            app->screen == SCREEN_OVERVIEW)
                            app_close_overview(app);
                        if (want_overview) {
                            g_overview_summon_request = overview_consume_summon_request();
                            app_open_overview(app);
                            g_overview_summon_request = false;
                        }
                    }
                    if (session_request_pending("control_center_request", req, sizeof(req))) {
                        session_request_clear("control_center_request");
                        app_open_control_center_overlay(app);
                    }
                    /* Capture key pressed while the saved-card OSD is up:
                     * host the interactive preview in Taiji so the controller
                     * can delete or keep the shot. */
                    if (session_request_pending("shot_preview_request", req, sizeof(req))) {
                        size_t plen = 0;
                        char *pdata = read_file(req, &plen);
                        session_request_clear("shot_preview_request");
                        (void)plen;
                        char shot_path[PATH_MAX];
                        shot_path[0] = '\0';
                        if (pdata) {
                            size_t n = strlen(pdata);
                            while (n > 0 && (pdata[n-1] == '\n' || pdata[n-1] == '\r' ||
                                             pdata[n-1] == ' ' || pdata[n-1] == '\t'))
                                pdata[--n] = '\0';
                            snprintf(shot_path, sizeof(shot_path), "%s", pdata);
                        }
                        free(pdata);
                        /* Do not stack a preview while one is already open:
                         * the new capture would contain the preview overlay
                         * and display it recursively. */
                        if (!app->shot_preview_active && !gallery_preview_active())
                            app_open_shot_preview(app, shot_path);
                        osd_send("hide");
                    }
                }
                if (session_request_pending("brightness_request", req, sizeof(req))) {
                    size_t blen = 0;
                    char *bdata = read_file(req, &blen);
                    session_request_clear("brightness_request");
                    int delta = bdata ? atoi(bdata) : 0;
                    free(bdata);
                    if (delta) {
                        app_brightness_step(app, delta);
                        app_auto_off_note_activity(app);
                    }
                }
            }
        }
        if (lv_tick_get() - last_volume_poll > 2000 &&
            !input_recent(250)) {
            last_volume_poll = lv_tick_get();
            system_volume_poll(&app->sysvol);
            ui_update_status(app);
            if (app->modal == MODAL_CONTROL && app->control_view == STATUS_VOLUME)
                ui_update_volume_modal(app);
            else if (app->screen == SCREEN_SETTINGS &&
                     app->modal == MODAL_NONE && app->settings_cat == 10)
                ui_update_settings(app);
        }
        if (app->control_osd && app->modal == MODAL_CONTROL &&
            app->control_view == STATUS_VOLUME && !app->modal_closing &&
            (int32_t)(lv_tick_get() - app->control_osd_until) >= 0) {
            app->control_osd = false;
            app_close_modal(app);
        }
        if (!app->ui_suspended && !lock_screen_is_active(app) &&
            lv_tick_get() - last_desktop_watch > 500) {
            last_desktop_watch = lv_tick_get();
            if (desktop_watch_poll()) {
                app_desktop_scan_start(app, false);
                app->desktop_recheck_at = lv_tick_get() + 3000;
            }
        }
        if (!lock_screen_is_active(app) && app->desktop_recheck_at &&
            (int32_t)(lv_tick_get() - app->desktop_recheck_at) >= 0) {
            app->desktop_recheck_at = 0;
            app_desktop_scan_start(app, false);
        }
        if (!lock_screen_is_active(app) &&
            app->apps_refresh_pending && app->screen == SCREEN_APPS &&
            app->modal == MODAL_NONE && !app->modal_closing) {
            app->apps_refresh_pending = false;
            app->app_badge = false;
            app_filter_apps(app);
            if (app->app_focus >= app->app_filter_count)
                app->app_focus = app->app_filter_count > 0 ?
                                app->app_filter_count - 1 : 0;
            app_rebuild(app);
            ui_update_app_badge(app);
        }
        if (!app->oobe && app->config.theme_auto && !lock_screen_is_active(app) &&
            lv_tick_get() - app->theme_auto_check > 15000) {
            app->theme_auto_check = lv_tick_get();
            if (app->modal == MODAL_NONE && !app->ui_suspended) {
                int preset = app_theme_preset(app);
                if (preset != app->active_theme) {
                    app->active_theme = preset;
                    theme_set_preset(preset);
                    if (app->config.layout_name[0])
                        theme_apply_layout(app->config.layout_name);
                    /* Fonts may be recreated by the new theme; drop cached
                     * page trees that still point at the old lv_font_t's. */
                    ui_invalidate_all();
                    app_rebuild(app);
                }
            }
        }
        if (lv_tick_get() - last_status_poll > 10000 &&
            !input_recent(250)) {
            last_status_poll = lv_tick_get();
            system_status_poll(&app->sys);
            network_wifi_radio(&app->wifi.enabled, &app->wifi.available);
            fan_poll(&app->fan);
            perf_poll(&app->perf);
            gpu_poll(&app->gpu);
            ui_update_status(app);
        }
        {
            /* The compositor writes its wallpaper marker a moment after the
             * session starts.  If the UI booted before that, it built the
             * opaque fallback; rebuild once the capability appears. */
            static uint32_t last_wp_check;
            if (lv_tick_get() - last_wp_check > 500) {
                last_wp_check = lv_tick_get();
                if (backdrop_wallpaper_state_changed() &&
                    app->modal == MODAL_NONE && !lock_screen_is_active(app) &&
                    !app->ui_suspended && !app->oobe) {
                    app_rebuild(app);
                }
            }
        }
        if (app->backend.resized && !lock_screen_is_active(app)) {
            app->backend.resized = false;
            /* While a game app is in front, the compositor changes the
             * output scale and resizes our window.  Rebuilding the hidden UI
             * at 1280x720 and then back at 1920x1080 made it visibly shrink
             * toward the top-left during launch.  Defer the rebuild until
             * the UI is resumed. */
            if (!app->ui_suspended) {
                ui_invalidate_all();
                app_rebuild(app);
            }
        }

        if (app->modal == MODAL_MAPPING) {
            int captured = backend_take_captured_button();
            if (captured >= 0) {
                if (app->mapping_step >= 0 && app->mapping_step < 4) {
                    app->mapping_values[app->mapping_step] = captured;
                    app->mapping_step++;
                }
                if (app->mapping_step >= 4) {
                    app->config.custom_mapping = true;
                    app->config.map_confirm = app->mapping_values[0];
                    app->config.map_cancel = app->mapping_values[1];
                    app->config.map_menu1 = app->mapping_values[2];
                    app->config.map_menu2 = app->mapping_values[3];
                    app_save_settings(app);
                    backend_set_capture(false);
                    app_close_modal(app);
                    app_rebuild(app);
                    ui_toast(app, "自定义按键映射已保存");
                } else {
                    ui_build_modal(app);
                }
            }
        }

        if (resize_w > 0 && !resize_done && lv_tick_get() - shot_start > 1500) {
            /* A fullscreen-desktop window ignores SDL_SetWindowSize on
             * Wayland, so resize tests leave fullscreen first. */
            if (SDL_GetWindowFlags(app->backend.window) & SDL_WINDOW_FULLSCREEN) {
                SDL_SetWindowFullscreen(app->backend.window, 0);
                app->backend.fullscreen = false;
                SDL_SetWindowBordered(app->backend.window, SDL_TRUE);
            }
            SDL_SetWindowSize(app->backend.window, resize_w, resize_h);
            SDL_SetWindowPosition(app->backend.window,
                                  SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
            resize_done = 1;
        }
        const char *status_click = getenv("TAIJI_TEST_STATUS_CLICK");
        if (status_click && *status_click && !status_click_done &&
            lv_tick_get() - shot_start > 900) {
            int which = atoi(status_click);
            if (which < 1) which = 1;
            if (which > app->ui.status_item_count) which = app->ui.status_item_count;
            int cx = app->layout.top_x + app->layout.top_w - app->layout.status_w / 2;
            int cy = app->layout.top_y + app->layout.top_h / 2;
            if (which > 0 && app->ui.status_items[which - 1]) {
                lv_area_t a;
                lv_obj_get_coords(app->ui.status_items[which - 1], &a);
                cx = (a.x1 + a.x2) / 2;
                cy = (a.y1 + a.y2) / 2;
            }
            int wx = cx, wy = cy;
            SDL_Event ev;
            SDL_zero(ev);
            ev.type = SDL_EVENT_MOUSE_MOTION;
            ev.motion.x = (float)wx; ev.motion.y = (float)wy;
            SDL_PushEvent(&ev);
            SDL_zero(ev);
            ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            ev.button.x = (float)wx; ev.button.y = (float)wy; ev.button.button = SDL_BUTTON_LEFT;
            ev.button.clicks = 1;
            SDL_PushEvent(&ev);
            SDL_zero(ev);
            ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.x = (float)wx; ev.button.y = (float)wy; ev.button.button = SDL_BUTTON_LEFT;
            ev.button.clicks = 1;
            SDL_PushEvent(&ev);
            status_click_done = true;
        }

        const char *volume_click = getenv("TAIJI_TEST_VOLUME_CLICK");
        if (volume_click && *volume_click && !volume_click_done &&
            app->modal == MODAL_CONTROL && app->control_view == STATUS_VOLUME &&
            app->ui.control_volume_bar && app->ui.control_volume_slider &&
            lv_tick_get() - shot_start > 900) {
            int pct = atoi(volume_click);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            lv_area_t fill_area, knob_area;
            lv_obj_get_coords(app->ui.control_volume_bar, &fill_area);
            lv_obj_get_coords(app->ui.control_volume_slider, &knob_area);
            int origin = fill_area.x1 - app->ui.control_volume_track_x;
            int cx = origin + app->ui.control_volume_track_x +
                     app->ui.control_volume_track_w * pct / 100;
            int cy = (knob_area.y1 + knob_area.y2) / 2;
            int wx = cx, wy = cy;
            SDL_Event ev;
            SDL_zero(ev);
            ev.type = SDL_EVENT_MOUSE_MOTION;
            ev.motion.x = (float)wx; ev.motion.y = (float)wy;
            SDL_PushEvent(&ev);
            SDL_zero(ev);
            ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            ev.button.x = (float)wx; ev.button.y = (float)wy; ev.button.button = SDL_BUTTON_LEFT;
            ev.button.clicks = 1;
            SDL_PushEvent(&ev);
            SDL_zero(ev);
            ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.x = (float)wx; ev.button.y = (float)wy; ev.button.button = SDL_BUTTON_LEFT;
            ev.button.clicks = 1;
            SDL_PushEvent(&ev);
            volume_click_done = true;
        }

        bool was_external = app->launcher.external;
        bool was_game = app->launcher.game_session;
        int64_t elapsed = 0;
        if (launcher_poll(&app->launcher, &elapsed) == 1) {
            if (was_external && was_game) {
                app_set_ui_suspended(app, false);
                Game *gg = library_find_game(&app->library, app->active_game_id);
                if (gg && elapsed >= 2) {
                    library_note_play(&app->library, gg, elapsed);
                    char *fmt = format_playtime(elapsed);
                    char msg[512];
                    snprintf(msg, sizeof(msg), "%s / 本次游玩 %s", gg->name, fmt);
                    free(fmt);
                    ui_toast(app, msg);
                } else {
                    ui_toast(app, "游戏已退出");
                }
                app->active_game_id[0] = '\0';
                apps_runtime_read(&app->runtime);
                ui_update(app);
            } else if (was_external) {
                app_set_ui_suspended(app, false);
                ui_toast(app, "应用已退出，已返回太极");
                app->active_app_id[0] = '\0';
                app->external_paused = false;
                apps_runtime_read(&app->runtime);
                ui_update(app);
            } else {
                SDL_RestoreWindow(app->backend.window);
                SDL_RaiseWindow(app->backend.window);
                Game *g = library_find_game(&app->library, app->active_game_id);
                if (g && elapsed >= 2) {
                    library_note_play(&app->library, g, elapsed);
                    char *fmt = format_playtime(elapsed);
                    char msg[512];
                    snprintf(msg, sizeof(msg), "%s / 本次游玩 %s", g->name, fmt);
                    free(fmt);
                    ui_toast(app, msg);
                    ui_update(app);
                } else {
                    ui_toast(app, "启动器已退出，请检查模拟器命令（设置 至 模拟器）");
                }
                app->active_game_id[0] = '\0';
            }
        }

        /* Safety net: the overlay must never outlive the control modal, no
         * matter which path closed it. */
        if (g_control_overlay_active &&
            (app->modal != MODAL_CONTROL || app->modal_closing))
            app_control_overlay_hide();
        bool ov_active = g_control_overlay_active &&
                         app->modal == MODAL_CONTROL && !app->modal_closing;
        /* A state push queued just before the close can land after the hide
         * and re-map the layer.  Send one delayed hide to win that race. */
        static bool prev_ov_active;
        static uint32_t ov_hide_retry_at;
        if (!prev_ov_active && ov_active) {
            /* The in-app control panel is already hidden and the presenter
             * ring has been cleared.  Present one clean page frame now so the
             * overlay opens over a stable page; no later key press can make
             * the stale ring or glass suddenly disappear. */
            lv_refr_now(NULL);
            backend_present(&app->backend);
        }
        if (prev_ov_active && !ov_active) {
            ov_hide_retry_at = lv_tick_get() + 250;
            /* The overlay can be dismissed by paths that never call
             * app_close_modal (controller B through the legacy modal).  If it
             * is gone while the control modal is still active, close that
             * modal properly so the page, glass and ring are restored. */
            if (app->modal == MODAL_CONTROL) {
                app_control_overlay_hide();
                app_restore_after_control(app);
            } else {
                ui_focus_rearm(app);
            }
        }
        if (ov_hide_retry_at && (int32_t)(lv_tick_get() - ov_hide_retry_at) >= 0) {
            if (!ov_active) control_overlay_send("hide");
            ov_hide_retry_at = 0;
        }
        prev_ov_active = ov_active;
        /* If the external close helper died or never finished, complete the
         * overview close locally instead of leaving its cover/screenshot on
         * screen forever. */
        if (g_overview_close_covered &&
            lv_tick_get() - g_overview_close_covered_at > 1500) {
            g_overview_close_covered = false;
            if (app->screen == SCREEN_OVERVIEW)
                app_close_overview_finish(app, true, true);
        }
        {
            static uint32_t last_ovz;
            if (app->screen == SCREEN_OVERVIEW &&
                lv_tick_get() - last_ovz > 250) {
                last_ovz = lv_tick_get();
                ui_overview_zoom_watchdog();
            }
        }
        /* Keep a ring on the page: some dismissal paths clear the focus
         * target without restoring it.  Re-arm at most once per second. */
        {
            static uint32_t last_ring_check;
            if (!ov_active && app->modal == MODAL_NONE &&
                !lock_screen_is_active(app) &&
                lv_tick_get() - last_ring_check > 1000) {
                last_ring_check = lv_tick_get();
                if (ui_focus_ring_missing()) {
                    if (app->screen == SCREEN_OVERVIEW) {
                        /* The overview intentionally hides the ring during its
                         * zoom transition; never trigger a full page rebuild
                         * here (that aborted the zoom animation and made the
                         * overview flash). */
                        if (!ui_overview_transition_active())
                            ui_overview_report_focus(app);
                    } else {
                        ui_focus_rearm(app);
                    }
                }
            }
        }
        if (!app->ui_suspended && ov_active) {
            /* The control centre is its own compositor layer and covers the
             * page completely.  Keep the page nearly idle (12 fps) instead of
             * rendering every frame, but never stop it entirely: if any state
             * gets stuck the UI must still repaint and accept input. */
            static uint32_t last_ov_push, last_ov_frame;
            if (lv_tick_get() - last_ov_push > 500) {
                last_ov_push = lv_tick_get();
                app_control_overlay_update(app);
            }
            (void)last_ov_frame;
            /* Do not repaint or upload the page while the overlay is up: the
             * page's liquid-glass elements are presenter-composited, and
             * re-uploading the frame underneath the overlay makes them blink
             * out.  Input is still handled above and the overlay keeps its
             * own 60 fps layer. */
            usleep(8000);
        } else if (!app->ui_suspended && !early_presented) {
            bool power_layer_up = app->modal == MODAL_POWER &&
                                  !app->modal_closing;
            if (power_layer_up) {
                /* The power menu is a full-screen compositor glass layer.
                 * Re-presenting the hidden page every frame made the
                 * compositor recapture and re-render the whole backdrop on
                 * every tick, which delayed D-pad feedback.  Keep the page
                 * idle; the layer renders its own immediate frames. */
                usleep(8000);
            } else {
            ui_modal_render_tick(app);
            lv_timer_handler();
            /* Selecting a task completes the zoom animation during the timer
             * pass and suspends the UI.  Rendering here would present the
             * overview/desktop one last time between the full-screen frame
             * and the app (the "desktop flash").  Skip that frame. */
            if (!app->ui_suspended) {
                lv_refr_now(NULL);
                ui_tick(app);
                if (!app->ui_suspended) {
                    /* ui_tick handles deferred gestures/overview actions and can
                     * rebuild the page (which clears the framebuffer).  Flush
                     * the new widgets before presenting, otherwise the cleared
                     * or stale frame is shown for one frame (flash/stutter). */
                    lv_refr_now(NULL);
                    /* Presenter glass removes the per-card canvases, so LVGL clears
                     * transparent panels in place.  Upload the whole framebuffer to
                     * make sure those cleared areas replace the previous texture. */
                    backend_present(&app->backend);
            if (getenv("TAIJI_OVERVIEW_DEBUG") && ui_overview_paging_active()) {
                /* Temporary paging frame trace (TAIJI_OVERVIEW_DEBUG only). */
                const char *rt = getenv("XDG_RUNTIME_DIR");
                if (rt && *rt) {
                    char pp[PATH_MAX];
                    snprintf(pp, sizeof(pp), "%s/taiji/page_frames.log", rt);
                    FILE *pf = fopen(pp, "a");
                    if (pf) {
                        struct timespec ts;
                        clock_gettime(CLOCK_MONOTONIC, &ts);
                        fprintf(pf, "%lld\n", (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000);
                        fclose(pf);
                    }
                }
            }
            if (g_overview_present_pending && app->screen == SCREEN_OVERVIEW) {
                g_overview_present_pending = false;
                overview_write_present_ready();
            }
            if (app->shot_preview_ready_pending && app->shot_preview_active) {
                app->shot_preview_ready_pending = false;
                app_shot_preview_write_ready();
            }
            if (g_close_home_present_pending && app->screen != SCREEN_OVERVIEW) {
                g_close_home_present_pending = false;
                overview_write_ack("overview_home_ready");
            }
                }
            }
            }
        }
        const char *delay_env = getenv("TAIJI_SCREENSHOT_DELAY");
        uint32_t delay = delay_env && *delay_env ? (uint32_t)atoi(delay_env) : 1200u;
        if (shot_path && *shot_path && lv_tick_get() - shot_start > delay) {
            backend_save_bmp(&app->backend, shot_path);
            app->backend.running = false;
        }
    }

    if (app->launcher.active && app->launcher.external && app->launcher.pid > 0) {
        kill(-app->launcher.pid, SIGTERM);
    }
    if (app->files_op_running && app->files_op_pid > 0) {
        kill(-app->files_op_pid, SIGTERM);
    }
    if (app->shot_preview_stopped && app->shot_preview_stop_target != 0)
        kill((pid_t)app->shot_preview_stop_target, SIGCONT);
    if (app->control_overlay_stopped && app->control_overlay_stop_target != 0)
        kill((pid_t)app->control_overlay_stop_target, SIGCONT);
    power_lock_shutdown(app);
    app_save_settings(app);
    library_save_cache(&app->library);
    apps_save(&app->apps);
    app_store_free(app);
    external_osk_close(app);
    gamepad_profile_shutdown();
    audio_shutdown();
    backend_shutdown(&app->backend);
}

void app_free(App *app)
{
    if (app->scan_running) {
        pthread_join(app->scan_thread, NULL);
        app->scan_running = false;
    }
    if (app->desktop_scan_running) {
        pthread_join(app->desktop_scan_thread, NULL);
        app->desktop_scan_running = false;
    }
    if (app->armdeck_update_status_thread_created) {
        app->armdeck_update_status_poll_stop = true;
        pthread_join(app->armdeck_update_status_thread, NULL);
        app->armdeck_update_status_thread_created = false;
        app->armdeck_update_status_poll_running = false;
    }
    library_free(&app->scan_result);
    library_free(&app->library);
    apps_free(&app->apps);
    config_free(&app->config);
    launcher_free(&app->launcher);
    if (app->ui.root) app->ui.root = NULL;
}
