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
    for(size_t i = 0; i < UI_FILTER_COLLECTION; ++i)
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

static void goto_system_row(struct receiver_ui *ui, enum receiver_ui_system_item target,
                            const struct receiver_ui_snapshot *snapshot) {
    assert(ui->tab == UI_TAB_SYSTEM && ui->system_view == UI_SYSTEM_OVERVIEW);
    while(ui->system_selected != (size_t)target)
        no_action(connection_tap(ui, UI_DOWN, false, false, snapshot));
}

static void check_timezone_picker(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    size_t new_york, london;
    assert(receiver_zone_find("America/New_York", &new_york));
    assert(receiver_zone_find("Europe/London", &london));
    assert(receiver_ui_zone_group_count() > 1);
    receiver_ui_init(&ui, true, true, true);

    // Dialing DreamPi stays on Connection; clock settings moved to System.
    struct receiver_ui_event event = connection_tap(&ui, UI_A, true, false, &snapshot);
    assert(event.action == UI_ACTION_DIAL);
    no_action(connection_tap(&ui, UI_NEXT_TAB, true, false, &snapshot));
    assert(ui.tab == UI_TAB_SYSTEM && ui.system_view == UI_SYSTEM_OVERVIEW);

    goto_system_row(&ui, UI_SYSTEM_CHECKPOINT, &snapshot);
    snapshot.checkpoint = true;
    no_action(connection_tap(&ui, UI_A, true, true, &snapshot));
    event = connection_tap(&ui, UI_A, true, false, &snapshot);
    assert(event.action == UI_ACTION_CHECKPOINT && event.slot == 0);
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);
    snapshot.checkpoint = false;
    event = connection_tap(&ui, UI_A, true, false, &snapshot);
    assert(event.action == UI_ACTION_CHECKPOINT && event.slot == 1);
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    goto_system_row(&ui, UI_SYSTEM_TIMEZONE, &snapshot);
    no_action(connection_tap(&ui, UI_A, true, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_ZONE_REGIONS && ui.zone_region == 0);
    event = connection_tap(&ui, UI_A, true, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == 0);
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    // Remote zone settings are reflected when the picker opens.
    snapshot.timezone = (unsigned)new_york;
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    struct receiver_ui_zone_group group = receiver_ui_zone_group(ui.zone_region);
    assert(new_york >= group.first && new_york - group.first < group.count);
    assert(ui.zone_region - ui.zone_region_scroll < RECEIVER_UI_ZONE_ROWS);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_ZONE_CITIES && ui.zone_selected == new_york - group.first);
    assert(ui.zone_selected - ui.zone_scroll < RECEIVER_UI_ZONE_ROWS);
    no_action(connection_tap(&ui, UI_A, true, true, &snapshot));
    assert(ui.system_view == UI_SYSTEM_ZONE_CITIES);

    // The city list pages, wraps, and preserves the region on B.
    size_t selected = ui.zone_selected;
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot));
    size_t next = selected + RECEIVER_UI_ZONE_ROWS;
    if(next >= group.count)
        next = group.count - 1;
    assert(ui.zone_selected == next && next - ui.zone_scroll < RECEIVER_UI_ZONE_ROWS);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == group.first + next);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    size_t region = ui.zone_region;
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.zone_region == region && ui.system_view == UI_SYSTEM_ZONE_REGIONS);
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    snapshot.timezone = (unsigned)london;
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    group = receiver_ui_zone_group(ui.zone_region);
    assert(london >= group.first && london - group.first < group.count);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.zone_selected == london - group.first);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_CONNECTION && ui.system_view == UI_SYSTEM_OVERVIEW);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_GAMES);
    no_action(connection_tap(&ui, UI_X, false, false, &snapshot));
    assert(ui.filter == UI_FILTER_FAVORITES);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_SYSTEM && ui.system_view == UI_SYSTEM_OVERVIEW);
}

