// SPDX-License-Identifier: GPL-3.0-or-later
/* "game_desktop": sidebar + header + cover grid + platform chips + action
 * bar.  The implementation lives in ui_glass_home.c; this file owns the
 * LayoutPlugin callbacks (build / input / clamp / focus / resume). */
#include "layout.h"
#include "app.h"
#include "ui.h"

static void gd_build(App *app, lv_obj_t *root)
{
    (void)root; /* the builder uses app->ui.root */
    ui_build_glass_home(app);
}

static void gd_update(App *app) { (void)app; }

static void gd_input_impl(App *app, InputAction action)
{

    UiLayout *L = &app->layout;
    int total = ui_glass_home_visible_count(app);
    int cols = L->home_cols > 0 ? L->home_cols : 4;
    int sides = ui_glass_home_side_count();

    /* On the game library the shoulders cycle the platform chip (all -> GBA
     * -> SFC -> NES -> all) instead of jumping to the next main-menu page.
     * The navigation rail still changes pages with LEFT/RIGHT, and R2 still
     * opens the control centre. */
    if (action == IN_LB || action == IN_RB) {
        /* One navigation ring: 主页, then every detected platform.  The old
         * code forced desk_home off, so LB/RB could never land on 主页. */
        int n = app->library.platform_count;
        int dir = action == IN_LB ? -1 : 1;
        int nav = (!app->desk_home && app->desk_platform > 0)
                      ? app->desk_platform : 0;
        nav = (nav + dir + (n + 1)) % (n + 1);
        if (nav == 0) {
            app->desk_home = true;
            app->home_section = 0;
        } else {
            app->desk_home = false;
            app->desk_platform = nav;
        }
        app->home_focus = 0;
        app->desk_on_side = false;
        audio_play(SND_NAV);
        app_rebuild(app);
        return;
    }

    if (app->desk_on_side) {
        if (action == IN_UP || action == IN_DOWN) {
            int next = (app->desk_side + (action == IN_UP ? sides - 1 : 1)) % sides;
            app_home_sidebar_preview(app, next);
            audio_play(SND_NAV);
            return;
        }
        if (action == IN_RIGHT) {
            app_home_sidebar_preview_cancel();
            app->desk_on_side = false;
            audio_play(SND_NAV);
            app_rebuild(app);
            return;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            app_home_sidebar_preview_cancel();
            if (app->desk_side == 0) {
                app->desk_on_side = false;
                audio_play(SND_ENTER);
                app_rebuild(app);
            } else {
                audio_play(SND_ENTER);
                ui_glass_home_activate_side(app, app->desk_side);
            }
            return;
        }
        if (action == IN_CANCEL || action == IN_B) {
            app_home_sidebar_preview_cancel();
            app->desk_on_side = false;
            audio_play(SND_BACK);
            app_rebuild(app);
            return;
        }
        if (action == IN_Y) {
            app->modal = MODAL_SEARCH;
            app->search_buf[0] = '\0';
            app->search_focus = 0;
            ui_set_input_active(true);
            ui_build_modal(app);
            return;
        }
        if (action == IN_X) {
            Game *g = app_home_game_at_focus(app);
            if (g) app_open_game_menu(app, g);
            return;
        }
        if (action == IN_START) {
            app_open_tool_menu(app);
            return;
        }
        return;
    }

    if (app->desk_home) {
        int sec = app->home_section;
        int count = ui_glass_home_section_count(app, sec);
        int fixed_count = ui_glass_home_section_count(app, 0);
        int all_count = ui_glass_home_section_count(app, 1);
        int cols = ui_glass_home_section_cols(app, sec);
        if (cols < 1) cols = 1;
        int f = app->home_focus;
        if (action == IN_LEFT) {
            if (cols > 0 && (f % cols) == 0) {
                /* Leftmost column on any row returns to the sidebar, not only
                 * row 1 (row 2+ used to wrap to the previous row's last card). */
                app->desk_on_side = true;
                app->desk_side = 0;
                audio_play(SND_BACK);
                app_rebuild(app);
            } else if (f > 0) {
                app->home_focus = f - 1;
                audio_play(SND_NAV);
                if (!ui_glass_home_focus_refresh(app)) app_rebuild(app);
            }
        } else if (action == IN_RIGHT) {
            if (f + 1 < count) {
                app->home_focus = f + 1;
                audio_play(SND_NAV);
                if (!ui_glass_home_focus_refresh(app)) app_rebuild(app);
            } else if (count == 0 && all_count <= 0) {
                app->desk_on_side = true;
                app->desk_side = 0;
                audio_play(SND_NAV);
                app_rebuild(app);
            }
        } else if (action == IN_UP) {
            if (sec == 1) {
                if (f >= cols) {
                    app->home_focus = f - cols;
                    audio_play(SND_NAV);
                    if (!ui_glass_home_focus_refresh(app)) app_rebuild(app);
                } else if (fixed_count > 0) {
                    app->home_section = 0;
                    int nf = f < fixed_count ? f : fixed_count - 1;
                    app->home_focus = nf;
                    audio_play(SND_NAV);
                    if (!ui_glass_home_focus_refresh(app)) app_rebuild(app);
                }
            } else if (fixed_count > 0 && sec == 0) {
                /* Already on the top row. */
            }
        } else if (action == IN_DOWN) {
            if (sec == 0) {
                if (all_count > 0) {
                    app->home_section = 1;
                    int nf = f % cols;
                    if (nf >= all_count) nf = all_count - 1;
                    app->home_focus = nf;
                    audio_play(SND_NAV);
                    if (!ui_glass_home_focus_refresh(app)) app_rebuild(app);
                }
            } else if (f + cols < count) {
                app->home_focus = f + cols;
                audio_play(SND_NAV);
                if (!ui_glass_home_focus_refresh(app)) app_rebuild(app);
            }
        } else if (action == IN_CONFIRM || action == IN_A) {
            Game *g = ui_glass_home_section_game(app, app->home_section,
                                                 app->home_focus);
            if (g) { audio_play(SND_ENTER); app_launch_game(app, g); }
        } else if (action == IN_CANCEL || action == IN_B) {
            app->desk_on_side = true;
            app->desk_side = 0;
            audio_play(SND_BACK);
            app_rebuild(app);
        } else if (action == IN_Y) {
            app->modal = MODAL_SEARCH;
            app->search_buf[0] = '\0';
            app->search_focus = 0;
            ui_set_input_active(true);
            ui_build_modal(app);
        } else if (action == IN_X) {
            Game *g = app_home_game_at_focus(app);
            if (g) app_open_game_menu(app, g);
        } else if (action == IN_START) {
            app_open_tool_menu(app);
        } else if (action == IN_SELECT) {
            app->modal = MODAL_HELP;
            ui_build_modal(app);
        }
        return;
    }

    if (total <= 0) {
        /* Empty library: still respond to the face/menu keys instead of
         * making the whole page feel dead.  Directions move into the sidebar
         * (only LEFT/B did before, so UP/DOWN seemed broken). */
        if (action == IN_LEFT || action == IN_UP || action == IN_DOWN ||
            action == IN_CANCEL || action == IN_B) {
            app->desk_on_side = true;
            app->desk_side = 0;
            audio_play(SND_NAV);
            app_rebuild(app);
        } else if (action == IN_Y) {
            app->modal = MODAL_SEARCH;
            app->search_buf[0] = '\0';
            app->search_focus = 0;
            ui_set_input_active(true);
            ui_build_modal(app);
        } else if (action == IN_X) {
            Game *g = app_home_game_at_focus(app);
            if (g) app_open_game_menu(app, g);
        } else if (action == IN_START) {
            app_open_tool_menu(app);
        } else if (action == IN_SELECT) {
            app->modal = MODAL_HELP;
            ui_build_modal(app);
        }
        return;
    }

    int f = app->home_focus;
    if (action == IN_LEFT) {
        if (f % cols == 0) {
            app->desk_on_side = true;
            app->desk_side = 0;
            audio_play(SND_BACK);
            app_rebuild(app);
            return;
        }
        f--;
    } else if (action == IN_RIGHT) {
        if (f + 1 < total) f++;
    } else if (action == IN_UP) {
        if (f - cols >= 0) f -= cols;
    } else if (action == IN_DOWN) {
        if (f + cols < total) f += cols;
    } else if (action == IN_CONFIRM || action == IN_A) {
        audio_play(SND_ENTER);
        Game *g = ui_glass_home_visible_game(app, f);
        if (g) app_launch_game(app, g);
        return;
    } else if (action == IN_CANCEL || action == IN_B) {
        app->desk_on_side = true;
        app->desk_side = 0;
        audio_play(SND_BACK);
        app_rebuild(app);
        return;
    } else if (action == IN_Y) {
        app->modal = MODAL_SEARCH;
        app->search_buf[0] = '\0';
        app->search_focus = 0;
        ui_set_input_active(true);
        ui_build_modal(app);
        return;
    } else if (action == IN_X) {
        Game *g = ui_glass_home_visible_game(app, f);
        if (g) app_open_game_menu(app, g);
        return;
    } else if (action == IN_START) {
        app_open_tool_menu(app);
        return;
    } else if (action == IN_SELECT) {
        app->modal = MODAL_HELP;
        ui_build_modal(app);
        return;
    } else {
        return;
    }

    if (f != app->home_focus) {
        app->home_focus = f;
        audio_play(SND_NAV);
        app_rebuild(app);
    }
}

