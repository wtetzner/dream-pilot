#include "receiver_ui.h"
#include "receiver_timezones.h"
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
    no_action(receiver_ui_update(ui, 0, ++time_ms, waiting, busy, false, NULL));
    return receiver_ui_update(ui, buttons, ++time_ms, waiting, busy, false, NULL);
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
        no_action(receiver_ui_update(&ui, 0, ++time_ms, false, false, true, NULL));
        no_action(receiver_ui_update(&ui, blocked[i], ++time_ms, false, false, true, NULL));
        assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_LIST &&
               ui.filter == UI_FILTER_FAVORITES && ui.selected == 1);
    }

    // A held direction must not trigger an overdue repeat when reopening.
    time_ms += 1000;
    no_action(receiver_ui_update(&ui, UI_RIGHT, time_ms, false, false, false, NULL));
    assert(ui.selected == 1);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 7);

    // Buttons held when a failed launch closes the modal cannot do anything
    // until released and pressed again.
    const unsigned edge_buttons[] = {UI_A, UI_B, UI_NEXT_TAB};
    for(size_t i = 0; i < sizeof(edge_buttons) / sizeof(edge_buttons[0]); ++i) {
        no_action(receiver_ui_update(&ui, 0, ++time_ms, false, true, true, NULL));
        no_action(receiver_ui_update(&ui, edge_buttons[i], ++time_ms, false, true, true, NULL));
        no_action(receiver_ui_update(&ui, edge_buttons[i], ++time_ms, false, false, false, NULL));
        assert(ui.tab == UI_TAB_GAMES && ui.filter == UI_FILTER_FAVORITES && ui.selected == 7);
    }
    struct receiver_ui_event event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 23);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.filter == UI_FILTER_ALL);
    no_action(tap(&ui, UI_Y, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS);
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, true, true, NULL));
    assert(ui.games_view == UI_GAMES_COLLECTIONS);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(receiver_ui_update(&ui, UI_DOWN, ++time_ms, false, true, true, NULL));
    assert(ui.vmu_selected == 0);
    no_action(tap(&ui, UI_NEXT_TAB, true, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, true, true, NULL));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, false, false, NULL));
    event = tap(&ui, UI_A, true, false);
    assert(event.action == UI_ACTION_DIAL);
}

static struct receiver_ui_event connection_tap(struct receiver_ui *ui, unsigned buttons,
    bool waiting, bool busy, const struct receiver_ui_snapshot *snapshot) {
    no_action(receiver_ui_update(ui, 0, ++time_ms, waiting, busy, false, snapshot));
    return receiver_ui_update(ui, buttons, ++time_ms, waiting, busy, false, snapshot);
}

