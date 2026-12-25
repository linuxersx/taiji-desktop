// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_UI_H
#define TAIJI_UI_H

#include <stdbool.h>
#include <stdint.h>
#include <lvgl.h>

#include "model.h"

struct App;

typedef struct {
    int w, h, pad;
    int top_x, top_y, top_w, top_h;
    int nav_w, nav_gap, status_w;
    int footer_x, footer_y, footer_w, footer_h;
    int content_y, content_h, header_h;
    int home_cols, home_rows, home_gap, home_card_w, home_card_h, home_page;
    int game_cols, game_rows, game_page, game_title_h;
    int game_grid_x, game_grid_y, game_grid_w, game_grid_h;
    int app_cols, app_rows, app_page, app_card_w, app_card_h, app_grid_x, app_grid_y, app_grid_w, app_grid_h;
    int app_inset;
    int app_cat_y, app_cat_h;
    int panel_x, panel_y, panel_w, panel_h;
    int rail_x, rail_y, rail_w, rail_h, rail_row_h, rail_gap;
    int settings_panel_x, settings_panel_y, settings_panel_w, settings_panel_h;
    int settings_row_h, settings_rows, settings_header_h;
    int font_scale_x100;
} UiLayout;

void ui_layout_update(struct App *app);
/* Outer display / virtual layout size (safe to call while building an
 * embedded page, where app->backend.width and app->layout are the slot). */
void ui_real_display_size(int *w, int *h);
void ui_real_layout_size(int *w, int *h);
int ui_clamp(int v, int lo, int hi);
int ui_min(int a, int b);
int ui_scale_x(int v);
void ui_set_draw_scale(float scale);
void ui_set_base_scale(float scale);
float ui_get_base_scale(void);
float ui_draw_scale(void);
bool ui_embedded_compact(void);
int ui_embed_pad(void);
int ui_scale_y(int v);
int ui_text_height(lv_font_t *font);
int ui_text_width(const char *text, size_t len, const lv_font_t *font,
                  int32_t letter_space);
int ui_unscale_x(int v);
int ui_unscale_y(int v);

