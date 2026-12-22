#include "receiver_ui.h"

#include <string.h>

enum {
    REPEAT_DELAY_MS = 350,
    REPEAT_INTERVAL_MS = 90,
};

const char *receiver_ui_filter_name(size_t filter) {
    if(filter == UI_FILTER_ALL)
        return "All games";
    if(filter == UI_FILTER_FAVORITES)
        return "Favorites";
    return gdemu_collection_name(filter - UI_FILTER_COLLECTION);
}

static bool game_matches(const struct gdemu_game *game, size_t filter) {
    if(filter == UI_FILTER_ALL)
        return true;
    if(filter == UI_FILTER_FAVORITES)
        return game->favorite;
    for(size_t i = 0; i < game->collection_count; ++i)
        if(game->collections[i] == filter - UI_FILTER_COLLECTION)
            return true;
    return false;
}

static void select_filter(struct receiver_ui *ui, size_t filter, bool from_collections) {
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    ui->filter = filter;
    ui->games_view = from_collections && filter != UI_FILTER_ALL ?
        UI_GAMES_COLLECTION : UI_GAMES_LIST;
    ui->selected = 0;
    ui->scroll = 0;
    ui->visible_count = 0;
    for(size_t i = 0; i < count; ++i)
        if(game_matches(&games[i], filter))
            ui->visible[ui->visible_count++] = (uint16_t)i;
}

static size_t scroll_to_selection(size_t scroll, size_t selected, size_t count,
                                  size_t rows) {
    if(selected < scroll)
        return selected;
    if(selected - scroll >= rows)
        return selected - rows + 1;
    size_t max_scroll = count > rows ? count - rows : 0;
    return scroll < max_scroll ? scroll : max_scroll;
}

static void open_collections(struct receiver_ui *ui) {
    ui->games_view = UI_GAMES_COLLECTIONS;
    ui->filter_selected = ui->filter;
    ui->filter_scroll = scroll_to_selection(ui->filter_scroll, ui->filter_selected,
        UI_FILTER_COLLECTION + gdemu_collection_count(), RECEIVER_UI_FILTER_ROWS);
}

static size_t navigate_list(size_t selected, size_t count, size_t rows,
                            unsigned direction) {
    if(!count)
        return 0;
    if(direction == UI_UP)
        return selected ? selected - 1 : count - 1;
    if(direction == UI_DOWN)
        return (selected + 1) % count;
    if(direction == UI_LEFT)
        return selected >= rows ? selected - rows : 0;
    if(direction == UI_RIGHT)
        return selected + rows < count ? selected + rows : count - 1;
    return selected;
}

static unsigned direction_button(unsigned buttons) {
    const unsigned directions[] = {UI_UP, UI_DOWN, UI_LEFT, UI_RIGHT};
    for(size_t i = 0; i < sizeof(directions) / sizeof(directions[0]); ++i)
        if(buttons & directions[i])
            return directions[i];
    return 0;
}

static unsigned navigation_direction(struct receiver_ui *ui, unsigned buttons,
                                     unsigned pressed, uint64_t now_ms) {
    unsigned direction = direction_button(buttons);
    if(direction != ui->repeat_buttons || (pressed & direction)) {
        ui->repeat_buttons = direction;
        ui->repeat_at = now_ms + REPEAT_DELAY_MS;
        return direction;
    }
    if(direction && now_ms >= ui->repeat_at) {
        ui->repeat_at = now_ms + REPEAT_INTERVAL_MS;
        return direction;
    }
    return 0;
}

static void switch_tab(struct receiver_ui *ui, bool backwards) {
    if(backwards) {
        if(ui->tab == UI_TAB_CONNECTION)
            ui->tab = UI_TAB_VMUS;
        else if(ui->tab == UI_TAB_VMUS && ui->has_games)
            ui->tab = UI_TAB_GAMES;
        else
            ui->tab = UI_TAB_CONNECTION;
    }
    else {
        if(ui->tab == UI_TAB_GAMES)
            ui->tab = UI_TAB_VMUS;
        else if(ui->tab == UI_TAB_VMUS)
            ui->tab = UI_TAB_CONNECTION;
        else
            ui->tab = ui->has_games ? UI_TAB_GAMES : UI_TAB_VMUS;
    }
}