static void check_timezone_picker(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    size_t new_york, london;
    assert(receiver_zone_find("America/New_York", &new_york));
    assert(receiver_zone_find("Europe/London", &london));
    assert(receiver_ui_zone_group_count() > 1);
    receiver_ui_init(&ui, true, true, true);

    // The clock setting does not interfere with dialing DreamPi.
    struct receiver_ui_event event = connection_tap(&ui, UI_A, true, false, &snapshot);
    assert(event.action == UI_ACTION_DIAL);
    snapshot.checkpoint_enabled = true;
    event = connection_tap(&ui, UI_Y, true, false, &snapshot);
    assert(event.action == UI_ACTION_CHECKPOINT && event.slot == 0);
    snapshot.checkpoint_enabled = false;
    event = connection_tap(&ui, UI_Y, true, false, &snapshot);
    assert(event.action == UI_ACTION_CHECKPOINT && event.slot == 1);
    no_action(connection_tap(&ui, UI_Y, true, true, &snapshot));
    no_action(connection_tap(&ui, UI_X, true, false, &snapshot));
    no_action(connection_tap(&ui, UI_Y, true, false, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_REGIONS && ui.zone_region == 0);
    event = connection_tap(&ui, UI_A, true, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == 0);
    assert(ui.connection_view == UI_CONNECTION_OVERVIEW);

    // Remote zone settings are reflected when the picker opens.
    snapshot.timezone = (unsigned)new_york;
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    struct receiver_ui_zone_group group = receiver_ui_zone_group(ui.zone_region);
    assert(new_york >= group.first && new_york - group.first < group.count);
    assert(ui.zone_region - ui.zone_region_scroll < RECEIVER_UI_ZONE_ROWS);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_ZONES && ui.zone_selected == new_york - group.first);
    assert(ui.zone_selected - ui.zone_scroll < RECEIVER_UI_ZONE_ROWS);
    no_action(connection_tap(&ui, UI_A, true, true, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_ZONES);

    // The city list pages, wraps, and preserves the region on B.
    size_t selected = ui.zone_selected;
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot));
    size_t next = selected + RECEIVER_UI_ZONE_ROWS;
    if(next >= group.count)
        next = group.count - 1;
    assert(ui.zone_selected == next && next - ui.zone_scroll < RECEIVER_UI_ZONE_ROWS);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == group.first + next);
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    size_t region = ui.zone_region;
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.zone_region == region && ui.connection_view == UI_CONNECTION_REGIONS);
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_OVERVIEW);

    snapshot.timezone = (unsigned)london;
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    group = receiver_ui_zone_group(ui.zone_region);
    assert(london >= group.first && london - group.first < group.count);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.zone_selected == london - group.first);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_VMUS && ui.connection_view == UI_CONNECTION_OVERVIEW);
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_GAMES);
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    assert(ui.filter == UI_FILTER_FAVORITES);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_CONNECTION && ui.connection_view == UI_CONNECTION_OVERVIEW);
}

static void check_fixed_offset_picker(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    receiver_ui_init(&ui, true, true, true);

    // Fixed offsets have a direct row below named UTC.
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    assert(ui.zone_region == RECEIVER_UI_ZONE_FIXED && receiver_ui_zone_group(ui.zone_region).fixed);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_OFFSET && ui.zone_offset_minutes == 0);
    for(int i = 0; i < 5; ++i)
        no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));
    for(int i = 0; i < 45; ++i)
        no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot));
    assert(ui.zone_offset_minutes == 345);
    struct receiver_ui_event event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == receiver_zone_fixed(345));
    assert(!strcmp(receiver_zone_name(event.slot), "UTC+05:45"));
    assert(ui.connection_view == UI_CONNECTION_OVERVIEW);

    // The editor opens on a remote fixed offset and clamps at both bounds.
    snapshot.timezone = (unsigned)receiver_zone_fixed(-210);
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    assert(ui.zone_region == RECEIVER_UI_ZONE_FIXED);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.zone_offset_minutes == -210);
    for(int i = 0; i < 10; ++i)
        no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_LEFT, false, false, &snapshot));
    assert(ui.zone_offset_minutes == RECEIVER_ZONE_MIN_OFFSET);
    no_action(connection_tap(&ui, UI_A, false, true, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_OFFSET);
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.connection_view == UI_CONNECTION_REGIONS && ui.zone_region == RECEIVER_UI_ZONE_FIXED);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.zone_offset_minutes == -210);
    for(int i = 0; i < 30; ++i)
        no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot));
    assert(ui.zone_offset_minutes == RECEIVER_ZONE_MAX_OFFSET);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == receiver_zone_fixed(RECEIVER_ZONE_MAX_OFFSET));

    // A fixed zero offset remains selectable separately from named UTC.
    snapshot.timezone = 0;
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == receiver_zone_fixed(0));
    assert(!strcmp(receiver_zone_name(event.slot), "UTC+00:00"));
}

static struct receiver_ui_event vmu_tap(struct receiver_ui *ui, unsigned buttons,
    bool busy, const struct receiver_ui_snapshot *snapshot) {
    no_action(receiver_ui_update(ui, 0, ++time_ms, false, busy, false, snapshot));
    return receiver_ui_update(ui, buttons, ++time_ms, false, busy, false, snapshot);
}