typedef struct {
    lv_obj_t *root;
    lv_obj_t *bg_img;
    lv_obj_t *topbar;
    lv_obj_t *footer;
    lv_obj_t *toast;
    /* Dedicated layer for overlay pages.
     * the overlay, never the scene background / topbar / footer. */
    lv_obj_t *shelf_layer;

    lv_obj_t *home_cards[64];
    /* Game desktop: objects kept around so focus moves patch styles instead of
     * rebuilding the whole screen (a rebuild flashes on a light background). */
    lv_obj_t *desk_side[8];
    int desk_side_count;
    lv_obj_t *desk_caps[64];
    lv_obj_t *desk_chips[16];
    int desk_chip_count;
    lv_obj_t *desk_title;
    lv_obj_t *desk_platform_label;
    lv_obj_t *desk_badge_label;
    lv_obj_t *desk_play;
    lv_obj_t *desk_play_label;
    int home_card_count;
    int home_page_start;
    lv_obj_t *home_page_label;
    lv_obj_t *footer_title_label;
    lv_obj_t *footer_count_label;
    lv_obj_t *flat_hint_label;

    lv_obj_t *game_cards[512];
    lv_obj_t *game_titles[512];
    int game_card_count;
    int game_page_start;
    lv_obj_t *game_page_label;
    lv_obj_t *game_header_logo;
    lv_obj_t *game_header_title;
    lv_obj_t *game_header_count;
    lv_obj_t *game_cover;
    lv_obj_t *game_detail_title;
    lv_obj_t *game_detail_meta;
    lv_obj_t *game_detail_desc;
    lv_obj_t *game_detail_stats;
    lv_obj_t *game_fav_badge;
    lv_obj_t *game_fav_label;

    lv_obj_t *nav_items[8];
    int nav_screens[8];
    lv_obj_t *nav_scroll;
    lv_obj_t *nav_app_badge;
    lv_obj_t *nav_store_badge;
    int nav_count;
    lv_obj_t *app_grid;
    lv_obj_t *app_cards[256];
    lv_obj_t *app_titles[256];
    lv_obj_t *app_status[256];
    int app_card_indices[256];
    int app_card_count;
    /* Cached embedded metrics so a category switch can rebuild only the grid. */
    lv_obj_t *app_catbar;
    lv_obj_t *app_cat_panel;
    lv_obj_t *app_add_btn;
    lv_obj_t *app_nav_left;
    lv_obj_t *app_nav_right;
    int app_card_w, app_card_h, app_card_gap;
    int app_page_start;
    lv_obj_t *app_cat_tabs[16];
    int app_cat_count;
    lv_obj_t *power_buttons[4];
    int power_button_count;
    lv_obj_t *control_rows[64];
    int control_row_count;
    lv_obj_t *control_wifi_value;
    lv_obj_t *control_battery_value;
    lv_obj_t *control_volume_value;
    lv_obj_t *control_volume_icon;
    lv_obj_t *control_volume_bar;
    lv_obj_t *control_volume_slider;
    int control_volume_bar_full;
    int control_volume_track_x;
    int control_volume_track_w;
    int control_volume_knob_size;
    lv_obj_t *control_brightness_value;
    lv_obj_t *control_brightness_icon;
    lv_obj_t *control_brightness_bar;
    lv_obj_t *control_brightness_slider;
    int control_brightness_bar_full;
    int control_brightness_track_x;
    int control_brightness_track_w;
    int control_brightness_knob_size;
    lv_obj_t *status_items[5];
    int status_kinds[5];
    int status_item_count;
    lv_obj_t *files_rows[128];
    lv_obj_t *files_marks[128];
    int files_row_count;
    lv_obj_t *files_side_rows[48];
    int files_side_row_count;
    lv_obj_t *files_side_panel;
    lv_obj_t *files_eye_btn;
    lv_obj_t *files_refresh_btn;
    lv_obj_t *files_path_label;
    lv_obj_t *files_status_label;
    lv_obj_t *app_page_label;
    lv_obj_t *app_grid_title;
    lv_obj_t *app_grid_count;
    lv_obj_t *app_edit_list;
    lv_obj_t *app_edit_rows[14];
    lv_obj_t *app_edit_values[14];
    int app_edit_row_count;

    lv_obj_t *settings_rail[16];
    lv_obj_t *settings_rail_labels[16];
    int settings_rail_count;
    lv_obj_t *settings_rows[72];
    lv_obj_t *settings_hint_label;
    int settings_row_count;
    int app_focus_drawn;
    lv_obj_t *app_focus_ring;
    lv_obj_t *settings_title;
    lv_obj_t *settings_subtitle;
    lv_obj_t *settings_license_body;
    lv_obj_t *settings_about_body;

    lv_obj_t *modal;
    int modal_child_index;
    float modal_scale;
    int modal_panel_w, modal_panel_h;
    lv_obj_t *overview_stage;
    lv_obj_t *overview_main_card;
    lv_obj_t *overview_cards[16];
    int overview_card_count;
    lv_obj_t *modal_input;
    lv_obj_t *modal_panel;
    lv_obj_t *modal_list[16];
    lv_obj_t *modal_scroll;
    lv_obj_t *keyboard;
    lv_obj_t *modal_anim_target;
    int modal_list_count;
    lv_obj_t *mapping_label;
    lv_obj_t *clock_label;
    lv_obj_t *wifi_label;
    lv_obj_t *battery_label;
    lv_obj_t *battery_percent;
    lv_obj_t *oobe_big_clock;
    lv_obj_t *oobe_big_date;
    char oobe_big_zone[64];
    lv_obj_t *oobe_clock_labels[8];
    char oobe_clock_zones[8][64];
    int oobe_clock_count;
    lv_obj_t *oobe_date_label;
    lv_obj_t *oobe_tz_list;
    lv_obj_t *oobe_content;
    lv_obj_t *oobe_focus_obj;
    lv_obj_t *oobe_date_boxes[5];
    lv_obj_t *oobe_date_values[5];
} Ui;

void ui_init(Ui *ui);
void ui_build(struct App *app);
void ui_update(struct App *app);
void ui_build_modal(struct App *app);
const char *ui_settings_license_text(void);
void ui_settings_sysinfo_text(struct App *app, char *out, size_t out_size);
bool ui_settings_layout_active(struct App *app);
bool ui_flat_mode(void);
void ui_settings_layout_build(struct App *app, int style);
void ui_settings_layout_update(struct App *app);
void ui_modal_render_tick(struct App *app);
void ui_refresh_modal(struct App *app);
/* Lightweight input-text sync for the external OSK: updates the dialog text
 * state without rebuilding the whole modal panel on every character. */