static void navigate_vmus(struct receiver_ui *ui, unsigned direction) {
    unsigned row = ui->vmu_selected / 2;
    unsigned column = ui->vmu_selected % 2;
    if(direction == UI_UP)
        row = (row + 3) % 4;
    else if(direction == UI_DOWN)
        row = (row + 1) % 4;
    else if(direction == UI_LEFT || direction == UI_RIGHT)
        column ^= 1;
    ui->vmu_selected = row * 2 + column;
}

void receiver_ui_init(struct receiver_ui *ui, bool has_games, bool native_catalog,
                      bool waiting_to_dial) {
    memset(ui, 0, sizeof(*ui));
    ui->has_games = has_games;
    ui->tab = waiting_to_dial ? UI_TAB_CONNECTION : UI_TAB_VMUS;
    if(has_games && native_catalog && !waiting_to_dial)
        ui->tab = UI_TAB_GAMES;
    if(has_games)
        select_filter(ui, UI_FILTER_ALL, false);

    /* A button already held at startup must be released before it can activate
       the selected item. */
    ui->previous_buttons = UI_A;
}

struct receiver_ui_event receiver_ui_update(struct receiver_ui *ui, unsigned buttons,
    uint64_t now_ms, bool waiting_to_dial, bool busy, bool launching) {
    unsigned pressed = buttons & ~ui->previous_buttons;
    ui->previous_buttons = buttons;
    struct receiver_ui_event event = {UI_ACTION_NONE, 0};

    /* Consume all input while the launch modal is open. Held directions
       must also be released (or changed) before navigation can resume. */
    if(launching) {
        ui->repeat_buttons = direction_button(buttons);
        ui->repeat_at = UINT64_MAX;
        return event;
    }
    unsigned direction = navigation_direction(ui, buttons, pressed, now_ms);

    if(pressed & (UI_PREV_TAB | UI_NEXT_TAB | UI_START)) {
        switch_tab(ui, (pressed & UI_PREV_TAB) != 0);
        return event;
    }

    if(ui->tab == UI_TAB_GAMES) {
        if(pressed & UI_X) {
            /* X is a shortcut to Favorites from any game view. Leaving a
               Favorites list via X always returns to the top level. */
            bool viewing_favorites = ui->games_view != UI_GAMES_COLLECTIONS &&
                                     ui->filter == UI_FILTER_FAVORITES;
            select_filter(ui, viewing_favorites ? UI_FILTER_ALL : UI_FILTER_FAVORITES, false);
        }
        else if(ui->games_view == UI_GAMES_COLLECTIONS) {
            if(pressed & (UI_B | UI_Y))
                select_filter(ui, UI_FILTER_ALL, false);
            else if(pressed & UI_A)
                select_filter(ui, ui->filter_selected, true);
            else {
                size_t count = UI_FILTER_COLLECTION + gdemu_collection_count();
                ui->filter_selected = navigate_list(ui->filter_selected, count,
                                                    RECEIVER_UI_FILTER_ROWS, direction);
                ui->filter_scroll = scroll_to_selection(ui->filter_scroll,
                    ui->filter_selected, count, RECEIVER_UI_FILTER_ROWS);
            }
        }
        else if(pressed & UI_B) {
            if(ui->games_view == UI_GAMES_COLLECTION)
                open_collections(ui);
            else if(ui->filter != UI_FILTER_ALL)
                select_filter(ui, UI_FILTER_ALL, false);
        }
        else if(pressed & UI_Y)
            open_collections(ui);
        else if(direction) {
            ui->selected = navigate_list(ui->selected, ui->visible_count,
                                         RECEIVER_UI_GAME_ROWS, direction);
            ui->scroll = scroll_to_selection(ui->scroll, ui->selected,
                                             ui->visible_count, RECEIVER_UI_GAME_ROWS);
        }
        else if((pressed & UI_A) && ui->visible_count && !busy) {
            size_t count;
            const struct gdemu_game *games = gdemu_games(&count);
            event.action = UI_ACTION_LAUNCH;
            event.slot = games[ui->visible[ui->selected]].slot;
        }
    }
    else if(ui->tab == UI_TAB_VMUS)
        navigate_vmus(ui, direction);
    else if(ui->tab == UI_TAB_CONNECTION && (pressed & UI_A) && waiting_to_dial && !busy)
        event.action = UI_ACTION_DIAL;

    return event;
}