static struct receiver_ui_slot ready_slot(unsigned generation) {
    return (struct receiver_ui_slot){.scanned = true, .info = {
        .presence = TARGET_READY, .generation = generation, .readable = true,
        .total_blocks = 200, .free_blocks = 100, .capacity_known = true,
    }};
}

static void check_vmu_manager(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    snapshot.slots[0][0] = ready_slot(12);
    snapshot.slots[1][1] = ready_slot(42);
    snapshot.slots[3][0] = ready_slot(19);
    receiver_ui_init(&ui, false, false, false);
    assert(ui.vmu_view == UI_VMU_GRID);

    no_action(vmu_tap(&ui, UI_RIGHT, false, &snapshot));
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID && ui.vmu_selected == 1);
    no_action(vmu_tap(&ui, UI_LEFT, false, &snapshot));
    no_action(vmu_tap(&ui, UI_A, true, &snapshot));
    struct receiver_ui_event event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_OPEN && event.slot == 0 &&
           event.source_generation == 12 && ui.vmu_pending == UI_ACTION_VMU_OPEN);
    no_action(vmu_tap(&ui, UI_NEXT_TAB, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    assert(ui.tab == UI_TAB_VMUS && ui.vmu_selected == 0);

    struct target_catalog catalog = {.generation = 12, .total_blocks = 200,
                                      .free_blocks = 100, .count = 10};
    for(size_t i = 0; i < catalog.count; ++i) {
        catalog.files[i].directory_index = (unsigned)i + 5;
        catalog.files[i].type = TARGET_DATA_FILE;
        catalog.files[i].blocks = (unsigned)i + 1;
    }
    receiver_ui_vmu_complete(&ui, event.action, true, &catalog, NULL, NULL);
    assert(ui.vmu_view == UI_VMU_FILES && ui.vmu_pending == UI_ACTION_NONE &&
           ui.vmu_catalog.count == 10);
    // A direction held during local I/O cannot navigate when it finishes.
    time_ms += 1000;
    no_action(receiver_ui_update(&ui, UI_DOWN, time_ms, false, false, false, &snapshot));
    assert(ui.vmu_file_selected == 0);

    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_marked[0] && ui.vmu_marked_count == 1);
    no_action(vmu_tap(&ui, UI_UP, false, &snapshot));
    assert(ui.vmu_file_selected == 9 && ui.vmu_scroll == 3);
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_marked_count == 1 && !ui.vmu_marked[9]);
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_ACTIONS && ui.vmu_menu_selected == 0);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DESTINATION && ui.vmu_operation == TARGET_COPY &&
           ui.vmu_destination == 3 && ui.vmu_action_count == 2 && ui.vmu_action_blocks == 11);

    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_CONFIRM && !ui.vmu_replace);
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_replace);
    no_action(vmu_tap(&ui, UI_B, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DESTINATION && !ui.vmu_replace);
    no_action(vmu_tap(&ui, UI_UP, false, &snapshot));
    no_action(vmu_tap(&ui, UI_LEFT, false, &snapshot));
    assert(ui.vmu_destination == 0);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DESTINATION);
    no_action(vmu_tap(&ui, UI_UP, false, &snapshot));
    assert(ui.vmu_destination == 6);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    no_action(vmu_tap(&ui, UI_A, true, &snapshot));
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_MANAGE && event.operation == TARGET_COPY &&
           event.replace && event.source_generation == 12 && event.destination_generation == 19 &&
           event.slot == 0 && event.destination == 6);
    struct target_file files[TARGET_MAX_FILES];
    assert(receiver_ui_vmu_files(&ui, files) == 2 && files[0].directory_index == 5 &&
           files[1].directory_index == 14);
    receiver_ui_vmu_complete(&ui, event.action, false, &catalog, NULL, "One of two files copied.");
    assert(ui.vmu_view == UI_VMU_FILES && ui.vmu_marked_count == 2 && ui.vmu_marked[0] &&
           ui.vmu_marked[9] && !strcmp(ui.vmu_notice, "One of two files copied."));

    // The detail page acts on its file, even with other files marked.
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_marked_count == 1 && ui.vmu_marked[9]);
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_DETAILS && event.file_index == 0);
    struct target_file_details details = {
        .short_description = "Save", .has_header = true, .has_icon = true, .icon_count = 1,
    };
    receiver_ui_vmu_complete(&ui, event.action, true, NULL, &details, NULL);
    assert(ui.vmu_view == UI_VMU_DETAILS && ui.vmu_details_available &&
           ui.vmu_menu_selected == 0 && ui.vmu_details.has_icon);
    no_action(vmu_tap(&ui, UI_UP, false, &snapshot));
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_CONFIRM && ui.vmu_operation == TARGET_DELETE &&
           ui.vmu_action_count == 1);
    no_action(vmu_tap(&ui, UI_B, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DETAILS);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_MANAGE && event.operation == TARGET_DELETE && !event.replace);
    assert(receiver_ui_vmu_files(&ui, files) == 1 && files[0].directory_index == 5);
    --catalog.count;
    ++catalog.generation;
    snapshot.slots[0][0].info.generation = catalog.generation;
    snapshot.slots[0][0].scanned = false; // The new generation's capacity scan is pending.
    receiver_ui_vmu_complete(&ui, event.action, true, &catalog, NULL, "File deleted.");
    no_action(vmu_tap(&ui, 0, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_FILES && ui.vmu_catalog.generation == 13 &&
           !ui.vmu_marked_count && !ui.vmu_marked[9]);
    snapshot.slots[0][0].scanned = true;

    // The card-wide action is available without manually marking every file.
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_ACTIONS && ui.vmu_menu_selected == 3);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_all && ui.vmu_action_count == 9 && ui.vmu_action_blocks == 45);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_MANAGE && event.operation == TARGET_COPY && !event.replace);
    assert(receiver_ui_vmu_files(&ui, files) == 9);
    receiver_ui_vmu_complete(&ui, event.action, true, &catalog, NULL, "Backup complete.");

    // Never authorize a move into a destination which changed after selection.
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DESTINATION && ui.vmu_operation == TARGET_MOVE);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_CONFIRM && ui.vmu_destination == 3);
    ++snapshot.slots[1][1].info.generation;
    snapshot.slots[1][1].scanned = false;
    no_action(receiver_ui_update(&ui, 0, ++time_ms, false, false, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DESTINATION && !ui.vmu_replace);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DESTINATION);
    snapshot.slots[1][1].scanned = true;
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_CONFIRM);
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_MANAGE && event.operation == TARGET_MOVE &&
           event.destination_generation == 43);
    receiver_ui_vmu_complete(&ui, event.action, true, &catalog, NULL, "File moved.");

    // Changing the source also invalidates the cached file selection immediately.
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    ++snapshot.slots[0][0].info.generation;
    snapshot.slots[0][0].scanned = false;
    no_action(receiver_ui_update(&ui, 0, ++time_ms, false, false, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID && ui.vmu_catalog.count == 0 && !ui.vmu_marked_count);
    snapshot.slots[0][0].scanned = true;
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_OPEN && event.source_generation == 14);
    catalog.generation = 14;
    catalog.count = 0;
    receiver_ui_vmu_complete(&ui, event.action, true, &catalog, NULL, NULL);
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_FILES && !ui.vmu_marked_count);
    no_action(vmu_tap(&ui, UI_B, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID);
}


