#ifndef RECEIVER_UI_H
#define RECEIVER_UI_H

#include "vmu_target.h"
#include "gdemu.h"
#include "receiver_clock.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RECEIVER_UI_GAME_ROWS = 9,
    RECEIVER_UI_GRID_COLS = 4,
    RECEIVER_UI_GRID_ROWS = 2,
    RECEIVER_UI_GRID_VISIBLE = RECEIVER_UI_GRID_COLS * RECEIVER_UI_GRID_ROWS,
    RECEIVER_UI_LARGE_COLS = 2,
    RECEIVER_UI_LARGE_VISIBLE = 2,
    RECEIVER_UI_CAROUSEL_PAGE = 5,
    RECEIVER_UI_COMPACT_ROWS = 12,
    RECEIVER_UI_JUMP_MAX = 64,
    RECEIVER_UI_DISC_ROWS = 6,
    RECEIVER_UI_FILTER_ROWS = 8,
    RECEIVER_UI_ZONE_ROWS = 8,
    RECEIVER_UI_ZONE_FIXED = 1,
    RECEIVER_UI_VMU_ROWS = 6,
    RECEIVER_UI_SYSTEM_ROWS = 8,
    RECEIVER_UI_SPINNER_STEPS = 34,
    UI_FILTER_ALL = 0,
    UI_FILTER_FAVORITES = 1,
    UI_FILTER_NON_VGA = 2,
    UI_FILTER_VGA = 3,
    UI_FILTER_MULTIDISC = 4,
    UI_FILTER_WINCE = 5,
    UI_FILTER_REGION_U = 6,
    UI_FILTER_REGION_J = 7,
    UI_FILTER_REGION_E = 8,
    UI_FILTER_COLLECTION = 9,
};

enum receiver_ui_button {
    UI_UP = 1u << 0,
    UI_DOWN = 1u << 1,
    UI_LEFT = 1u << 2,
    UI_RIGHT = 1u << 3,
    UI_A = 1u << 4,
    UI_B = 1u << 5,
    UI_X = 1u << 6,
    UI_Y = 1u << 7,
    UI_PREV_TAB = 1u << 8,
    UI_NEXT_TAB = 1u << 9,
    UI_START = 1u << 10,
};

enum receiver_ui_tab {
    UI_TAB_GAMES,
    UI_TAB_VMUS,
    UI_TAB_CONNECTION,
    UI_TAB_SYSTEM,
};

enum receiver_ui_games_view {
    UI_GAMES_LIST,
    UI_GAMES_COLLECTIONS,
    UI_GAMES_COLLECTION,
    UI_GAMES_DISC_PICKER,
    UI_GAMES_OPTIONS,
};

enum receiver_ui_game_sort {
    UI_SORT_SLOT = 0,
    UI_SORT_TITLE_ASC = 1,
    UI_SORT_TITLE_DESC = 2,
    UI_SORT_DATE_ASC = 3,
    UI_SORT_DATE_DESC = 4,
    UI_SORT_REGION = 5,
    UI_SORT_NON_VGA = 6,
    UI_SORT_VGA = 7,
    UI_SORT_COUNT = 8,
};

struct receiver_ui_jump_group {
    char label[12];
    size_t first;
    size_t count;
};

enum receiver_ui_vmu_view {
    UI_VMU_GRID,
    UI_VMU_FILES,
    UI_VMU_DETAILS,
    UI_VMU_HEADER,
    UI_VMU_ACTIONS,
    UI_VMU_DESTINATION,
    UI_VMU_CONFIRM,
    UI_VMU_FORMAT_CONFIRM,
    UI_VMU_CUSTOMIZE,
};

enum receiver_ui_system_view {
    UI_SYSTEM_OVERVIEW,
    UI_SYSTEM_TEXT_EDIT,
    UI_SYSTEM_CLOCK_EDIT,
    UI_SYSTEM_ZONE_REGIONS,
    UI_SYSTEM_ZONE_CITIES,
    UI_SYSTEM_ZONE_OFFSET,
    UI_SYSTEM_LANGUAGE,
    UI_SYSTEM_BIOS_CONFIRM,
};

enum receiver_ui_system_item {
    UI_SYSTEM_CONSOLE_NAME = 0,
    UI_SYSTEM_HOSTNAME = 1,
    UI_SYSTEM_CLOCK_MODE = 2,
    UI_SYSTEM_DATE_TIME = 3,
    UI_SYSTEM_TIMEZONE = 4,
    UI_SYSTEM_CHECKPOINT = 5,
    UI_SYSTEM_LANGUAGE_ITEM = 6,
    UI_SYSTEM_AUDIO = 7,
    UI_SYSTEM_AUTOSTART = 8,
    UI_SYSTEM_FORCE_VGA = 9,
    UI_SYSTEM_FAST_BOOT = 10,
    UI_SYSTEM_GAMES_VIEW = 11,
    UI_SYSTEM_EXIT_BIOS = 12,
    UI_SYSTEM_ITEM_COUNT = 13,
};