void ui_refresh_modal_input(struct App *app);
void ui_choice_focus_update(struct App *app);
void ui_ime_show(struct App *app);
void ui_ime_hide(struct App *app);
void ui_ime_raise(struct App *app);
void ui_ime_input(struct App *app, InputAction action);
void ui_close_modal_visual(struct App *app);
void ui_toast(struct App *app, const char *text);
void ui_toast_clear(struct App *app);
bool ui_toast_active(const struct App *app);
void ui_tick(struct App *app);
void ui_update_status(struct App *app);
void ui_update_status_focus(struct App *app);
void ui_update_nav_focus(struct App *app);
void ui_update_app_badge(struct App *app);
void ui_update_store_badge(struct App *app);
void ui_update_volume_modal(struct App *app);
void ui_update_brightness_modal(struct App *app);
void ui_fade_in_modal(struct App *app);
void ui_fade_out_modal(struct App *app);
void ui_set_input_active(bool active);
void ui_set_external_osk_mode(bool enabled);
lv_obj_t *ui_modal_panel(struct App *app, int w, int h);
bool ui_obj_fully_visible_in_clip(lv_obj_t *o);
/* Label with the dialog's virtual-unit coordinates (ui_scale_x/y). */
lv_obj_t *ui_label_vu(lv_obj_t *parent, const char *text, lv_font_t *font,
                      uint32_t color, int x, int y, int w, int h);
/* Label with literal (unscaled) coordinates, for absolute-unit dialogs. */
lv_obj_t *ui_label_raw(lv_obj_t *parent, const char *text, lv_font_t *font,
                       uint32_t color, int x, int y, int w, int h);
/* Absolute-unit dialogs (the app editor): the caller creates its own glass
 * sheet inside ui_modal_panel()'s canvas, so it can build rows with the glass
 * components and size them in physical pixels.  begin_editor() fits and
 * centres the sheet like ui_modal_panel() and publishes the fit (and
 * app->ui.modal_panel_w/h); build_done() adds the rim and flushes the
 * queued glass. */
void ui_modal_click_stop(lv_event_t *e);
void ui_modal_sheet_click_stop(lv_event_t *e);
float ui_modal_begin_editor(struct App *app, lv_obj_t *panel, int w, int h);
void ui_modal_build_done(struct App *app, lv_obj_t *panel);

/* Free window area for centered popups: full width, from the top to the
 * persistent bottom bar.  Logical coordinates; callers centre inside it so
 * every modal has equal top/bottom/left/right margins regardless of the page
 * slot or sidebar offsets. */
void ui_modal_free_rect(struct App *app, int *x, int *y, int *w, int *h);
void ui_draw_spinner_overlay(struct App *app, const char *title, const char *detail);

/* helpers shared by ui_*.c */
lv_obj_t *ui_obj(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color);
lv_obj_t *ui_rect(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color);
void ui_glassify_pending(void);
uint32_t ui_divider_color(void);
void ui_add_rim_overlay(lv_obj_t *obj);
lv_obj_t *ui_gradient(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                      uint32_t top, uint32_t bottom);
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, lv_font_t *font,
                   uint32_t color, int x, int y, int w, int h);
lv_obj_t *ui_label_center(lv_obj_t *parent, const char *text, lv_font_t *font,
                          uint32_t color, int x, int y, int w, int h);
lv_obj_t *ui_image(lv_obj_t *parent, const char *path, int x, int y, int w, int h,
                   int radius, bool cover);
lv_obj_t *ui_round_panel(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color);
void ui_set_focus_ring(lv_obj_t *obj, bool focused, uint32_t accent);
void ui_focus_clear(void);
void ui_focus_forget_all(void);
void ui_page_restore_live(void);
void ui_glass_status_reset(void);
/* Publish the app editor to the taiji-dialog layer (compositor glass). */
bool dialog_overlay_send(const char *msg);
/* The page cache restores whole widget trees; the glass status labels are
 * pointers outside app->ui, so each cached page must carry its own set or a
 * later cache drop leaves a dangling pointer for ui_glass_status_tick(). */
