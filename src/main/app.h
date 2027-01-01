// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_APP_H
#define TAIJI_APP_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

#include "apps.h"
#include "audio.h"
#include "backend.h"
#include "bluetooth.h"
#include "config.h"
#include "launcher.h"
#include "gpu.h"
#include "fan.h"
#include "network.h"
#include "perf.h"
#include "system_status.h"
#include "system_volume.h"
#include "audio_graph.h"
#include "library.h"
#include "files.h"
#include "joystick_light.h"
#include "tasks.h"
#include "store.h"
#include "icon_index.h"
#include "appstream_index.h"
#include "ui.h"
#include "lockscreen.h"
#include "scx.h"

typedef enum {
    VOL_ROW_MASTER = 0,
    VOL_ROW_OUTPUT,
    VOL_ROW_SINK,
    VOL_ROW_INPUT,
    VOL_ROW_SOURCE,
    VOL_ROW_MIC,
    VOL_ROW_MIC_MUTE,
    VOL_ROW_APPS,
    VOL_ROW_APP,
} VolRowKind;

typedef struct {
    VolRowKind kind;
    int index;
} VolRow;

struct App;
int app_volume_rows(struct App *app, VolRow *out, int max);

typedef enum {
    SCREEN_HOME = 0,
    SCREEN_GAMES,
    SCREEN_FAVORITES,
    SCREEN_RECENT,
    SCREEN_APPS,
    SCREEN_STORE,
    SCREEN_FILES,
    SCREEN_SETTINGS,
    SCREEN_OVERVIEW,
    SCREEN_EDITOR,
    SCREEN_GALLERY,
} Screen;

typedef enum {
    FILES_PICK_NONE = 0,
    FILES_PICK_DIR,
    FILES_PICK_FILE,
    FILES_PICK_ANY,   /* files or directories */
} FilesPickMode;

#define FILE_LOC_MAX 48
#define FILE_SHARE_MAX 16

typedef enum {
    FILE_LOC_PATH = 0,
    FILE_LOC_DEVICE,
    FILE_LOC_SHARE,
    FILE_LOC_CONNECT,
    FILE_LOC_MTP,        /* USB MTP 设置入口 */
    FILE_LOC_MANAGE,     /* 共享管理入口 */
} FileLocKind;

typedef struct {
    FileLocKind kind;
    int section; /* 0 favourites, 1 locations, 2 shares */
    char label[128];
    char path[PATH_MAX];
    char device[64];
    char uri[512];
    char user[96];
    bool mounted;
    bool removable;
} FileLoc;

typedef struct {
    char label[128];
    char uri[512];
    char user[96];
} FileShare;

typedef enum {
    STATUS_WIFI = 0,
    STATUS_BATTERY,
    STATUS_VOLUME,
    STATUS_CLOCK,
    STATUS_PAD,
} StatusKind;

typedef enum {
    MODAL_NONE = 0,
    MODAL_SEARCH,
    MODAL_DETAIL,
    MODAL_TEXT,
    MODAL_CONFIRM,
    MODAL_CHOICE,
    MODAL_MENU,
    MODAL_ROOTS,
    MODAL_MAPPING,
    MODAL_HELP,
    MODAL_EDITOR_HELP,
    MODAL_SCAN,
    MODAL_APP,
    MODAL_CONTROL,
    MODAL_POWER,
    MODAL_GAMEPAD,
    MODAL_SMB_SHARE,
    MODAL_OOBE_DATE,
} ModalKind;

typedef enum {
    TEXT_ROOT = 0,
    TEXT_ROOT_PICK,     /* add ROM folder via the built-in directory picker */
    TEXT_COMMAND,
    TEXT_GAME_COMMAND,
    TEXT_APP_NAME,
    TEXT_APP_COMMAND,
    TEXT_APP_ICON,
    TEXT_WIFI_PASSWORD,
    TEXT_FILE_NAME,
    TEXT_SMB_HOST,
    TEXT_SMB_SHARE,
    TEXT_SMB_USER,
    TEXT_SMB_PASS,
    TEXT_AUTO_DARK,
    TEXT_AUTO_LIGHT,
    TEXT_TIMEZONE,
    TEXT_EXTRACT_DIR,
    TEXT_EDITOR_LINE,
    TEXT_SMB_SHARE_PATH,
    TEXT_SMB_SHARE_NAME,
    TEXT_SMB_AUTH_USER,
    TEXT_SMB_AUTH_PASS,
    TEXT_OOBE_ROM,
    TEXT_MEDIA_DIR,     /* import media library folder path (text fallback) */
    TEXT_MEDIA_PICK,    /* import media library folder via the built-in picker */
    TEXT_WALLPAPER,     /* custom wallpaper path (text fallback) */
    TEXT_WALLPAPER_PICK,/* custom wallpaper image via the built-in picker */
    TEXT_AVATAR,        /* user avatar image path (text fallback) */
    TEXT_AVATAR_PICK,   /* user avatar image via the built-in picker */
    TEXT_SSH_USER,      /* Network -> SSH service fields */
    TEXT_SSH_PORT,
    TEXT_SSH_PASSWORD,  /* stored via config, masked in UI */
    TEXT_ARMDECK_UPDATE_PATH, /* manual offline update file/directory (text fallback) */
    TEXT_ARMDECK_UPDATE_PICK, /* manual offline update file/directory via picker */
    TEXT_JOYSTICK_PARAM,      /* joystick light color/numeric parameter */
    TEXT_JOYSTICK_PRESET,     /* save joystick light preset name */
} TextPurpose;