static void check_fixed_offset_picker(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    receiver_ui_init(&ui, true, true, true);
    no_action(connection_tap(&ui, UI_NEXT_TAB, false, false, &snapshot));
    goto_system_row(&ui, UI_SYSTEM_TIMEZONE, &snapshot);

    // Fixed offsets have a direct row below named UTC.
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    assert(ui.zone_region == RECEIVER_UI_ZONE_FIXED && receiver_ui_zone_group(ui.zone_region).fixed);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_ZONE_OFFSET && ui.zone_offset_minutes == 0);
    for(int i = 0; i < 5; ++i)
        no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));
    for(int i = 0; i < 45; ++i)
        no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot));
    assert(ui.zone_offset_minutes == 345);
    struct receiver_ui_event event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == receiver_zone_fixed(345));
    assert(!strcmp(receiver_zone_name(event.slot), "UTC+05:45"));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    // The editor opens on a remote fixed offset and clamps at both bounds.
    snapshot.timezone = (unsigned)receiver_zone_fixed(-210);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.zone_region == RECEIVER_UI_ZONE_FIXED);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.zone_offset_minutes == -210);
    for(int i = 0; i < 10; ++i)
        no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_LEFT, false, false, &snapshot));
    assert(ui.zone_offset_minutes == RECEIVER_ZONE_MIN_OFFSET);
    no_action(connection_tap(&ui, UI_A, false, true, &snapshot));
    assert(ui.system_view == UI_SYSTEM_ZONE_OFFSET);
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_ZONE_REGIONS && ui.zone_region == RECEIVER_UI_ZONE_FIXED);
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
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_TIMEZONE && event.slot == receiver_zone_fixed(0));
    assert(!strcmp(receiver_zone_name(event.slot), "UTC+00:00"));
}