typedef struct {
    lv_obj_t *clock, *batt;
    lv_obj_t *wifi_icon, *bt_icon, *batt_icon;
    lv_obj_t *batt_fill;
    int batt_fill_maxw;
    lv_obj_t *batt_bolt;
    lv_obj_t *wifi_slash, *bt_slash;
    lv_obj_t *volume_icon, *volume_label;
    int volume_value;
} UiGlassStatusRefs;
void ui_glass_status_get(UiGlassStatusRefs *out);
void ui_glass_status_set(const UiGlassStatusRefs *in);
void ui_modal_focus_drop(struct App *app);
void ui_focus_rainbow(lv_obj_t *obj, bool focused, int width);
void ui_focus_rainbow_animate(lv_obj_t *obj);
bool ui_focus_return_available(void);
void ui_focus_rearm(struct App *app);
void ui_overview_zoom_watchdog(void);
bool ui_focus_ring_missing(void);
void ui_recover_control_overlay(struct App *app);
uint32_t ui_focus_accent(int index);
void ui_set_card_focus(lv_obj_t *obj, bool focused, uint32_t accent);
/* Scroll obj into view only when it is actually outside the parent's content
 * area. During ui_build() the animation is forced off so a rebuilt list does
 * not visibly scroll back from the top. */
void ui_scroll_into_view(lv_obj_t *obj, bool allow_anim);
void ui_scrollbar_style(lv_obj_t *obj);
/* Shorten a list viewport so it ends inside the next row/card instead of on a
 * clean row boundary.  The visible remainder is ~45 % of one pitch (30-60 %
 * of a card once the inter-row gap is counted), which is the "more below"
 * hint.  Returns a height <= h; h is returned unchanged if it is below one
 * full pitch. */
int ui_clip_viewport(int h, int pitch);
char *ui_img_src(const char *path);
void ui_screen_background(struct App *app, const char *cover_path, uint32_t accent);
void ui_topbar(struct App *app);
void ui_button_hint(struct App *app, char *out, size_t out_size, const char *fmt);
void ui_footer_pill(struct App *app, const char *title, int count,
                    const char *a, const char *b, const char *x, const char *y);
lv_obj_t *ui_click_card(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                        uint32_t color, void (*cb)(lv_event_t *), void *user);
void ui_apply_theme_to_screen(struct App *app);
void ui_draw_spinner_overlay(struct App *app, const char *title, const char *detail);

/* screen builders */
void ui_build_glass_home(struct App *app);
int ui_screen_side_index(int screen);
lv_obj_t *ui_page_frame(struct App *app, const char *title);
/* Shared page bootstrap: clears the frame buffer, rebuilds the baked
 * wallpaper when size/theme changed and paints it under the page.  Home,
 * framed pages, the overview and the setup wizard all use it so every glass
 * surface samples the same material. */
void ui_page_glass_backdrop(struct App *app);
lv_obj_t *ui_glass_chip(lv_obj_t *parent, int x, int y, int w, int h, bool active);
lv_obj_t *ui_glass_card(lv_obj_t *parent, int x, int y, int w, int h, int radius);
void ui_embed_page(struct App *app, lv_obj_t *panel, void (*build)(struct App *app));
void ui_glass_status_tick(struct App *app);
lv_obj_t *ui_glass_side_focus_obj(void);
void ui_glass_bar_rect(int *x, int *y, int *w, int *h);
int ui_glass_home_side_count(void);
void ui_glass_home_activate_side(struct App *app, int index);
void ui_glass_home_side_focus(int index);
void ui_glass_home_side_sync(struct App *app);
void ui_glass_home_preview_hide(void);
void ui_glass_home_preview_capture(struct App *app);
void ui_glass_home_note_activity(void);
bool ui_glass_home_preview_needed(int screen);
void ui_glass_home_preview_reset(void);
void ui_glass_home_resume(struct App *app);
int ui_glass_home_side_screen(int index);
bool ui_page_cached(int screen);
void ui_invalidate_all(void);
/* Re-show the current page's presenter-side layers (home GPU tile grid) after
 * the standby lock overlay is dismissed, without rebuilding the cached page. */