enum receiver_ui_key {
    UI_KEY_NONE = 0,
    UI_KEY_CHAR,
    UI_KEY_BACKSPACE,
    UI_KEY_DELETE,
    UI_KEY_LEFT,
    UI_KEY_RIGHT,
    UI_KEY_HOME,
    UI_KEY_END,
    UI_KEY_ENTER,
    UI_KEY_ESCAPE,
    UI_KEY_CLEAR,
};

struct receiver_ui_zone_group {
    size_t first, count;
    bool fixed;
};

enum receiver_ui_action {
    UI_ACTION_NONE,
    UI_ACTION_LAUNCH,
    UI_ACTION_DIAL,
    UI_ACTION_VMU_OPEN,
    UI_ACTION_VMU_DETAILS,
    UI_ACTION_VMU_MANAGE,
    UI_ACTION_VMU_FORMAT,
    UI_ACTION_VMU_APPEARANCE,
    UI_ACTION_TIMEZONE,
    UI_ACTION_CHECKPOINT,
    UI_ACTION_CLOCK_NTP,
    UI_ACTION_CLOCK_SET,
    UI_ACTION_SYSTEM_LANGUAGE,
    UI_ACTION_SYSTEM_AUDIO,
    UI_ACTION_SYSTEM_AUTOSTART,
    UI_ACTION_CONSOLE_NAME,
    UI_ACTION_HOSTNAME,
    UI_ACTION_FORCE_VGA,
    UI_ACTION_FAST_BOOT,
    UI_ACTION_GAMES_LAYOUT,
    UI_ACTION_EXIT_BIOS,
};

struct receiver_ui_color_preset {
    const char *name;
    bool use_custom_color;
    uint8_t red, green, blue, alpha;
};

struct receiver_ui_event {
    enum receiver_ui_action action;
    unsigned slot;
    unsigned destination;
    unsigned source_generation, destination_generation;
    size_t file_index;
    enum target_operation operation;
    bool replace;
    uint8_t vga_override;
    uint8_t fast_boot_override;
    struct target_appearance appearance;
    bool clear_icondata;
    struct receiver_clock_time clock_time;
    char text[RECEIVER_NAME_MAX + 1];
};

struct receiver_ui {
    enum receiver_ui_tab tab;
    bool has_games;
    size_t selected, scroll;
    size_t filter, filter_selected, filter_scroll;
    uint8_t games_layout;
    uint8_t game_sort;
    enum receiver_ui_games_view games_view, games_disc_parent, games_options_parent;
    unsigned games_options_row;
    size_t jump_selected;
    uint8_t launch_vga_override;
    uint8_t launch_fast_boot_override;
    size_t disc_selected, disc_scroll;
    size_t visible_count;
    uint16_t visible[GDEMU_MAX_SLOT - 1u];
    unsigned vmu_selected, vmu_destination, vmu_format_generation, vmu_customize_generation;
    enum receiver_ui_vmu_view vmu_view, vmu_action_parent;
    struct target_catalog vmu_catalog;
    struct target_file_details vmu_details;
    unsigned vmu_icon_frame;
    uint64_t vmu_icon_started_at;
    bool vmu_icon_animation_started;
    unsigned vmu_grid_frames[8];
    uint64_t vmu_grid_started_at;
    bool vmu_grid_animation_started, vmu_grid_animating;
    unsigned vmu_customize_row;
    struct target_appearance vmu_customize_appearance;
    bool vmu_customize_has_icondata, vmu_customize_clear_icondata;
    size_t vmu_file_selected, vmu_scroll, vmu_menu_selected;
    bool vmu_marked[TARGET_MAX_FILES];
    size_t vmu_marked_count;
    size_t vmu_action_count;
    unsigned vmu_action_blocks, vmu_destination_generation;
    enum target_operation vmu_operation;
    bool vmu_replace, vmu_all, vmu_details_available;
    enum receiver_ui_action vmu_pending;
    char vmu_notice[128];
    enum receiver_ui_system_view system_view;
    size_t system_selected, system_scroll;
    size_t zone_region, zone_region_scroll, zone_selected, zone_scroll;
    int zone_offset_minutes;
    unsigned clock_field;
    struct receiver_clock_time clock_edit;
    unsigned language_selected;
    bool text_edit_hostname;
    char text_edit[RECEIVER_NAME_MAX + 1];
    size_t text_edit_len, text_edit_cursor;
    unsigned osk_row, osk_col, osk_page;
    char text_edit_error[80];
    unsigned previous_buttons, repeat_buttons;
    uint64_t repeat_at;
};