static void check_vmu_header(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    snapshot.slots[0][0] = ready_slot(12);
    receiver_ui_init(&ui, false, false, false);

    const struct target_catalog catalog = {.generation = 12, .count = 2};
    struct receiver_ui_event event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_OPEN);
    receiver_ui_vmu_complete(&ui, event.action, true, &catalog, NULL, NULL);

    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_DETAILS && event.file_index == 0);
    struct target_file_details details = {
        .has_header = true, .has_icon = true, .icon_count = 3, .icon_anim_speed = 2,
    };
    receiver_ui_vmu_complete(&ui, event.action, true, NULL, &details, NULL);
    assert(ui.vmu_view == UI_VMU_DETAILS && ui.vmu_icon_frame == 0 &&
           receiver_ui_icon_animating(&ui));

    // A delay of two ticks means two thirtieths of a second per frame.
    uint64_t start = ++time_ms;
    no_action(receiver_ui_update(&ui, 0, start, false, false, false, &snapshot));
    assert(ui.vmu_icon_frame == 0);
    const unsigned offsets[] = {66, 67, 133, 134, 200, 334};
    const unsigned frames[] = {0, 1, 1, 2, 0, 2};
    for(size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        time_ms = start + offsets[i];
        no_action(receiver_ui_update(&ui, 0, time_ms, false, false, false, &snapshot));
        assert(ui.vmu_icon_frame == frames[i]);
    }

    // The header view never invokes actions and preserves the selected action.
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    assert(ui.vmu_menu_selected == 1);
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_HEADER && receiver_ui_icon_animating(&ui));
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_HEADER && ui.vmu_menu_selected == 1);
    no_action(vmu_tap(&ui, UI_START, false, &snapshot));
    assert(ui.tab == UI_TAB_CONNECTION && !receiver_ui_icon_animating(&ui));
    no_action(vmu_tap(&ui, UI_START, false, &snapshot));
    assert(ui.tab == UI_TAB_VMUS && ui.vmu_view == UI_VMU_HEADER);
    no_action(vmu_tap(&ui, UI_B, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DETAILS && ui.vmu_menu_selected == 1);
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DETAILS && ui.vmu_menu_selected == 1);

    // A new file resets the animation. A file lacking a standard VMS header
    // still permits file actions but has no header page.
    no_action(vmu_tap(&ui, UI_B, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_DETAILS && event.file_index == 1);
    memset(&details, 0, sizeof(details));
    receiver_ui_vmu_complete(&ui, event.action, true, NULL, &details, NULL);
    assert(ui.vmu_icon_frame == 0 && !receiver_ui_icon_animating(&ui));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_DETAILS && ui.vmu_menu_selected == 0);
    no_action(vmu_tap(&ui, UI_B, false, &snapshot));

    event = vmu_tap(&ui, UI_A, false, &snapshot);
    details = (struct target_file_details){.has_header = true, .has_icon = true, .icon_count = 2};
    receiver_ui_vmu_complete(&ui, event.action, true, NULL, &details, NULL);
    assert(ui.vmu_icon_frame == 0 && !receiver_ui_icon_animating(&ui));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_HEADER);

    // A changed source card closes both details views before any input acts
    // on information from its previous directory.
    ++snapshot.slots[0][0].info.generation;
    no_action(receiver_ui_update(&ui, 0, ++time_ms, false, false, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID && !ui.vmu_details_available &&
           ui.vmu_icon_frame == 0 && !receiver_ui_icon_animating(&ui));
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
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false, NULL));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false, NULL));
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
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 349, false, false, false, NULL));
    assert(ui.selected == 16);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 350, false, false, false, NULL));
    assert(ui.selected == 17);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 439, false, false, false, NULL));
    assert(ui.selected == 17);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 440, false, false, false, NULL));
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
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, false, false, NULL));
    event = tap(&ui, UI_A, true, false);
    assert(event.action == UI_ACTION_DIAL);
    no_action(tap(&ui, UI_B, true, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(tap(&ui, UI_A, true, true));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, true, false, false, NULL));
    no_action(tap(&ui, UI_A, false, false));
    no_action(tap(&ui, UI_PREV_TAB, false, true));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_PREV_TAB, false, true));
    assert(ui.tab == UI_TAB_GAMES);
    no_action(tap(&ui, UI_X, false, false));
    assert(ui.visible_count == 8);
    no_action(tap(&ui, UI_A, false, true));
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false, NULL));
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
    check_timezone_picker();
    check_fixed_offset_picker();
    check_vmu_manager();
    check_vmu_header();

    game_count = 0;
    receiver_ui_init(&ui, true, true, false);
    no_action(tap(&ui, UI_UP, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.tab == UI_TAB_GAMES && !ui.visible_count && !ui.selected && !ui.scroll);
    puts("receiver UI navigation passed");
}