static void check_system_tab(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    snapshot.ntp_enabled = true;
    snapshot.local_time = (struct receiver_clock_time){2024, 2, 29, 23, 59, true};
    snapshot.system_settings_available = true;
    snapshot.system_settings = (struct receiver_system_settings){
        .language = RECEIVER_LANG_ENGLISH, .stereo = true, .autostart = true,
    };
    receiver_ui_init(&ui, true, true, false);
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_SYSTEM && ui.system_view == UI_SYSTEM_OVERVIEW && ui.system_selected == 0);

    // Console name editing via on-screen keyboard and physical keyboard.
    snprintf(snapshot.console_name, sizeof(snapshot.console_name), "DC");
    snprintf(snapshot.hostname, sizeof(snapshot.hostname), "dc-01");
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_TEXT_EDIT && !ui.text_edit_hostname);
    assert(!strcmp(ui.text_edit, "DC") && ui.text_edit_cursor == 2);
    // Start does not switch tabs while editing text; B cancels.
    no_action(connection_tap(&ui, UI_PREV_TAB, false, false, &snapshot));
    assert(ui.tab == UI_TAB_SYSTEM && ui.system_view == UI_SYSTEM_TEXT_EDIT && ui.text_edit_cursor == 1);
    no_action(connection_tap(&ui, UI_NEXT_TAB, false, false, &snapshot));
    assert(ui.text_edit_cursor == 2);
    no_action(connection_tap(&ui, UI_Y, false, false, &snapshot)); // Space
    assert(!strcmp(ui.text_edit, "DC "));
    no_action(receiver_ui_key_event(&ui, UI_KEY_CHAR, '2', false));
    assert(!strcmp(ui.text_edit, "DC 2"));
    no_action(receiver_ui_key_event(&ui, UI_KEY_LEFT, 0, false));
    no_action(receiver_ui_key_event(&ui, UI_KEY_CHAR, '#', false));
    assert(!strcmp(ui.text_edit, "DC #2"));
    no_action(receiver_ui_key_event(&ui, UI_KEY_BACKSPACE, 0, false));
    assert(!strcmp(ui.text_edit, "DC 2"));
    struct receiver_ui_event event = receiver_ui_key_event(&ui, UI_KEY_ENTER, 0, false);
    assert(event.action == UI_ACTION_CONSOLE_NAME && !strcmp(event.text, "DC 2"));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    // Hostname editing rejects leading '-' and blocks spaces.
    goto_system_row(&ui, UI_SYSTEM_HOSTNAME, &snapshot);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_TEXT_EDIT && ui.text_edit_hostname);
    no_action(receiver_ui_key_event(&ui, UI_KEY_CLEAR, 0, false));
    no_action(receiver_ui_key_event(&ui, UI_KEY_CHAR, ' ', false)); // ignored for hostname
    assert(ui.text_edit_len == 0);
    no_action(receiver_ui_key_event(&ui, UI_KEY_CHAR, '-', false));
    no_action(receiver_ui_key_event(&ui, UI_KEY_CHAR, 'a', false));
    no_action(receiver_ui_key_event(&ui, UI_KEY_ENTER, 0, false)); // blocked by validation
    assert(ui.system_view == UI_SYSTEM_TEXT_EDIT && ui.text_edit_error[0] != '\0');
    no_action(receiver_ui_key_event(&ui, UI_KEY_HOME, 0, false));
    no_action(receiver_ui_key_event(&ui, UI_KEY_DELETE, 0, false));
    assert(!strcmp(ui.text_edit, "a"));
    event = connection_tap(&ui, UI_START, false, false, &snapshot);
    assert(event.action == UI_ACTION_HOSTNAME && !strcmp(event.text, "a"));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    // Clock sync mode toggle (NTP <-> Manual).
    goto_system_row(&ui, UI_SYSTEM_CLOCK_MODE, &snapshot);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_CLOCK_NTP && event.slot == 0);
    snapshot.ntp_enabled = false;
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_CLOCK_NTP && event.slot == 1);

    // Manual date & time editor: leap-year clamping, wrapping, cancel, and apply.
    goto_system_row(&ui, UI_SYSTEM_DATE_TIME, &snapshot);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_CLOCK_EDIT && ui.clock_field == 0);
    assert(ui.clock_edit.year == 2024 && ui.clock_edit.month == 2 && ui.clock_edit.day == 29);
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));
    assert(ui.clock_edit.year == 2025 && ui.clock_edit.month == 2 && ui.clock_edit.day == 28);
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot)); /* month */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* March */
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot)); /* day */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* 29 */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* 30 */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* 31 */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* wraps to 1 */
    assert(ui.clock_edit.day == 1);
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot)); /* hour (23) */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* wraps to 0 */
    assert(ui.clock_edit.hour == 0);
    no_action(connection_tap(&ui, UI_RIGHT, false, false, &snapshot)); /* minute (59) */
    no_action(connection_tap(&ui, UI_UP, false, false, &snapshot));    /* wraps to 0 */
    assert(ui.clock_edit.minute == 0);
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.clock_edit.year == 2024 && ui.clock_edit.day == 29);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_CLOCK_SET && ui.system_view == UI_SYSTEM_OVERVIEW);
    assert(event.clock_time.year == 2024 && event.clock_time.month == 2 &&
           event.clock_time.day == 29 && event.clock_time.hour == 23 && event.clock_time.minute == 59);

    // Language picker, Audio toggle, Auto start toggle.
    goto_system_row(&ui, UI_SYSTEM_LANGUAGE_ITEM, &snapshot);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_LANGUAGE && ui.language_selected == RECEIVER_LANG_ENGLISH);
    no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    no_action(connection_tap(&ui, UI_DOWN, false, false, &snapshot));
    assert(ui.language_selected == RECEIVER_LANG_FRENCH);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_SYSTEM_LANGUAGE && event.slot == RECEIVER_LANG_FRENCH);
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    goto_system_row(&ui, UI_SYSTEM_AUDIO, &snapshot);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_SYSTEM_AUDIO && event.slot == 0);
    goto_system_row(&ui, UI_SYSTEM_AUTOSTART, &snapshot);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_SYSTEM_AUTOSTART && event.slot == 0);

    // Force VGA toggle, Fast Boot toggle, and Default games view cycling.
    goto_system_row(&ui, UI_SYSTEM_FORCE_VGA, &snapshot);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_FORCE_VGA && event.slot == 1);
    snapshot.force_vga = true;
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_FORCE_VGA && event.slot == 0);

    goto_system_row(&ui, UI_SYSTEM_FAST_BOOT, &snapshot);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_FAST_BOOT && event.slot == 1);
    snapshot.fast_boot = true;
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_FAST_BOOT && event.slot == 0);

    goto_system_row(&ui, UI_SYSTEM_GAMES_VIEW, &snapshot);
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_GAMES_LAYOUT && event.slot == RECEIVER_GAMES_LAYOUT_GRID &&
           ui.games_layout == RECEIVER_GAMES_LAYOUT_GRID);
    snapshot.default_games_layout = RECEIVER_GAMES_LAYOUT_GRID;
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_GAMES_LAYOUT && event.slot == RECEIVER_GAMES_LAYOUT_COMPACT &&
           ui.games_layout == RECEIVER_GAMES_LAYOUT_COMPACT);

    // Unavailable BIOS settings block language/audio/autostart actions cleanly.
    snapshot.system_settings_available = false;
    goto_system_row(&ui, UI_SYSTEM_AUTOSTART, &snapshot);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    goto_system_row(&ui, UI_SYSTEM_LANGUAGE_ITEM, &snapshot);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);

    // Exit to BIOS requires confirmation and respects busy state.
    goto_system_row(&ui, UI_SYSTEM_EXIT_BIOS, &snapshot);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_BIOS_CONFIRM);
    no_action(connection_tap(&ui, UI_A, false, true, &snapshot));
    assert(ui.system_view == UI_SYSTEM_BIOS_CONFIRM);
    no_action(connection_tap(&ui, UI_B, false, false, &snapshot));
    assert(ui.system_view == UI_SYSTEM_OVERVIEW);
    no_action(connection_tap(&ui, UI_A, false, false, &snapshot));
    event = connection_tap(&ui, UI_A, false, false, &snapshot);
    assert(event.action == UI_ACTION_EXIT_BIOS && ui.system_view == UI_SYSTEM_OVERVIEW);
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
    assert(ui.vmu_file_selected == 9 && ui.vmu_scroll == 10 - RECEIVER_UI_VMU_ROWS);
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
    assert(ui.tab == UI_TAB_SYSTEM && !receiver_ui_icon_animating(&ui));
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

