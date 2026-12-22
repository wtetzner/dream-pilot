#include "receiver_ui.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct gdemu_game games[23];
static uint16_t first_collection[] = {0};
static uint16_t last_collection[] = {9};
static size_t game_count = sizeof(games) / sizeof(games[0]);
static const char *collections[] = {"First", "2", "3", "4", "5", "6", "7", "8", "9", "Last"};

const struct gdemu_game *gdemu_games(size_t *count) {
    *count = game_count;
    return games;
}

size_t gdemu_collection_count(void) {
    return sizeof(collections) / sizeof(collections[0]);
}

const char *gdemu_collection_name(size_t index) {
    assert(index < gdemu_collection_count());
    return collections[index];
}

static void no_action(struct receiver_ui_event event) {
    assert(event.action == UI_ACTION_NONE && !event.slot);
}

static uint64_t time_ms;
static struct receiver_ui_event tap(struct receiver_ui *ui, unsigned buttons,
                                    bool waiting, bool busy) {
    no_action(receiver_ui_update(ui, 0, ++time_ms, waiting, busy, false));
    return receiver_ui_update(ui, buttons, ++time_ms, waiting, busy, false);
}

static void check_game_hierarchy(void) {
    struct receiver_ui ui;
    receiver_ui_init(&ui, true, true, false);

    // B at the root preserves selection and never switches tabs.
    no_action(tap(&ui, UI_RIGHT, false, false));
    size_t selected = ui.selected;
    size_t scroll = ui.scroll;
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);
    assert(ui.selected == selected && ui.scroll == scroll);

    // Shortcut Favorites has All games as its parent.
    no_action(tap(&ui, UI_X, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_FAVORITES && ui.visible_count == 8);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL && ui.visible_count == 23);

    // The Favorites collection has the collection picker as its parent.
    no_action(tap(&ui, UI_Y, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == UI_FILTER_ALL);
    no_action(tap(&ui, UI_DOWN, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == UI_FILTER_FAVORITES && ui.visible_count == 8);
    no_action(tap(&ui, UI_UP, false, false));
    selected = ui.selected;
    scroll = ui.scroll;
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_COLLECTION && ui.filter == UI_FILTER_FAVORITES);
    assert(ui.selected == selected && ui.scroll == scroll);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == UI_FILTER_FAVORITES);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);

    // X toggles out of Favorites even when entered via the picker.
    no_action(tap(&ui, UI_Y, false, false));
    no_action(tap(&ui, UI_DOWN, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == UI_FILTER_FAVORITES);
    no_action(tap(&ui, UI_X, false, false));
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);

    // Choosing All games explicitly also returns to the root.
    no_action(tap(&ui, UI_Y, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);

    // Y opens the picker with the current filter highlighted, and closes it
    // to All games. X from the picker opens the shortcut Favorites list.
    no_action(tap(&ui, UI_X, false, false));
    no_action(tap(&ui, UI_Y, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == UI_FILTER_FAVORITES);
    no_action(tap(&ui, UI_Y, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);
    no_action(tap(&ui, UI_X, false, false));
    no_action(tap(&ui, UI_Y, false, false));
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);
    no_action(tap(&ui, UI_X, false, false));
    no_action(tap(&ui, UI_Y, false, false));
    no_action(tap(&ui, UI_X, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_FAVORITES);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);

    // X from a custom collection opens the shortcut Favorites list too.
    no_action(tap(&ui, UI_Y, false, false));
    no_action(tap(&ui, UI_DOWN, false, false));
    no_action(tap(&ui, UI_DOWN, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == UI_FILTER_COLLECTION && ui.visible_count == 2);
    no_action(tap(&ui, UI_X, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_FAVORITES && ui.visible_count == 8);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL);
}

static void check_launch_modal(void) {
    struct receiver_ui ui;
    receiver_ui_init(&ui, true, true, false);
    no_action(tap(&ui, UI_X, false, false));
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.filter == UI_FILTER_FAVORITES && ui.selected == 1);

    // Every action is blocked, even if the ordinary transfer flag is clear.
    const unsigned blocked[] = {
        UI_A, UI_B, UI_X, UI_Y, UI_START, UI_NEXT_TAB, UI_PREV_TAB,
        UI_UP, UI_DOWN, UI_LEFT, UI_RIGHT,
    };
    for(size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); ++i) {
        no_action(receiver_ui_update(&ui, 0, ++time_ms, false, false, true));
        no_action(receiver_ui_update(&ui, blocked[i], ++time_ms, false, false, true));
        assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_LIST &&
               ui.filter == UI_FILTER_FAVORITES && ui.selected == 1);
    }

    // A held direction must not trigger an overdue repeat when reopening.
    time_ms += 1000;
    no_action(receiver_ui_update(&ui, UI_RIGHT, time_ms, false, false, false));
    assert(ui.selected == 1);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 7);

    // Buttons held when a failed launch closes the modal cannot do anything
    // until released and pressed again.
    const unsigned edge_buttons[] = {UI_A, UI_B, UI_NEXT_TAB};
    for(size_t i = 0; i < sizeof(edge_buttons) / sizeof(edge_buttons[0]); ++i) {
        no_action(receiver_ui_update(&ui, 0, ++time_ms, false, true, true));
        no_action(receiver_ui_update(&ui, edge_buttons[i], ++time_ms, false, true, true));
        no_action(receiver_ui_update(&ui, edge_buttons[i], ++time_ms, false, false, false));
        assert(ui.tab == UI_TAB_GAMES && ui.filter == UI_FILTER_FAVORITES && ui.selected == 7);
    }
    struct receiver_ui_event event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 23);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.filter == UI_FILTER_ALL);
    no_action(tap(&ui, UI_Y, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS);
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, true, true));
    assert(ui.games_view == UI_GAMES_COLLECTIONS);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(receiver_ui_update(&ui, UI_DOWN, ++time_ms, false, true, true));
    assert(ui.vmu_selected == 0);
    no_action(tap(&ui, UI_NEXT_TAB, true, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, true, true));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, false, false));
    event = tap(&ui, UI_A, true, false);
    assert(event.action == UI_ACTION_DIAL);
}