typedef enum {
    CHOICE_THEME = 0,
    CHOICE_LAYOUT,
    CHOICE_COLUMNS,
    CHOICE_SORT,
    CHOICE_FILTER,
    CHOICE_UI_SCALE,
    CHOICE_ICON_SIZE,
    CHOICE_APP_ICON_SIZE,
    CHOICE_GAMEPAD_PROFILE,
    CHOICE_WIFI_NETWORK,
    CHOICE_BT_DEVICE,
    CHOICE_CPU_MODE,
    CHOICE_GPU_MODE,
    CHOICE_CPU_FREQ,
    CHOICE_GPU_FREQ,
    CHOICE_AUDIO_SINK,
    CHOICE_AUDIO_SOURCE,
    CHOICE_SCX,
    CHOICE_APP_SCALE,
    CHOICE_APP_SCALE_ITEM,
    CHOICE_RENDERER,
    CHOICE_LANGUAGE,
    CHOICE_TIMEZONE,
    CHOICE_ARCHIVE_FORMAT,
    CHOICE_OPEN_WITH,
    CHOICE_EXTRACT_TARGET,
    CHOICE_CORE,
    CHOICE_AVATAR,
    CHOICE_AUTO_SCREEN_OFF,
    CHOICE_ARMDECK_UPDATES,
    CHOICE_UPDATE_CENTER,
    CHOICE_JL_SCOPE,
    CHOICE_JL_COLOR,
    CHOICE_JL_EFFECT,
    CHOICE_JL_SIDE,
    CHOICE_JL_DIRECTION,
    CHOICE_JL_COLOR_MODE,
    CHOICE_JL_PRESET,
    CHOICE_JL_PRESET_DELETE,
} ChoicePurpose;

typedef enum {
    CORE_ITEM_AUTO = 0,
    CORE_ITEM_CORE,
    CORE_ITEM_ALL,
    CORE_ITEM_MANUAL,
    CORE_ITEM_BACK,
} CoreItemKind;

typedef struct {
    char label[160];
    char core[64];
    char path[512];
    CoreItemKind kind;
    bool compatible;
} CoreChoiceItem;

typedef enum {
    CONFIRM_QUIT = 0,
    CONFIRM_REMOVE_ROOT,
    CONFIRM_RESCAN,
    CONFIRM_RESET_MAP,
    CONFIRM_DELETE_APP,
    CONFIRM_PAUSE_LIMIT,
    CONFIRM_PASTE_OVERWRITE,
    CONFIRM_FILE_DELETE_PERM,
    CONFIRM_EDITOR_DISCARD,
    CONFIRM_RERUN_OOBE,
    CONFIRM_RESET_TAIJI,
    CONFIRM_UPDATE_INSTALL,
    CONFIRM_UPDATE_RESTART,
    CONFIRM_ARMDECK_UPDATE_INSTALL,
    CONFIRM_ARMDECK_UPDATE_REBOOT,
    CONFIRM_ARMDECK_UPDATE_INFO,
    CONFIRM_CLEAR_MEDIA,
    CONFIRM_PRUNE_LIBRARY,
    CONFIRM_LOGOUT,
} ConfirmPurpose;

