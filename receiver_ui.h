#ifndef RECEIVER_UI_H
#define RECEIVER_UI_H

#include "vmu_target.h"
#include "gdemu.h"
#include "receiver_clock.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RECEIVER_UI_GAME_ROWS = 7,
    RECEIVER_UI_FILTER_ROWS = 8,
    RECEIVER_UI_ZONE_ROWS = 8,
    RECEIVER_UI_ZONE_FIXED = 1,
    RECEIVER_UI_VMU_ROWS = 7,
    RECEIVER_UI_SPINNER_STEPS = 34,
    UI_FILTER_ALL = 0,
    UI_FILTER_FAVORITES = 1,
    UI_FILTER_COLLECTION = 2,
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
};

enum receiver_ui_games_view {
    UI_GAMES_LIST,
    UI_GAMES_COLLECTIONS,
    UI_GAMES_COLLECTION,
};

enum receiver_ui_vmu_view {
    UI_VMU_GRID,
    UI_VMU_FILES,
    UI_VMU_DETAILS,
    UI_VMU_HEADER,
    UI_VMU_ACTIONS,
    UI_VMU_DESTINATION,
    UI_VMU_CONFIRM,
};

enum receiver_ui_connection_view {
    UI_CONNECTION_OVERVIEW,
    UI_CONNECTION_REGIONS,
    UI_CONNECTION_ZONES,
    UI_CONNECTION_OFFSET,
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
    UI_ACTION_TIMEZONE,
    UI_ACTION_CHECKPOINT,
};

struct receiver_ui_event {
    enum receiver_ui_action action;
    unsigned slot;
    unsigned destination;
    unsigned source_generation, destination_generation;
    size_t file_index;
    enum target_operation operation;
    bool replace;
};

struct receiver_ui {
    enum receiver_ui_tab tab;
    bool has_games;
    size_t selected, scroll;
    size_t filter, filter_selected, filter_scroll;
    enum receiver_ui_games_view games_view;
    size_t visible_count;
    uint16_t visible[GDEMU_MAX_SLOT - 1u];
    unsigned vmu_selected, vmu_destination;
    enum receiver_ui_vmu_view vmu_view, vmu_action_parent;
    struct target_catalog vmu_catalog;
    struct target_file_details vmu_details;
    unsigned vmu_icon_frame;
    uint64_t vmu_icon_started_at;
    bool vmu_icon_animation_started;
    size_t vmu_file_selected, vmu_scroll, vmu_menu_selected;
    bool vmu_marked[TARGET_MAX_FILES];
    size_t vmu_marked_count;
    size_t vmu_action_count;
    unsigned vmu_action_blocks, vmu_destination_generation;
    enum target_operation vmu_operation;
    bool vmu_replace, vmu_all, vmu_details_available;
    enum receiver_ui_action vmu_pending;
    char vmu_notice[128];
    enum receiver_ui_connection_view connection_view;
    size_t zone_region, zone_region_scroll, zone_selected, zone_scroll;
    int zone_offset_minutes;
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
    bool has_address, modem_connected, busy;
    unsigned launch_slot;
    bool launch_ready;
    unsigned launch_spinner_phase;
    char ip[16];
    char clock[6];
    unsigned timezone;
    enum receiver_clock_status clock_status;
    bool timezone_saved;
    bool checkpoint_enabled, checkpoint_saved;
    enum receiver_settings_status checkpoint_status;
    char status[128];
};

void receiver_ui_init(struct receiver_ui *ui, bool has_games, bool native_catalog,
                      bool waiting_to_dial);
struct receiver_ui_event receiver_ui_update(struct receiver_ui *ui, unsigned buttons,
    uint64_t now_ms, bool waiting_to_dial, bool busy, bool launching,
    const struct receiver_ui_snapshot *snapshot);
/* Copy the selection for a VMU_MANAGE event before starting asynchronous work. */
size_t receiver_ui_vmu_files(const struct receiver_ui *ui, struct target_file *out);
/* Apply a result on the UI thread. A completed mutation can include a refreshed
   catalog for the original mounted card, including after a partial failure. */
void receiver_ui_vmu_complete(struct receiver_ui *ui, enum receiver_ui_action action,
    bool success, const struct target_catalog *catalog,
    const struct target_file_details *details, const char *message);
const char *receiver_ui_filter_name(size_t filter);
/* Named zones are grouped by region, with fixed offsets as their own row. */
size_t receiver_ui_zone_group_count(void);
struct receiver_ui_zone_group receiver_ui_zone_group(size_t index);
/* Poll at a higher rate while an animated VMU icon is visible. */
bool receiver_ui_icon_animating(const struct receiver_ui *ui);

void receiver_ui_draw(const struct receiver_ui *ui,
                      const struct receiver_ui_snapshot *snapshot);
void receiver_ui_draw_startup(const char *message);

#endif