void ui_resume_current_page(struct App *app);
bool ui_scroll_present_active(void);
int ui_glass_home_visible_count(struct App *app);
Game *ui_glass_home_visible_game(struct App *app, int vis);
bool ui_glass_home_focus_refresh(struct App *app);
void ui_glass_home_invalidate(void);
int ui_glass_home_section_count(struct App *app, int section);
int ui_glass_home_section_cols(struct App *app, int section);
Game *ui_glass_home_section_game(struct App *app, int section, int vis);
void ui_build_gallery(struct App *app);
void gallery_input(struct App *app, InputAction action);
void gallery_tick(struct App *app);
void gallery_focus_first(struct App *app);
void gallery_open_preview(struct App *app, const char *path);
bool gallery_preview_active(void);
void gallery_reset_overlays(void);
void gallery_raise_overlays(void);
bool gallery_open_preview_standalone(struct App *app, const char *path);
void gallery_close_standalone_preview(struct App *app);
void gallery_standalone_preview_input(struct App *app, InputAction action);
bool gallery_standalone_preview_active(void);
void gallery_scan_now(void);
int gallery_shot_total(void);
const char *gallery_shot_path_at(int idx);
const char *gallery_shot_thumb_at(int idx);
const char *gallery_shot_name_at(int idx);
void gallery_ensure_thumb(int idx);
bool gallery_shot_is_selected(int idx);
int gallery_selected_total(void);
void gallery_clear_selection(void);
int gallery_focus_index(void);
void gallery_set_focus_index(int idx);
void gallery_open_at(struct App *app, int idx);
void gallery_select_cycle_y(struct App *app);
void gallery_request_delete(struct App *app);
bool gallery_overlay_input(struct App *app, InputAction action);
void gallery_build_overlays(struct App *app);
void ui_discard_current_root(struct App *app);
/* Media viewer inside the detail overlay (screenshot / label / box front). */
/* SWAP_OUT of the overlay that is still on screen (called before a shelf tab
 * switch rebuilds it).  Returns false when there is nothing to animate. */
void ui_build_overview(struct App *app);
void ui_overview_cleanup(void);
void ui_overview_forget_widgets(void);
lv_obj_t *ui_overview_frame(struct App *app);
void ui_build_overview_focus(struct App *app);
void ui_overview_play_zoom(struct App *app);
bool ui_overview_task_zoom_begin(struct App *app, int index);
void ui_overview_raise_zoom(void);
void ui_overview_reveal(void);
bool ui_overview_paging_active(void);
bool ui_overview_transition_active(void);
void ui_overview_report_focus(struct App *app);
int ui_overview_slide_band_dx(int y, int h);
void ui_build_games(struct App *app, const char *collection_id);
void ui_build_settings(struct App *app);
void ui_build_files(struct App *app);
void ui_build_editor(struct App *app);
void ui_build_oobe(struct App *app);
int ui_oobe_avatar_cols(void);
void ui_oobe_tick(struct App *app);
void ui_build_modal_oobe_date(struct App *app);
void ui_oobe_date_focus_update(struct App *app);
void ui_build_store(struct App *app);
void ui_update_files(struct App *app);
void ui_update_games(struct App *app);
void ui_update_settings(struct App *app);
void ui_build_modal_search(struct App *app);
void ui_build_modal_detail(struct App *app);
void ui_build_modal_text(struct App *app);
void ui_build_modal_confirm(struct App *app);
void ui_build_modal_choice(struct App *app);
void ui_build_modal_menu(struct App *app);
void ui_build_modal_roots(struct App *app);
void ui_build_modal_mapping(struct App *app);
void ui_build_modal_help(struct App *app);
void ui_build_modal_editor_help(struct App *app);
void ui_build_modal_smb_share(struct App *app);
void ui_build_modal_scan(struct App *app);
void ui_build_apps(struct App *app);
void ui_update_apps(struct App *app);
void ui_apps_refresh_grid(struct App *app);
void ui_build_modal_app(struct App *app);
void ui_update_modal_app(struct App *app);
void ui_build_modal_control(struct App *app);
void ui_build_modal_power(struct App *app);
void ui_update_power_focus(struct App *app);
void ui_build_modal_gamepad(struct App *app);
void ui_modal_publish_gamepad(struct App *app, const char *title,
                              const char *body, const char *image,
                              const char *const *labels,
                              const char *const *values, int n,
                              const char *footer);
void ui_gamepad_poll(struct App *app);
void ui_refresh_control_modal(struct App *app);

#endif

void ui_footer_update(struct App *app, const char *title, int count);

void ui_splash(struct App *app, const char *message);
void ui_build_font_probe(struct App *app);
void ui_font_probe_table(struct App *app, lv_font_t *font, const char *sample);
