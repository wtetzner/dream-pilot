#ifndef RECEIVER_UI_H
#define RECEIVER_UI_H

#include "vmu_target.h"
#include "gdemu.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RECEIVER_UI_GAME_ROWS = 7,
    RECEIVER_UI_FILTER_ROWS = 8,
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

enum receiver_ui_action {
    UI_ACTION_NONE,
    UI_ACTION_LAUNCH,
    UI_ACTION_DIAL,
};

struct receiver_ui_event {
    enum receiver_ui_action action;
    unsigned slot;
};

struct receiver_ui {
    enum receiver_ui_tab tab;
    bool has_games;
    size_t selected, scroll;
    size_t filter, filter_selected, filter_scroll;
    enum receiver_ui_games_view games_view;
    size_t visible_count;
    uint16_t visible[GDEMU_MAX_SLOT - 1u];
    unsigned vmu_selected;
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
    char status[128];
};

void receiver_ui_init(struct receiver_ui *ui, bool has_games, bool native_catalog,
                      bool waiting_to_dial);
struct receiver_ui_event receiver_ui_update(struct receiver_ui *ui, unsigned buttons,
    uint64_t now_ms, bool waiting_to_dial, bool busy, bool launching);
const char *receiver_ui_filter_name(size_t filter);

void receiver_ui_draw(const struct receiver_ui *ui,
                      const struct receiver_ui_snapshot *snapshot);
void receiver_ui_draw_startup(const char *message);

#endif