int main(void) {
    for(size_t i = 0; i < game_count; ++i) {
        games[i].slot = i + 2;
        games[i].favorite = i % 3 == 0;
        if(i < 2) {
            games[i].collections = first_collection;
            games[i].collection_count = 1;
        }
        if(i == 22) {
            games[i].collections = last_collection;
            games[i].collection_count = 1;
        }
    }

    struct receiver_ui ui;
    receiver_ui_init(&ui, true, true, false);
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_LIST &&
           ui.filter == UI_FILTER_ALL && ui.visible_count == 23 && ui.scroll == 0);
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false));
    struct receiver_ui_event event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 2);

    no_action(tap(&ui, UI_UP, false, false));
    assert(ui.selected == 22 && ui.scroll == 16);
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 0 && ui.scroll == 0);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 7 && ui.scroll == 1);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 14 && ui.scroll == 8);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 21 && ui.scroll == 15);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 22 && ui.scroll == 16);
    no_action(tap(&ui, UI_LEFT, false, false));
    assert(ui.selected == 15 && ui.scroll == 15);

    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 16);
    uint64_t start = time_ms;
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 349, false, false, false));
    assert(ui.selected == 16);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 350, false, false, false));
    assert(ui.selected == 17);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 439, false, false, false));
    assert(ui.selected == 17);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 440, false, false, false));
    assert(ui.selected == 18);
    time_ms = start + 440;
    no_action(tap(&ui, UI_UP, false, true));
    assert(ui.selected == 17);

    no_action(tap(&ui, UI_X, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_FAVORITES &&
           ui.visible_count == 8 && !ui.selected && !ui.scroll);
    no_action(tap(&ui, UI_UP, false, false));
    event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 23);
    no_action(tap(&ui, UI_Y, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == UI_FILTER_FAVORITES);
    no_action(tap(&ui, UI_UP, false, false));
    no_action(tap(&ui, UI_UP, false, false));
    assert(ui.filter_selected == 11 && ui.filter_scroll == 4);
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == 11 &&
           ui.visible_count == 1 && !ui.selected && !ui.scroll);
    assert(strcmp(receiver_ui_filter_name(ui.filter), "Last") == 0);
    event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 24);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == 11 && ui.filter_scroll == 4);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_COLLECTIONS &&
           ui.filter_selected == 11 && ui.filter_scroll == 4);
    no_action(tap(&ui, UI_UP, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == 10 &&
           !ui.visible_count && !ui.selected && !ui.scroll);
    no_action(tap(&ui, UI_A, false, false));
    no_action(tap(&ui, UI_UP, false, false));
    assert(!ui.selected && !ui.scroll);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == 10 && ui.filter_scroll == 4);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL && ui.visible_count == 23);

    no_action(tap(&ui, UI_START | UI_A, true, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_UP, false, false));
    assert(ui.vmu_selected == 6);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.vmu_selected == 7);
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.vmu_selected == 1);
    no_action(tap(&ui, UI_START | UI_A, true, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, false, false));
    event = tap(&ui, UI_A, true, false);
    assert(event.action == UI_ACTION_DIAL);
    no_action(tap(&ui, UI_B, true, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(tap(&ui, UI_A, true, true));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, false, false));
    no_action(tap(&ui, UI_A, false, false));
    no_action(tap(&ui, UI_PREV_TAB, false, true));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_PREV_TAB, false, true));
    assert(ui.tab == UI_TAB_GAMES);
    no_action(tap(&ui, UI_X, false, false));
    assert(ui.visible_count == 8);
    no_action(tap(&ui, UI_A, false, true));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false));
    event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 2);

    receiver_ui_init(&ui, false, false, false);
    assert(ui.tab == UI_TAB_VMUS && !ui.visible_count);
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    receiver_ui_init(&ui, true, false, false);
    assert(ui.tab == UI_TAB_VMUS && ui.visible_count == 23);
    receiver_ui_init(&ui, true, true, true);
    assert(ui.tab == UI_TAB_CONNECTION);

    check_game_hierarchy();
    check_launch_modal();

    game_count = 0;
    receiver_ui_init(&ui, true, true, false);
    no_action(tap(&ui, UI_UP, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.tab == UI_TAB_GAMES && !ui.visible_count && !ui.selected && !ui.scroll);
    puts("receiver UI navigation passed");
}