static void check_vmu_format(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    snapshot.slots[0][0] = (struct receiver_ui_slot){
        .scanned = true,
        .info = {.presence = TARGET_READY, .generation = 7, .readable = false},
    };
    receiver_ui_init(&ui, false, false, false);

    // Unreadable present VMU prompts to format on A and opens format confirm on X.
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID && strstr(ui.vmu_notice, "Press X to format"));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_FORMAT_CONFIRM && ui.vmu_format_generation == 7);

    // A hot-swap closes the format confirmation before formatting can run.
    snapshot.slots[0][0].info.generation = 8;
    no_action(vmu_tap(&ui, UI_A, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID);

    // Confirming format emits UI_ACTION_VMU_FORMAT and completion returns to grid.
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_FORMAT_CONFIRM && ui.vmu_format_generation == 8);
    struct receiver_ui_event event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_FORMAT && event.slot == 0 &&
           event.source_generation == 8 && ui.vmu_pending == UI_ACTION_VMU_FORMAT);
    receiver_ui_vmu_complete(&ui, UI_ACTION_VMU_FORMAT, true, NULL, NULL, "A1: formatted VMU (200 blocks free).");
    assert(ui.vmu_pending == UI_ACTION_NONE && ui.vmu_view == UI_VMU_GRID);
    assert(strstr(ui.vmu_notice, "formatted VMU"));

    // Empty slot cannot open format confirmation.
    no_action(vmu_tap(&ui, UI_RIGHT, false, &snapshot));
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID);
}

static void check_vmu_customize_and_grid_animation(void) {
    struct receiver_ui ui;
    struct receiver_ui_snapshot snapshot = {0};
    receiver_ui_init(&ui, false, false, false);

    assert(!strcmp(receiver_ui_vmu_icon_name(0), "VMU"));
    assert(!strcmp(receiver_ui_vmu_icon_name(123), "Embroidery"));
    assert(receiver_ui_vmu_preset_count() >= 10);

    /* Unreadable / empty slots refuse customization with a notice. */
    snapshot.slots[0][0] = (struct receiver_ui_slot){
        .scanned = true,
        .info = {.presence = TARGET_READY, .readable = false, .generation = 3},
    };
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID && strstr(ui.vmu_notice, "unreadable"));

    /* Readable slot with ICONDATA_VMS and animated 2-frame game icon. */
    snapshot.slots[0][0] = (struct receiver_ui_slot){
        .scanned = true,
        .info = {
            .presence = TARGET_READY, .readable = true, .generation = 5,
            .appearance = {.use_custom_color = false, .icon_shape = 2},
            .has_icondata = true,
            .game_icon_count = 2, .game_icon_anim_speed = 6,
        },
    };
    /* Grid game icon animation ticks on UI_VMU_GRID. */
    no_action(receiver_ui_update(&ui, 0, 1000, false, false, false, &snapshot));
    assert(receiver_ui_icon_animating(&ui) && ui.vmu_grid_frames[0] == 0);
    no_action(receiver_ui_update(&ui, 0, 1200, false, false, false, &snapshot));
    assert(ui.vmu_grid_frames[0] == 1);
    no_action(receiver_ui_update(&ui, 0, 1400, false, false, false, &snapshot));
    assert(ui.vmu_grid_frames[0] == 0);
    time_ms = 1400;

    /* Open Customize with Y. */
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_CUSTOMIZE && ui.vmu_customize_row == 0);
    assert(ui.vmu_customize_appearance.icon_shape == 2 && ui.vmu_customize_has_icondata);

    /* Shape adjustment: Right +1, Y +10, X -10, wrap below 0. */
    no_action(vmu_tap(&ui, UI_RIGHT, false, &snapshot));
    assert(ui.vmu_customize_appearance.icon_shape == 3);
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    assert(ui.vmu_customize_appearance.icon_shape == 13);
    no_action(vmu_tap(&ui, UI_X, false, &snapshot));
    assert(ui.vmu_customize_appearance.icon_shape == 3);

    /* Color preset row (row 1) -> Right selects preset 1 (Dreamcast Blue). */
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    assert(ui.vmu_customize_row == 1);
    no_action(vmu_tap(&ui, UI_RIGHT, false, &snapshot));
    assert(ui.vmu_customize_appearance.use_custom_color &&
           receiver_ui_vmu_preset_match(&ui.vmu_customize_appearance) == 1);

    /* Red channel row (row 2) -> Right increases by 15 -> now Custom (-1). */
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    assert(ui.vmu_customize_row == 2);
    uint8_t before_red = ui.vmu_customize_appearance.red;
    no_action(vmu_tap(&ui, UI_RIGHT, false, &snapshot));
    assert(ui.vmu_customize_appearance.red == before_red + 15);
    assert(receiver_ui_vmu_preset_match(&ui.vmu_customize_appearance) == -1);

    /* Move to row 6 (Custom icon) and toggle Remove ICONDATA_VMS. */
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    no_action(vmu_tap(&ui, UI_DOWN, false, &snapshot));
    assert(ui.vmu_customize_row == 6 && !ui.vmu_customize_clear_icondata);
    no_action(vmu_tap(&ui, UI_RIGHT, false, &snapshot));
    assert(ui.vmu_customize_clear_icondata);

    /* Apply emits UI_ACTION_VMU_APPEARANCE with updated appearance and clear_icondata. */
    struct receiver_ui_event event = vmu_tap(&ui, UI_A, false, &snapshot);
    assert(event.action == UI_ACTION_VMU_APPEARANCE && event.slot == 0 &&
           event.source_generation == 5 && event.clear_icondata &&
           event.appearance.icon_shape == 3 && event.appearance.use_custom_color &&
           event.appearance.red == before_red + 15);
    receiver_ui_vmu_complete(&ui, UI_ACTION_VMU_APPEARANCE, true, NULL, NULL, "Saved");
    assert(ui.vmu_view == UI_VMU_GRID && ui.vmu_pending == UI_ACTION_NONE);

    /* Hot-swap during customize cancels back to the grid without applying. */
    no_action(vmu_tap(&ui, UI_Y, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_CUSTOMIZE);
    no_action(receiver_ui_update(&ui, 0, ++time_ms, false, false, false, &snapshot));
    snapshot.slots[0][0].info.generation = 6;
    no_action(receiver_ui_update(&ui, UI_A, ++time_ms, false, false, false, &snapshot));
    assert(ui.vmu_view == UI_VMU_GRID && strstr(ui.vmu_notice, "changed"));
}