typedef enum {
    MENU_SEARCH = 0,
    MENU_SCAN,
    MENU_ADD_ROOT,
    MENU_SORT,
    MENU_FILTER,
    MENU_FIX,
    MENU_THEME,
    MENU_SETTINGS,
    MENU_HELP,
    MENU_ADD_APP,
    MENU_IMPORT_DESKTOP,
    MENU_APP_SCALE,
    MENU_FILES,
    MENU_FILE_NEW,
    MENU_FILE_OPEN,
    MENU_FILE_EXTRACT,
    MENU_FILE_COMPRESS,
    MENU_FILE_RENAME,
    MENU_FILE_COPY,
    MENU_FILE_CUT,
    MENU_FILE_PASTE,
    MENU_FILE_TRASH,
    MENU_FILE_DELETE,
    MENU_FILE_HIDDEN,
    MENU_FILE_HOME,
    MENU_FILE_ROOT,
    MENU_FILE_OPEN_WITH,
    MENU_FILE_FAVORITE,
    MENU_FILE_EDIT,
    MENU_FILE_NEW_TEXT,
    MENU_FILE_SHARE,
    MENU_FILE_PROPERTIES,
    MENU_QUIT,
    MENU_BACK,
    MENU_GAME_LAUNCH,
    MENU_GAME_CORE,
    MENU_GAME_ICON_SIZE,
    MENU_GAME_FAVORITE,
    MENU_GAME_COMMAND,
    MENU_GAME_DETAIL,
    MENU_MOVE_HOME_ICON,
} MenuAction;

typedef struct {
    char id[80];
    char name[160];
    char short_name[40];
    char logo[1024];
    char cover[1024];
    int count;
    uint32_t accent;
} Collection;

typedef enum {
    OOBE_STEP_WELCOME = 0,
    OOBE_STEP_LANGUAGE,
    OOBE_STEP_TIMEZONE,
    OOBE_STEP_THEME,
    OOBE_STEP_LAYOUT,
    OOBE_STEP_AVATAR,
    OOBE_STEP_NETWORK,
    OOBE_STEP_GAMES,
    OOBE_STEP_OTHER,
    OOBE_STEP_COUNT
} OobeStep;

#define SMB_SCAN_MAX 64
#define SMB_SCAN_SHARES 16
#define SMB_LOCAL_MAX 64

typedef struct {
    char addr[64];
    char name[96];
    int share_count;
    char shares[SMB_SCAN_SHARES][96];
} SmbScannedHost;

typedef struct {
    char name[96];
    char path[PATH_MAX];
    bool writable;
} SmbLocalShare;

typedef enum {
    FILES_PANEL_LIST = 0,
    FILES_PANEL_CONNECT,
    FILES_PANEL_MANAGE,
} FilesPanel;

typedef struct {
    int panel;
    int focus;
    int view;                 /* connect panel: 0 servers, 1 shares */
    bool scan_running;
    bool scan_done;
    bool scan_ok;
    char scan_msg[192];
    SmbScannedHost hosts[SMB_SCAN_MAX];
    int host_count;
    int host_sel;
    int share_sel;
    int share_count;
    char shares[SMB_SCAN_SHARES][96];
    SmbLocalShare local[SMB_LOCAL_MAX];
    int local_count;
    bool service_on;
    bool helper_ok;
    char service_msg[128];
    int edit_index;           /* local share being edited, -1 = new */
    int edit_focus;
    char pending_path[PATH_MAX];
    bool pending_writable;
    char user[128];
    char pass[256];
    char auth_host[64];
    bool auth_required;
} SmbUi;

#define EDITOR_MAX_LINES 20000
#define EDITOR_LINE_MAX 2000

typedef struct {
    char path[PATH_MAX];
    char name[160];
    char **lines;
    int count;
    int cap;
    int focus;
    int col;
    int want_col;
    int top;
    bool dirty;
    bool active;
    bool editing;
    char status[160];
} EditorState;

#define UPDATE_MAX_COMPONENTS 4
typedef struct {
    char id[24];
    char name[64];
    char repo[64];
    char package[64];
    char asset_prefix[64];
    char installed[64];
    char latest[64];
    char sha256[65];
    bool checked;
    bool has_update;
    char error[128];
} UpdateComponent;

#define ARMDECK_UPDATE_MAX_CANDIDATES 32
#define ARMDECK_UPDATE_DEFAULT_DIR "/home/armdeck/armdeckupd"
#define ARMDECK_UPDATE_PATH_MAX 2048

typedef struct {
    char path[ARMDECK_UPDATE_PATH_MAX];
    char url[ARMDECK_UPDATE_PATH_MAX];
    char filename[256];
    char feed[512];
    char mode[32];
    char version[80];
    char current_version[80];
    char layout[32];
    char sha256[65];
    char notes[512];
    char error[192];
    int parts;
    long long size;
    bool valid;
    bool disabled;
    bool online;
    bool has_script;
    bool requires_usb;
    bool multipart;
    bool up_to_date;
    bool download_only;
    bool apply_enabled;
} ArmdeckUpdateCandidate;