static bool gd_input(App *app, InputAction action)
{
    gd_input_impl(app, action);
    return true;
}

static void gd_clamp(App *app)
{
    if (!app) return;
    int vis = ui_glass_home_visible_count(app);
    if (app->home_focus >= vis) app->home_focus = vis > 0 ? vis - 1 : 0;
    if (app->home_focus < 0) app->home_focus = 0;
    if (app->desk_platform < 0 ||
        app->desk_platform > app->library.platform_count)
        app->desk_platform = 0;
}

static Game *gd_focused_game(App *app)
{
    if (!app) return NULL;
    if (app->desk_home)
        return ui_glass_home_section_game(app, app->home_section, app->home_focus);
    return ui_glass_home_visible_game(app, app->home_focus);
}

static bool gd_at_top_edge(App *app)
{
    if (!app) return false;
    UiLayout *L = &app->layout;
    int cols = L->home_cols > 0 ? L->home_cols : 4;
    int per_page = L->home_page > 0 ? L->home_page : 8;
    return (app->home_focus % per_page) < cols;
}

static void gd_resume(App *app)
{
    ui_glass_home_resume(app);
}

static void gd_destroy(App *app) { (void)app; }

const LayoutPlugin layout_game_desktop = {
    "game_desktop",
    gd_build,
    gd_update,
    gd_input,
    gd_clamp,
    gd_focused_game,
    gd_at_top_edge,
    gd_resume,
    gd_destroy,
    NULL,
};