static void check_multidisc_picker(void) {
    static struct gdemu_disc shenmue_discs[3] = {
        {.slot = 3, .disc = 1, .label = "Disc 1"},
        {.slot = 4, .disc = 2, .label = "Disc 2"},
        {.slot = 5, .disc = 3, .label = "Disc 3"},
    };
    struct gdemu_game saved = games[1];
    games[1].slot = 3;
    games[1].discs = shenmue_discs;
    games[1].disc_count = 3;

    struct receiver_ui ui;
    receiver_ui_init(&ui, true, true, false);
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 1);
    size_t sel = 0;
    assert(receiver_ui_selected_game(&ui, &sel) && sel == 1);

    // Pressing A on a multi-disc game opens the disc picker instead of launching immediately.
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_DISC_PICKER && ui.disc_selected == 0);

    // Navigate to Disc 3 and cancel with B.
    no_action(tap(&ui, UI_DOWN, false, false));
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.disc_selected == 2);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.selected == 1);

    // Re-open disc picker, choose Disc 2, and launch slot 4.
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_DISC_PICKER && ui.disc_selected == 0);
    no_action(tap(&ui, UI_DOWN, false, false));
    struct receiver_ui_event ev = tap(&ui, UI_A, false, false);
    assert(ev.action == UI_ACTION_LAUNCH && ev.slot == 4);

    // Switching tabs closes the disc picker back to its parent view.
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS && ui.games_view == UI_GAMES_LIST);

    games[1] = saved;
}