typedef struct App {
    Backend backend;
    Config config;
    LockScreen lock;
    /* Cached square PNG path for the current Linux user avatar (empty when
     * no custom avatar is configured). */
    char avatar_path[PATH_MAX];
    Library library;
    AppList apps;
    AppRuntime runtime;
    SystemStatus sys;
    SystemVolume sysvol;
    AudioGraph audio;
    WifiState wifi;
    BtState bt;
    PerfState perf;
    GpuState gpu;
    int control_focus;
    int control_col;
    int control_radio;
    int control_row;
    bool control_expanded;
    bool control_subview;
    bool restore_focus_after_modal;
    int choice_top;              /* first visible row of a choice list */
    int choice_aux;              /* extra parameter for parameterized choices */
    int settings_scan_pending;   /* 0 none, 1 Wi-Fi, 2 Bluetooth */
    int settings_adjust_row;     /* focused slider row, -1 = none */
    uint32_t idle_last_activity_ms; /* auto screen-off idle tracker */
    uint32_t idle_last_mouse_ms;    /* backend pointer/touch activity */
    bool auto_off_pending;          /* lock requested; wait CRT then blank */
    uint32_t auto_off_pending_since; /* lv_tick when the lock request started */
    int settings_submenu;        /* third-level menu ChoicePurpose, -1 = none */
    int settings_submenu_aux;    /* saved choice_aux for the Settings submenu */
    int settings_submenu_focus;
    char settings_submenu_title[96];
    bool vol_out_open;           /* output device list expanded */
    bool vol_in_open;            /* input device list expanded */
    bool vol_apps_open;          /* application stream list expanded */
    bool desk_home;              /* game library home: recent/add rows */
    int home_section;            /* 0 = recently played, 1 = recently added */
    int active_theme;
    uint32_t theme_auto_check;
    int power_module;
    int power_focus;
    int power_submenu;      /* 0 = main power menu, 1 = reboot targets */
    FanState fan;
    bool power_adv_open;
    int power_row;
    int adv_focus;
    ScxState scx;
    int control_view;
    bool control_closing;
    bool control_osd;
    uint32_t control_osd_until;
    bool status_on_bar;
    int status_focus;
    bool control_return_status;
    int control_return_status_focus;
    /* Page focus state saved when the control centre opens, restored when it
     * closes so the ring never jumps to the first item. */
    bool control_focus_saved;
    bool control_prev_desk_on_side;
    bool control_prev_menu_bar;
    int control_prev_home_section;
    int control_prev_home_focus;
    uint32_t control_closed_at;   /* ms; swallows the close key that follows */
    uint32_t control_opened_at;
    char wifi_connect_ssid[128];
    bool wifi_connect_to_settings;
    Launcher launcher;
    Ui ui;
    UiLayout layout;
    TaskList tasks;
    int overview_focus;
    Screen overview_return_screen;
    bool overview_animate;
    bool overview_zoom_pending;   /* summon zoom waits until the workspace is visible */
    bool overview_transition;     /* summon shrink running: keep the page hidden */
    int overview_slide_dir;   /* -1 enter from left, +1 enter from right */
    bool overview_kill_armed;
    int overview_kill_index;
    /* Interactive screenshot preview hosted as a Taiji overlay above the app. */
    bool shot_preview_active;
    bool shot_preview_ready_pending;
    bool shot_preview_pause_app;
    bool shot_preview_stopped;
    int shot_preview_stop_target; /* negative pgid or pid */
    Screen shot_preview_return_screen;
    /* Control-centre overlay shown above a running fullscreen app. */
    bool control_app_overlay_active;
    bool control_overlay_paused;
    bool control_overlay_stopped;
    int control_overlay_stop_target; /* negative pgid or pid */
    JoystickLight jl;
    uint32_t jl_refresh_at;
    uint32_t jl_bright_at;
    int overview_close_pending;  /* index queued after the swipe-up animation */
    int pending_input_action;    /* gesture-generated input, run from ui_tick */
    int pending_overview_focus;  /* gesture-selected card, run from ui_tick */
    int pending_overview_activate;
    bool pending_overview_close;
    uint32_t overview_kill_at;

    Screen screen;
    ModalKind modal;
    bool scan_pending;
    bool scan_running;
    volatile bool scan_done;
    bool scan_ok;
    bool scan_background;   /* startup scan: never block the UI or hide a modal */
    pthread_t scan_thread;
    Library scan_result;
    bool desktop_scan_running;
    volatile bool desktop_scan_done;
    bool desktop_scan_notify;
    int desktop_added, desktop_updated, desktop_removed;
    pthread_t desktop_scan_thread;
    AppList desktop_scan_result;
    /* Online update (GitHub Releases) state for Taiji + companion projects. */
    UpdateComponent update_components[UPDATE_MAX_COMPONENTS];
    int update_component_count;
    bool update_checking;
    volatile bool update_check_done;
    bool update_check_ok;
    char update_error[160];
    bool update_installing;
    volatile bool update_install_done;
    bool update_install_ok;
    char update_install_msg[192];
    bool update_unified_check;
    bool update_unified_result_pending;
    bool update_unified_checked;
    /* ArmDeck offline update state (armdeck-update helper). */
    ArmdeckUpdateCandidate armdeck_updates[ARMDECK_UPDATE_MAX_CANDIDATES];
    int armdeck_update_count;
    bool armdeck_update_scanning;
    volatile bool armdeck_update_scan_done;
    bool armdeck_update_scan_ok;
    int armdeck_update_scan_rc;
    char armdeck_update_scan_source[ARMDECK_UPDATE_PATH_MAX];
    char armdeck_update_error[256];
    char armdeck_update_status_state[48];
    char armdeck_update_status_mode[32];
    char armdeck_update_status_version[80];
    char armdeck_update_status_message[256];
    char armdeck_update_status_error[256];
    char armdeck_update_status_source[ARMDECK_UPDATE_PATH_MAX];
    int armdeck_update_status_progress;
    bool armdeck_update_status_reboot_required;
    bool armdeck_update_status_requires_recovery;
    bool armdeck_update_installing;
    volatile bool armdeck_update_install_done;
    bool armdeck_update_install_ok;
    bool armdeck_update_install_online;
    int armdeck_update_install_code;
    char armdeck_update_install_msg[320];
    char armdeck_update_install_mode[32];
    char armdeck_update_install_version[80];
    char armdeck_update_install_slot[16];
    char armdeck_update_install_path[ARMDECK_UPDATE_PATH_MAX];
    bool armdeck_update_install_reboot_required;
    bool armdeck_update_install_requires_recovery;
    bool armdeck_update_install_download_only;
    bool armdeck_update_install_apply_enabled;
    bool armdeck_update_install_downloaded;
    char armdeck_update_install_image_path[ARMDECK_UPDATE_PATH_MAX];
    char armdeck_update_install_sha256[65];
    long long armdeck_update_install_size;
    char armdeck_update_pending_path[ARMDECK_UPDATE_PATH_MAX];
    char armdeck_update_pending_mode[32];
    char armdeck_update_pending_version[80];
    bool armdeck_update_pending_online;
    bool armdeck_update_status_poll_running;
    bool armdeck_update_status_thread_created;
    volatile bool armdeck_update_status_poll_stop;
    pthread_t armdeck_update_status_thread;
    uint32_t armdeck_update_ui_ms;
    bool dirty;
    /* Set for the app_rebuild() issued by app_goto_screen(): the rebuild is a
     * navigation, so a cached page view may be reused.  Any other rebuild is
     * a state change and forces the cached views to be rebuilt. */
    bool ui_reuse;
    bool home_refresh_pending;
    /* Sticky "walking the main menu" state for live page previews.  Kept
     * separately from menu_bar_focus so a page build cannot strand the
     * highlight on one entry. */
    bool side_nav;

    int home_focus;
    /* Columns the app grid actually rendered with (embedded layout). */
    int app_cols_rendered;
    /* New game desktop: sidebar focus and platform filter (0 = all). */
    int desk_side;
    bool desk_on_side;
    /* Focus is on the main (left) menu while browsing another page. */
    bool menu_bar_focus;
    int desk_platform;
    int home_page;

    char collection_id[80];
    char collection_name[160];
    char selected_game_id[80];
    int game_focus;
    int game_page;
    int app_focus;
    int app_focus_want;
    int app_page;
    bool app_badge;
    bool apps_refresh_pending;
    uint32_t desktop_recheck_at;
    int app_cat_focus;
    bool app_on_categories;
    bool app_reset_focus;
    bool apps_visited;
    bool nav_on_bar;
    bool modal_closing;
    int nav_focus;
    bool ime_visible;
    int ext_osk_fd;
    bool ext_osk_attached;
    char ext_osk_buf[1024];
    size_t ext_osk_len;
    bool ime_shift;
    bool ime_handling;
    char app_cat[32];
    int app_filter[64];
    int app_filter_count;
    int app_edit_index;
    int app_edit_row;
    int app_edit_page;
    bool app_edit_from_text;
    bool app_edit_from_home;
    bool ui_suspended;
    bool external_paused;
    int sort_mode;
    int filter_mode;
    int grid_columns;

    int settings_cat;
    int settings_row;
    bool settings_on_rail;
    bool settings_about;
    bool settings_license;
    int settings_page;

    int menu_focus;
    bool menu_info;
    char menu_game_id[80];   /* non-empty = game action menu instead of tool menu */
    char file_info_name[256];
    char file_info_type[32];
    char file_info_size[32];
    char file_info_time[64];
    char file_info_path[PATH_MAX];
    int choice_focus;
    CoreChoiceItem core_items[64];
    int core_item_count;
    char core_platform_id[80];
    char core_pending_game_id[80];
    char choice_game_id[80];
    bool core_picker_launch;
    bool core_picker_all;
    bool core_scrolled;
    int confirm_focus;
    int roots_focus;
    char modal_title[160];
    char modal_body[2048];
    char modal_hint[512];
    char input_buf[2048];
    int input_cursor;
    TextPurpose text_purpose;
    bool wallpaper_lock;    /* wallpaper picker target: true = lock screen */
    ChoicePurpose choice_purpose;
    ConfirmPurpose confirm_purpose;
    int modal_arg;

    char search_buf[256];
    int search_focus;

    int mapping_step;
    int mapping_values[4];

    char toast_text[512];
    uint32_t toast_until;

    /* previous state for launcher bookkeeping */
    char active_game_id[80];
    char active_app_id[64];
    char pending_app_id[64];
    char pending_evict_id[64];

    char files_cwd[PATH_MAX];
    FsList files_list;
    int files_focus;
    bool *files_marked;
    int files_marked_count;
    bool files_show_hidden;
    bool files_loaded;
    EditorState editor;
    SmbUi smb_ui;
    bool config_missing;
    bool oobe;
    int oobe_step;
    int oobe_focus;
    bool oobe_finishing;
    int oobe_tz;
    int oobe_date_field;
    int oobe_date[5];
    int oobe_tz_scroll;
    int oobe_content_scroll;
    int oobe_last_step;
    char oobe_rom[PATH_MAX];
    FilesPickMode files_pick;
    char files_pick_ext[512];   /* optional suffix filter for file selection */
    FilesPanel files_panel;
    Screen files_pick_return;
    FileLoc files_locs[FILE_LOC_MAX];
    int files_loc_count;
    int files_side_focus;
    bool files_on_sidebar;
    bool files_sidebar_open;
    bool files_sidebar_hidden;
    bool files_mount_running;
    volatile bool files_mount_done;
    bool files_mount_ok;
    bool files_mount_unmount;
    char files_mount_device[64];
    char files_mount_path[PATH_MAX];
    char files_mount_msg[256];
    bool files_mtp_running;
    volatile bool files_mtp_done;
    int files_mtp_result;
    bool files_mtp_panel;
    int files_mtp_focus;
    FileShare shares[FILE_SHARE_MAX];
    int share_count;
    bool smb_running;
    volatile bool smb_done;
    bool smb_ok;
    char smb_path[PATH_MAX];
    char smb_msg[256];
    char smb_host[256];
    char smb_share[128];
    char smb_user[128];
    char smb_pass[256];
    char **files_clip;
    int files_clip_count;
    bool files_clip_cut;
    bool files_op_running;
    bool media_import_running;
    bool media_import_done;
    bool media_import_ok;
    int media_import_files;
    char media_import_msg[192];
    char media_import_root[PATH_MAX];
    volatile bool files_op_done;
    volatile int files_op_result;
    pid_t files_op_pid;
    char files_message[160];
    char extract_archive[PATH_MAX];

    StorePackageList store_all;
    StorePackageList store_refresh_result;
    int *store_filter;
    int store_filter_count;
    int store_focus;
    int store_side_focus;
    int store_category;
    bool store_settings;
    int store_settings_focus;
    bool store_dropdown_open;
    int store_dropdown_focus;
    int store_scroll_pending;
    int store_view_row;
    int store_visible_rows;
    int store_update_count;
    int store_detail_index;
    int store_cols;
    int store_first;
    bool store_on_sidebar;
    bool store_loaded;
    bool store_detail;
    bool store_search_edit;
    bool store_refreshing;
    volatile bool store_refresh_done;
    volatile bool store_refresh_ok;
    volatile bool store_refresh_cancel;
    pthread_t store_thread;
    char store_error[256];
    bool store_task_running;
    volatile bool store_task_done;
    volatile bool store_task_ok;
    volatile bool store_task_cancel;
    int store_task_kind;
    int store_task_mirror;
    char store_task_stage[256];
    char store_task_name[160];
    int store_task_percent;
    char store_task_line[256];
    char store_task_output[200][256];
    int store_task_output_count;
    char store_featured[32][128];
    int store_featured_count;
    IconIndex store_icons;
    AppStreamIndex store_appstream;
    bool store_appstream_ready;
    bool store_icons_ready;
    bool store_icons_building;
    volatile bool store_icons_done;
    pthread_t store_icons_thread;
    char store_task_error[256];
    pthread_t store_task_thread;
    StoreBackend *store_task_backend;
    char **store_task_ids;
    int store_task_id_count;
    char store_search[96];
    char files_open_with_path[PATH_MAX];
    char files_open_with_mime[128];
    int files_open_with_apps[64];
    int files_open_with_count;
    int files_open_with_default;
    bool files_open_with_builtin;
    char pad_left_label[8];
    char pad_right_label[8];
    int64_t launch_started;

    bool text_input_active;
    int exit_code;
    char renderer_name[96];
    char renderer_info[192];
} App;