struct receiver_ui_slot {
    bool scanned;
    struct target_info info;
};

struct receiver_ui_snapshot {
    struct receiver_ui_slot slots[4][2];
    bool modem, ethernet, waiting_to_dial, serial, serial_in_use;
    bool has_address, modem_connected, busy, keyboard_connected;
    unsigned launch_slot;
    bool launch_ready;
    unsigned launch_spinner_phase;
    char ip[16];
    char lan_ip[16];
    char mac[18];
    char console_id[17];
    char console_name[RECEIVER_NAME_MAX + 1];
    char hostname[RECEIVER_HOSTNAME_MAX + 1];
    char clock[6];
    struct receiver_clock_time local_time;
    unsigned timezone;
    enum receiver_clock_status clock_status;
    bool timezone_saved;
    bool ntp_enabled, ntp_saved;
    bool checkpoint, checkpoint_saved;
    enum receiver_settings_status checkpoint_status;
    bool vga_cable;
    bool force_vga, force_vga_saved;
    bool fast_boot, fast_boot_saved;
    uint8_t default_games_layout;
    bool default_games_layout_saved;
    bool system_settings_available;
    struct receiver_system_settings system_settings;
    enum receiver_settings_status system_settings_status;
    bool has_game_cover;
    uint16_t game_cover_index;
    uint16_t game_cover_bytes;
    uint8_t grid_cover_mask;
    uint16_t grid_cover_indices[RECEIVER_UI_GRID_VISIBLE];
    char status[128];
};

bool receiver_ui_selected_game(const struct receiver_ui *ui, size_t *game_index);
size_t receiver_ui_visible_grid_games(const struct receiver_ui *ui,
                                      uint16_t out[RECEIVER_UI_GRID_VISIBLE]);

void receiver_ui_init(struct receiver_ui *ui, bool has_games, bool native_catalog,
                      bool waiting_to_dial);
void receiver_ui_set_games_layout(struct receiver_ui *ui, uint8_t layout);
struct receiver_ui_event receiver_ui_update(struct receiver_ui *ui, unsigned buttons,
    uint64_t now_ms, bool waiting_to_dial, bool busy, bool launching,
    const struct receiver_ui_snapshot *snapshot);
struct receiver_ui_event receiver_ui_key_event(struct receiver_ui *ui,
    enum receiver_ui_key key, char ch, bool busy);
unsigned receiver_ui_osk_row_len(bool hostname, unsigned row);
const char *receiver_ui_osk_label(bool hostname, unsigned page, unsigned row,
                                  unsigned col, char scratch[8]);
/* Copy the selection for a VMU_MANAGE event before starting asynchronous work. */
size_t receiver_ui_vmu_files(const struct receiver_ui *ui, struct target_file *out);
/* Apply a result on the UI thread. A completed mutation can include a refreshed
   catalog for the original mounted card, including after a partial failure. */
void receiver_ui_vmu_complete(struct receiver_ui *ui, enum receiver_ui_action action,
    bool success, const struct target_catalog *catalog,
    const struct target_file_details *details, const char *message);
const char *receiver_ui_filter_name(size_t filter);
size_t receiver_ui_filter_count(void);
size_t receiver_ui_filter_game_count(size_t filter);
const char *receiver_ui_sort_name(unsigned sort);
const char *receiver_ui_layout_name(unsigned layout);
size_t receiver_ui_jump_groups(const struct receiver_ui *ui,
                               struct receiver_ui_jump_group *out,
                               size_t max_groups);
const char *receiver_ui_language_name(unsigned language);
const char *receiver_ui_vmu_icon_name(unsigned shape);
size_t receiver_ui_vmu_preset_count(void);
struct receiver_ui_color_preset receiver_ui_vmu_preset(size_t index);
int receiver_ui_vmu_preset_match(const struct target_appearance *appearance);
/* Named zones are grouped by region, with fixed offsets as their own row. */
size_t receiver_ui_zone_group_count(void);
struct receiver_ui_zone_group receiver_ui_zone_group(size_t index);
/* Poll at a higher rate while an animated VMU icon is visible. */
bool receiver_ui_icon_animating(const struct receiver_ui *ui);

void receiver_ui_draw(const struct receiver_ui *ui,
                      const struct receiver_ui_snapshot *snapshot);
void receiver_ui_draw_startup(const char *message);

#endif