static void check_games_sort_jump_and_views(void) {
    struct gdemu_game saved[23];
    size_t saved_count = game_count;
    memcpy(saved, games, sizeof(saved));
    memset(games, 0, sizeof(games));
    game_count = 6;

    /* Out-of-order titles, dates, regions, VGA flags, and WinCE. */
    games[0].slot = 2; snprintf(games[0].title, sizeof(games[0].title), "Sonic Adventure");
    snprintf(games[0].region, sizeof(games[0].region), "U");
    snprintf(games[0].release_date, sizeof(games[0].release_date), "1999-09-09");
    games[0].vga = GDEMU_VGA_YES;

    games[1].slot = 3; snprintf(games[1].title, sizeof(games[1].title), "Hydro Thunder");
    snprintf(games[1].region, sizeof(games[1].region), "U");
    snprintf(games[1].release_date, sizeof(games[1].release_date), "1999-08-19");
    games[1].vga = GDEMU_VGA_NO;

    games[2].slot = 4; snprintf(games[2].title, sizeof(games[2].title), "Bangai-O");
    snprintf(games[2].region, sizeof(games[2].region), "E");
    snprintf(games[2].release_date, sizeof(games[2].release_date), "2000-10-20");
    games[2].vga = GDEMU_VGA_NO;

    games[3].slot = 5; snprintf(games[3].title, sizeof(games[3].title), "Sega Rally 2");
    snprintf(games[3].region, sizeof(games[3].region), "J");
    snprintf(games[3].release_date, sizeof(games[3].release_date), "1999-01-28");
    games[3].vga = GDEMU_VGA_YES;
    games[3].wince = true;

    games[4].slot = 6; snprintf(games[4].title, sizeof(games[4].title), "18 Wheeler");
    snprintf(games[4].region, sizeof(games[4].region), "U");
    snprintf(games[4].release_date, sizeof(games[4].release_date), "2001-05-22");
    games[4].vga = GDEMU_VGA_YES;

    games[5].slot = 7; snprintf(games[5].title, sizeof(games[5].title), "Crazy Taxi");
    snprintf(games[5].region, sizeof(games[5].region), "JUE");
    games[5].vga = GDEMU_VGA_YES;

    struct receiver_ui ui;
    receiver_ui_init(&ui, true, true, false);
    assert(ui.game_sort == UI_SORT_SLOT && ui.visible_count == 6 && ui.visible[0] == 0);

    /* Open Start Options modal -> switch Sort to Title (A-Z), preserving Sonic Adventure. */
    no_action(tap(&ui, UI_START, false, false));
    assert(ui.games_view == UI_GAMES_OPTIONS && ui.games_options_row == 0);
    no_action(tap(&ui, UI_DOWN, false, false)); /* row 1: View */
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Cover Grid */
    assert(ui.games_layout == RECEIVER_GAMES_LAYOUT_GRID);
    no_action(tap(&ui, UI_DOWN, false, false)); /* row 2: Sort */
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Title (A-Z) */
    assert(ui.game_sort == UI_SORT_TITLE_ASC);
    /* Order: 18 Wheeler(4), Bangai-O(2), Crazy Taxi(5), Hydro Thunder(1), Sega Rally 2(3), Sonic Adventure(0) */
    assert(ui.visible[0] == 4 && ui.visible[1] == 2 && ui.visible[2] == 5 &&
           ui.visible[3] == 1 && ui.visible[4] == 3 && ui.visible[5] == 0);
    assert(ui.selected == 5); /* preserved Sonic Adventure */

    /* Quick jump to 'H' -> Hydro Thunder */
    no_action(tap(&ui, UI_UP, false, false)); /* row 1 */
    no_action(tap(&ui, UI_UP, false, false)); /* row 0: Quick jump */
    struct receiver_ui_jump_group groups[RECEIVER_UI_JUMP_MAX];
    size_t gn = receiver_ui_jump_groups(&ui, groups, RECEIVER_UI_JUMP_MAX);
    assert(gn == 5); /* #, B, C, H, S */
    assert(!strcmp(groups[0].label, "#") && !strcmp(groups[3].label, "H") && groups[3].first == 3);
    assert(ui.jump_selected == 4); /* S */
    no_action(tap(&ui, UI_LEFT, false, false)); /* H */
    no_action(tap(&ui, UI_A, false, false)); /* Jump & close options */
    assert(ui.games_view == UI_GAMES_LIST && ui.selected == 3 && ui.visible[ui.selected] == 1);

    /* 2D Grid navigation: from index 3 (row 0 col 3), Down moves to last available (index 5). */
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 5);
    no_action(tap(&ui, UI_LEFT, false, false));
    assert(ui.selected == 4);
    uint16_t grid_ids[RECEIVER_UI_GRID_VISIBLE];
    assert(receiver_ui_visible_grid_games(&ui, grid_ids) == 6);

    /* Keyboard quick jump directly on Games tab ('b' -> Bangai-O at index 1). */
    no_action(receiver_ui_key_event(&ui, UI_KEY_CHAR, 'b', false));
    assert(ui.selected == 1 && ui.visible[ui.selected] == 2);

    /* Non-VGA filter via Start Options -> Filter row, also verify Carousel & Large views. */
    no_action(tap(&ui, UI_START, false, false));
    no_action(tap(&ui, UI_DOWN, false, false)); /* 1: View */
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Compact */
    assert(ui.games_layout == RECEIVER_GAMES_LAYOUT_COMPACT);
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Carousel */
    assert(ui.games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL);
    no_action(tap(&ui, UI_B, false, false));
    /* Carousel navigation: Left/Right step 1 with wrap, Down jumps +5, visible covers = [cur, prev, next]. */
    assert(ui.selected == 1);
    assert(receiver_ui_visible_grid_games(&ui, grid_ids) == 3);
    assert(grid_ids[0] == ui.visible[1] && grid_ids[1] == ui.visible[0] && grid_ids[2] == ui.visible[2]);
    no_action(tap(&ui, UI_LEFT, false, false));
    assert(ui.selected == 0);
    no_action(tap(&ui, UI_LEFT, false, false));
    assert(ui.selected == 5);
    no_action(tap(&ui, UI_UP, false, false));
    assert(ui.selected == 0);
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 5);

    /* Large Covers (2-wide 256x256): Up/Down step by 2, scroll pair-aligned, 2 visible covers. */
    no_action(tap(&ui, UI_START, false, false));
    no_action(tap(&ui, UI_DOWN, false, false)); /* 1: View */
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Large Covers */
    assert(ui.games_layout == RECEIVER_GAMES_LAYOUT_LARGE && ui.scroll == 4);
    no_action(tap(&ui, UI_B, false, false));
    assert(receiver_ui_visible_grid_games(&ui, grid_ids) == 2);
    assert(grid_ids[0] == ui.visible[4] && grid_ids[1] == ui.visible[5]);
    no_action(tap(&ui, UI_UP, false, false));
    assert(ui.selected == 3 && ui.scroll == 2);
    no_action(tap(&ui, UI_LEFT, false, false));
    assert(ui.selected == 2 && ui.scroll == 2);

    no_action(tap(&ui, UI_START, false, false));
    no_action(tap(&ui, UI_DOWN, false, false)); /* 1: View */
    no_action(tap(&ui, UI_LEFT, false, false)); /* Carousel */
    no_action(tap(&ui, UI_LEFT, false, false)); /* Compact */
    assert(ui.games_layout == RECEIVER_GAMES_LAYOUT_COMPACT);
    no_action(tap(&ui, UI_DOWN, false, false)); /* 2: Sort */
    no_action(tap(&ui, UI_DOWN, false, false)); /* 3: Filter */
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Favorites */
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Non-VGA */
    assert(ui.filter == UI_FILTER_NON_VGA && ui.visible_count == 2);
    /* Non-VGA games sorted A-Z: Bangai-O (slot 4), Hydro Thunder (slot 3). */
    assert(ui.visible[0] == 2 && ui.visible[1] == 1);

    /* One-shot Force VGA (row 4) and Fast Boot (row 5) overrides propagate to UI_ACTION_LAUNCH. */
    no_action(tap(&ui, UI_DOWN, false, false)); /* 4: Force VGA */
    no_action(tap(&ui, UI_A, false, false)); /* Force On */
    assert(ui.launch_vga_override == GDEMU_FORCE_VGA_ON);
    no_action(tap(&ui, UI_DOWN, false, false)); /* 5: Fast Boot */
    no_action(tap(&ui, UI_LEFT, false, false)); /* Force Off */
    assert(ui.launch_fast_boot_override == GDEMU_FAST_BOOT_OFF);
    no_action(tap(&ui, UI_RIGHT, false, false)); /* Default */
    no_action(tap(&ui, UI_A, false, false)); /* Force On */
    assert(ui.launch_fast_boot_override == GDEMU_FAST_BOOT_ON);
    no_action(tap(&ui, UI_B, false, false)); /* Close options */
    struct receiver_ui_event ev = tap(&ui, UI_A, false, false);
    assert(ev.action == UI_ACTION_LAUNCH && ev.slot == 4 &&
           ev.vga_override == GDEMU_FORCE_VGA_ON &&
           ev.fast_boot_override == GDEMU_FAST_BOOT_ON);
    /* Navigating resets both one-shot overrides. */
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.launch_vga_override == GDEMU_FORCE_VGA_DEFAULT &&
           ui.launch_fast_boot_override == GDEMU_FAST_BOOT_DEFAULT);

    /* Metadata filter counts. */
    assert(receiver_ui_filter_game_count(UI_FILTER_NON_VGA) == 2);
    assert(receiver_ui_filter_game_count(UI_FILTER_VGA) == 4);
    assert(receiver_ui_filter_game_count(UI_FILTER_WINCE) == 1);
    assert(receiver_ui_filter_game_count(UI_FILTER_REGION_E) == 2); /* E + JUE */
    assert(receiver_ui_filter_game_count(UI_FILTER_REGION_J) == 2); /* J + JUE */

    /* Sort by Non-VGA first places both Non-VGA titles before VGA titles. */
    no_action(tap(&ui, UI_X, false, false)); /* Favorites */
    no_action(tap(&ui, UI_X, false, false)); /* All */
    no_action(tap(&ui, UI_START, false, false));
    no_action(tap(&ui, UI_DOWN, false, false)); /* 1 */
    no_action(tap(&ui, UI_DOWN, false, false)); /* 2: Sort */
    while(ui.game_sort != UI_SORT_NON_VGA)
        no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.visible_count == 6);
    assert(games[ui.visible[0]].vga == GDEMU_VGA_NO && games[ui.visible[1]].vga == GDEMU_VGA_NO);
    assert(games[ui.visible[2]].vga == GDEMU_VGA_YES);

    memcpy(games, saved, sizeof(saved));
    game_count = saved_count;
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
    assert(ui.selected == 22 && ui.scroll == 23 - RECEIVER_UI_GAME_ROWS);
    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 0 && ui.scroll == 0);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == RECEIVER_UI_GAME_ROWS && ui.scroll == 1);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 2 * RECEIVER_UI_GAME_ROWS &&
           ui.scroll == 2 * RECEIVER_UI_GAME_ROWS + 1 - RECEIVER_UI_GAME_ROWS);
    no_action(tap(&ui, UI_RIGHT, false, false));
    assert(ui.selected == 22 && ui.scroll == 23 - RECEIVER_UI_GAME_ROWS);
    no_action(tap(&ui, UI_LEFT, false, false));
    assert(ui.selected == 22 - RECEIVER_UI_GAME_ROWS &&
           ui.scroll == 22 - RECEIVER_UI_GAME_ROWS);

    no_action(tap(&ui, UI_DOWN, false, false));
    assert(ui.selected == 23 - RECEIVER_UI_GAME_ROWS);
    uint64_t start = time_ms;
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 349, false, false, false, NULL));
    assert(ui.selected == 23 - RECEIVER_UI_GAME_ROWS);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 350, false, false, false, NULL));
    assert(ui.selected == 24 - RECEIVER_UI_GAME_ROWS);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 439, false, false, false, NULL));
    assert(ui.selected == 24 - RECEIVER_UI_GAME_ROWS);
    no_action(receiver_ui_update(&ui, UI_DOWN, start + 440, false, false, false, NULL));
    assert(ui.selected == 25 - RECEIVER_UI_GAME_ROWS);
    time_ms = start + 440;
    no_action(tap(&ui, UI_UP, false, true));
    assert(ui.selected == 24 - RECEIVER_UI_GAME_ROWS);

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
    size_t last_filter = receiver_ui_filter_count() - 1;
    size_t expected_scroll = last_filter + 1 - RECEIVER_UI_FILTER_ROWS;
    assert(ui.filter_selected == last_filter && ui.filter_scroll == expected_scroll);
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == last_filter &&
           ui.visible_count == 1 && !ui.selected && !ui.scroll);
    assert(strcmp(receiver_ui_filter_name(ui.filter), "Last") == 0);
    event = tap(&ui, UI_A, false, false);
    assert(event.action == UI_ACTION_LAUNCH && event.slot == 24);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == last_filter &&
           ui.filter_scroll == expected_scroll);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_GAMES && ui.games_view == UI_GAMES_COLLECTIONS &&
           ui.filter_selected == last_filter && ui.filter_scroll == expected_scroll);
    no_action(tap(&ui, UI_UP, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTION && ui.filter == last_filter - 1 &&
           !ui.visible_count && !ui.selected && !ui.scroll);
    no_action(tap(&ui, UI_A, false, false));
    no_action(tap(&ui, UI_UP, false, false));
    assert(!ui.selected && !ui.scroll);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_COLLECTIONS && ui.filter_selected == last_filter - 1 &&
           ui.filter_scroll == expected_scroll);
    no_action(tap(&ui, UI_B, false, false));
    assert(ui.games_view == UI_GAMES_LIST && ui.filter == UI_FILTER_ALL && ui.visible_count == 23);

    no_action(tap(&ui, UI_NEXT_TAB | UI_A, true, false));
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
    assert(ui.tab == UI_TAB_SYSTEM);
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(tap(&ui, UI_PREV_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_CONNECTION);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_SYSTEM);
    no_action(tap(&ui, UI_NEXT_TAB, false, false));
    assert(ui.tab == UI_TAB_VMUS);
    receiver_ui_init(&ui, true, false, false);
    assert(ui.tab == UI_TAB_VMUS && ui.visible_count == 23);
    receiver_ui_init(&ui, true, true, true);
    assert(ui.tab == UI_TAB_CONNECTION);

    check_game_hierarchy();
    check_multidisc_picker();
    check_games_sort_jump_and_views();
    check_launch_modal();
    check_timezone_picker();
    check_fixed_offset_picker();
    check_system_tab();
    check_vmu_manager();
    check_vmu_header();
    check_vmu_format();
    check_vmu_customize_and_grid_animation();

    game_count = 0;
    receiver_ui_init(&ui, true, true, false);
    no_action(tap(&ui, UI_UP, false, false));
    no_action(tap(&ui, UI_A, false, false));
    assert(ui.tab == UI_TAB_GAMES && !ui.visible_count && !ui.selected && !ui.scroll);
    puts("receiver UI navigation passed");
}