void app_init(App *app);
void app_run(App *app);
void app_free(App *app);

void app_input(App *app, InputAction action, const char *text);
void app_rebuild(App *app);
void app_refresh(App *app);
void app_rescan(App *app);
void app_start_background_scan(App *app);

int app_collections(App *app, Collection *out, int max);
int app_total_collections(App *app);
bool app_current_collection(App *app, Collection *out);
Game *app_selected_game(App *app);
void app_enter_collection(App *app, const char *id);
void app_open_game(App *app, const char *game_id);
void app_launch_game(App *app, Game *game);
void app_open_game_menu(App *app, Game *game);
void app_open_tool_menu(App *app);
Game *app_home_game_at_focus(App *app);
void app_home_sidebar_preview(App *app, int index);
void app_home_sidebar_preview_cancel(void);
void app_launch_store(App *app);
void app_launch_external(App *app);
void app_launch_app_entry(App *app, int app_index);
void app_resume_external(App *app);
void app_resume_app(App *app, const char *id);
bool app_task_state(App *app, const char *id, char *out, size_t out_size);
void app_refresh_runtime(App *app);
void app_set_ui_suspended(App *app, bool suspended);
void app_open_app_editor(App *app, int index);
void app_store_enter(App *app);
void app_store_poll(App *app);
void app_store_free(App *app);
void input_store(App *app, InputAction action, const char *text);
void app_open_control_center(App *app);
void app_open_joystick_light_settings(App *app);
void app_update_check_start(App *app);
int app_update_available_count(App *app);
int app_armdeck_valid_update_count(App *app);
void app_update_install_prompt(App *app);
void app_update_install_start(App *app);
void app_update_restart_session(App *app);
void app_update_poll(App *app);
bool app_armdeck_update_available(void);
void app_armdeck_update_scan_start(App *app, const char *source);
void app_armdeck_update_install_start(App *app, const char *path,
                                      const char *mode, const char *version,
                                      bool online);
void app_armdeck_update_prompt_candidate(App *app, int index);
void app_armdeck_update_reboot_start(App *app);
void app_settings_open_submenu(App *app, int purpose, const char *title, int aux);
size_t app_armdeck_update_submenu_note(App *app, int index, char *out,
                                      size_t out_size);
/* Open the built-in directory picker to add a ROM folder (or fall back to the
 * path text prompt if the picker binary is unavailable). */
void app_open_rom_dir_picker(App *app);
void app_open_media_dir_picker(App *app);
void app_open_armdeck_update_picker(App *app);
void app_open_wallpaper_picker(App *app, bool lock_screen);
void app_open_control_center_view(App *app, int view);
void app_open_power_menu(App *app);
void app_power_menu_activate(App *app, int index);
void app_power_action(App *app, int action);
bool app_reboot_platform_is_qcom(void);
void app_open_overview(App *app);
void app_close_overview(App *app);
void app_activate_task(App *app, int index);
void app_overview_open_task_now(App *app, int index);
void app_close_task(App *app, int index);
void app_control_set_perf(App *app, int mode);
void app_control_set_gpu(App *app, int mode);
int app_ui_scale_max(App *app);
int app_ui_scale_values(int *out, int cap, int max);
int app_effective_ui_scale(App *app);
int app_ui_scale_setting(App *app);
int app_third_party_scale_setting(App *app);
int app_ui_scale_base(App *app);
double app_output_scale_factor(App *app);
void app_control_toggle_wifi(App *app);
void app_control_toggle_bluetooth(App *app);
void app_control_select_radio(App *app, int radio);
void app_control_open_section(App *app, int row);
void app_save_tuning_config(App *app);
void app_apply_saved_tuning(App *app);
void app_control_rescan_wifi(App *app);
void app_control_activate(App *app);
void app_control_connect(App *app, int index);
void app_control_connect_bluetooth(App *app, int index);
void app_control_volume(App *app, int delta);
void app_control_volume_set(App *app, int volume);
void app_brightness_set(App *app, int percent);
void app_brightness_step(App *app, int delta);
void app_set_language(App *app, int lang);
int app_timezone_option_count(App *app);
const char *app_timezone_option_id(App *app, int index);
const char *app_timezone_option_label(App *app, int index);
void app_filter_apps(App *app);
void app_update_pad_labels(App *app);
/* User avatar settings (AccountsService / ~/.face compatible). */
void app_sync_avatar_path(App *app);
void app_open_avatar_picker(App *app);
void app_open_avatar_picker_file(App *app);
void app_apply_avatar_file(App *app, const char *path);
void app_reset_avatar(App *app);
int app_selected_app_index(App *app);
AppEntry *app_selected_entry(App *app);
void app_set_app_category(App *app, const char *id);
void app_toggle_favorite(App *app, Game *game);
void app_toggle_fixed(App *app, Game *game);
bool app_favorite_contains(App *app, const char *id);
void app_favorite_toggle(App *app, const char *id);
bool app_pinned_contains(App *app, const char *id);
void app_pinned_set(App *app, const char *id, bool pinned);
void app_open_text(App *app, TextPurpose purpose, int arg, const char *title,
                   const char *value, const char *hint);
void app_open_confirm(App *app, ConfirmPurpose purpose, int arg,
                      const char *title, const char *body);
void app_open_choice(App *app, ChoicePurpose purpose, const char *title);
void app_do_choice(App *app, int index, int value);
int app_choice_index_count(App *app);
int app_choice_current_option(App *app);
const char *app_choice_option_label(App *app, int index);
void app_settings_rows(App *app, int *count);
bool app_settings_row_info(App *app, int row, char *title, size_t title_size,
                           char *value, size_t value_size, int *kind);
/* Short "core / command" summary for one platform. */
void app_platform_core_summary(App *app, const char *platform_id,
                               char *buf, size_t size);
int app_settings_page_size(int cat);
void app_settings_category_entered(App *app, int cat);
void app_settings_activate(App *app, int row);
void app_settings_adjust(App *app, int row, int dir);
int app_settings_slider_value(App *app, int row);
const char *app_settings_group_title(App *app, int row);
void app_settings_submenu_click(App *app, int index);
void app_settings_submenu_back(App *app);
const char *app_settings_submenu_note(App *app, int index);
int app_settings_submenu_count(App *app);
const char *app_settings_submenu_option_label(App *app, int index);
const char *app_settings_category_name(int cat, const char **subtitle);
int app_settings_category_count(void);
int app_settings_rail_count(void);
int app_settings_rail_cat(int index);
int app_settings_rail_index(int cat);
void app_close_modal(App *app);
extern bool g_control_overlay_active;
void app_control_overlay_update(App *app);
void app_control_overlay_hide(void);
void app_menu_labels(App *app, const char **labels, MenuAction *actions, int *count);
void app_run_menu_action(App *app, MenuAction action);
void app_apply_gamepad_config(App *app);
void app_save_settings(App *app);
/* Applied on the UI thread after the sync worker finishes. */
void app_sync_apply_settings(App *app);
void app_apply_theme_style(App *app);
void app_sync_apply_favorites(App *app, const char *ids);
void app_goto_screen(App *app, Screen screen);
void app_files_enter(App *app);
void app_files_reload(App *app);
void app_files_poll(App *app);
void app_files_text_done(App *app);
void app_files_paste_now(App *app);
void app_files_delete_permanent(App *app);
void app_files_extract(App *app);
void app_files_extract_here(App *app);
void app_files_extract_to(App *app, const char *dir);
void app_files_pick_extract_dir(App *app);
void app_files_open_with_begin(App *app);
void app_files_open_with(App *app, int app_index, bool set_default);
void app_files_compress_now(App *app, int format);
void app_files_menu_action(App *app, MenuAction action);
bool app_files_favorite_path(App *app, char *out, size_t n);
bool app_files_favorite_contains(const char *path);
void app_files_favorite_toggle(App *app);
void input_files(App *app, InputAction action);
bool app_files_available(void);
bool app_files_pick_supported(App *app);
void app_files_favorites_reset(void);
void app_files_pick_begin(App *app, FilesPickMode mode, const char *exts);
void app_files_pick_start(App *app);
void app_files_smb_text_done(App *app);
void app_files_share_text_done(App *app);
void app_oobe_rom_done(App *app);
void app_oobe_date_open(App *app);
void app_oobe_date_apply(App *app);
void app_oobe_date_set_field(App *app, int field);
void oobe_input(App *app, InputAction action);
void oobe_finish(App *app);
void oobe_start(App *app, bool prefill);
void app_reset_settings(App *app);
void app_oobe_apply_language(App *app, int lang);
void app_oobe_apply_theme(App *app, int preset, bool auto_mode);
void app_oobe_apply_layout(App *app, int index);
void app_oobe_cycle_ui_scale(App *app, int dir);
void app_oobe_cycle_refresh(App *app, int dir);
void app_oobe_cycle_render(App *app, int dir);
void app_oobe_cycle_paused(App *app, int dir);
int app_timezone_current_option(App *app);
void app_files_smb_auth_done(App *app);
void app_shot_preview_finish(struct App *app);

#endif
