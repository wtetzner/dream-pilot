#include "receiver_ui.h"
#include "receiver_timezones.h"

#include <stdio.h>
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
    if(ui->tab == UI_TAB_CONNECTION)
        ui->connection_view = UI_CONNECTION_OVERVIEW;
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

static size_t zone_group_end(size_t first) {
    const char *name = receiver_zone_name(first);
    const size_t region_length = strcspn(name, "/");
    size_t end = first + 1;
    for(; end < receiver_zone_count(); ++end) {
        const char *next = receiver_zone_name(end);
        if(strcspn(next, "/") != region_length || strncmp(name, next, region_length))
            break;
    }
    return end;
}

size_t receiver_ui_zone_group_count(void) {
    size_t count = 1; /* Include the fixed UTC offset option. */
    for(size_t first = 0; first < receiver_zone_count(); first = zone_group_end(first))
        ++count;
    return count;
}

struct receiver_ui_zone_group receiver_ui_zone_group(size_t index) {
    if(index == RECEIVER_UI_ZONE_FIXED)
        return (struct receiver_ui_zone_group){.fixed = true};
    if(index > RECEIVER_UI_ZONE_FIXED)
        --index;
    for(size_t first = 0; first < receiver_zone_count();) {
        size_t end = zone_group_end(first);
        if(!index)
            return (struct receiver_ui_zone_group){.first = first, .count = end - first};
        first = end;
        --index;
    }
    return (struct receiver_ui_zone_group){0};
}

static size_t current_zone(const struct receiver_ui_snapshot *snapshot) {
    return snapshot && receiver_zone_name(snapshot->timezone) ? snapshot->timezone : 0;
}

static void open_zone_picker(struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    const size_t zone = current_zone(snapshot);
    ui->connection_view = UI_CONNECTION_REGIONS;
    ui->zone_region = 0;
    int offset;
    if(receiver_zone_fixed_minutes(zone, &offset))
        ui->zone_region = RECEIVER_UI_ZONE_FIXED;
    else {
        for(size_t first = 0; first < receiver_zone_count();) {
            size_t end = zone_group_end(first);
            if(zone < end)
                break;
            first = end;
            ++ui->zone_region;
        }
        if(ui->zone_region >= RECEIVER_UI_ZONE_FIXED)
            ++ui->zone_region;
    }
    ui->zone_region_scroll = scroll_to_selection(0, ui->zone_region,
        receiver_ui_zone_group_count(), RECEIVER_UI_ZONE_ROWS);
}

static struct receiver_ui_event select_zone(struct receiver_ui *ui, size_t zone) {
    ui->connection_view = UI_CONNECTION_OVERVIEW;
    return (struct receiver_ui_event){.action = UI_ACTION_TIMEZONE, .slot = (unsigned)zone};
}

static struct receiver_ui_event update_connection(struct receiver_ui *ui, unsigned pressed,
    unsigned direction, bool waiting_to_dial, bool busy, const struct receiver_ui_snapshot *snapshot) {
    const struct receiver_ui_event none = {0};
    if(pressed & UI_X) {
        if(ui->connection_view == UI_CONNECTION_OVERVIEW)
            open_zone_picker(ui, snapshot);
        else
            ui->connection_view = UI_CONNECTION_OVERVIEW;
        return none;
    }
    if(ui->connection_view == UI_CONNECTION_OVERVIEW) {
        if((pressed & UI_A) && waiting_to_dial && !busy)
            return (struct receiver_ui_event){.action = UI_ACTION_DIAL};
        if((pressed & UI_Y) && !busy && snapshot)
            return (struct receiver_ui_event){.action = UI_ACTION_CHECKPOINT,
                .slot = !snapshot->checkpoint_enabled};
        return none;
    }
    if(pressed & UI_B) {
        ui->connection_view = ui->connection_view == UI_CONNECTION_REGIONS ?
            UI_CONNECTION_OVERVIEW : UI_CONNECTION_REGIONS;
        return none;
    }
    if(ui->connection_view == UI_CONNECTION_OFFSET) {
        if((pressed & UI_A) && !busy) {
            size_t zone = receiver_zone_fixed(ui->zone_offset_minutes);
            if(zone != SIZE_MAX)
                return select_zone(ui, zone);
        } else if(direction) {
            int delta = 0;
            switch(direction) {
                case UI_UP: delta = 60; break;
                case UI_DOWN: delta = -60; break;
                case UI_LEFT: delta = -1; break;
                case UI_RIGHT: delta = 1; break;
            }
            int minutes = ui->zone_offset_minutes + delta;
            if(minutes < RECEIVER_ZONE_MIN_OFFSET)
                minutes = RECEIVER_ZONE_MIN_OFFSET;
            else if(minutes > RECEIVER_ZONE_MAX_OFFSET)
                minutes = RECEIVER_ZONE_MAX_OFFSET;
            ui->zone_offset_minutes = minutes;
        }
        return none;
    }
    if(ui->connection_view == UI_CONNECTION_REGIONS) {
        if(pressed & UI_A) {
            const struct receiver_ui_zone_group group = receiver_ui_zone_group(ui->zone_region);
            if(group.fixed) {
                ui->connection_view = UI_CONNECTION_OFFSET;
                if(!receiver_zone_fixed_minutes(current_zone(snapshot), &ui->zone_offset_minutes))
                    ui->zone_offset_minutes = 0;
                return none;
            }
            if(!group.count)
                return none;
            if(group.count == 1 && !strcmp(receiver_zone_name(group.first), "UTC"))
                return busy ? none : select_zone(ui, group.first);
            const size_t zone = current_zone(snapshot);
            ui->connection_view = UI_CONNECTION_ZONES;
            ui->zone_selected = zone >= group.first && zone - group.first < group.count ?
                zone - group.first : 0;
            ui->zone_scroll = scroll_to_selection(0, ui->zone_selected, group.count,
                                                  RECEIVER_UI_ZONE_ROWS);
        } else if(direction) {
            size_t count = receiver_ui_zone_group_count();
            ui->zone_region = navigate_list(ui->zone_region, count, RECEIVER_UI_ZONE_ROWS, direction);
            ui->zone_region_scroll = scroll_to_selection(ui->zone_region_scroll, ui->zone_region,
                                                         count, RECEIVER_UI_ZONE_ROWS);
        }
    } else if(direction || ((pressed & UI_A) && !busy)) {
        const struct receiver_ui_zone_group group = receiver_ui_zone_group(ui->zone_region);
        if((pressed & UI_A) && !busy && ui->zone_selected < group.count)
            return select_zone(ui, group.first + ui->zone_selected);
        ui->zone_selected = navigate_list(ui->zone_selected, group.count,
                                          RECEIVER_UI_ZONE_ROWS, direction);
        ui->zone_scroll = scroll_to_selection(ui->zone_scroll, ui->zone_selected,
                                              group.count, RECEIVER_UI_ZONE_ROWS);
    }
    return none;
}

static void navigate_vmu_grid(unsigned *selected, unsigned direction) {
    unsigned row = *selected / 2;
    unsigned column = *selected % 2;
    if(direction == UI_UP)
        row = (row + 3) % 4;
    else if(direction == UI_DOWN)
        row = (row + 1) % 4;
    else if(direction == UI_LEFT || direction == UI_RIGHT)
        column ^= 1;
    *selected = row * 2 + column;
}

static const struct receiver_ui_slot *vmu_slot(const struct receiver_ui_snapshot *snapshot,
                                                unsigned slot) {
    return snapshot ? &snapshot->slots[slot / 2][slot % 2] : NULL;
}

static bool slot_available(const struct receiver_ui_slot *slot) {
    return slot && slot->scanned && slot->info.presence == TARGET_READY && slot->info.readable;
}

static void vmu_notice(struct receiver_ui *ui, const char *message) {
    snprintf(ui->vmu_notice, sizeof(ui->vmu_notice), "%s", message ? message : "");
}

static void reset_vmu_icon_animation(struct receiver_ui *ui) {
    ui->vmu_icon_frame = 0;
    ui->vmu_icon_started_at = 0;
    ui->vmu_icon_animation_started = false;
}

bool receiver_ui_icon_animating(const struct receiver_ui *ui) {
    const struct target_file_details *details = &ui->vmu_details;
    return ui->tab == UI_TAB_VMUS &&
           (ui->vmu_view == UI_VMU_DETAILS || ui->vmu_view == UI_VMU_HEADER) &&
           ui->vmu_pending == UI_ACTION_NONE && ui->vmu_details_available &&
           details->has_header && details->has_icon &&
           details->icon_count >= 2 && details->icon_count <= 3 &&
           details->icon_anim_speed > 0;
}

static void update_vmu_icon_animation(struct receiver_ui *ui, uint64_t now_ms) {
    if(!receiver_ui_icon_animating(ui))
        return;
    if(!ui->vmu_icon_animation_started) {
        ui->vmu_icon_started_at = now_ms;
        ui->vmu_icon_animation_started = true;
    }

    /* The header gives the frame delay in 1/30-second units. Derive the
       frame from elapsed time so delayed updates do not slow the animation. */
    uint64_t elapsed = now_ms - ui->vmu_icon_started_at;
    uint64_t ticks = elapsed / 1000 * 30 + elapsed % 1000 * 30 / 1000;
    ui->vmu_icon_frame = (unsigned)(ticks / ui->vmu_details.icon_anim_speed %
                                   ui->vmu_details.icon_count);
}

static void clear_vmu_action(struct receiver_ui *ui) {
    ui->vmu_all = false;
    ui->vmu_replace = false;
    ui->vmu_action_count = 0;
    ui->vmu_action_blocks = 0;
    ui->vmu_menu_selected = 0;
    ui->vmu_details_available = false;
    reset_vmu_icon_animation(ui);
}

static void clear_vmu_selection(struct receiver_ui *ui) {
    memset(ui->vmu_marked, 0, sizeof(ui->vmu_marked));
    ui->vmu_marked_count = 0;
    clear_vmu_action(ui);
}

static void close_vmu(struct receiver_ui *ui) {
    clear_vmu_selection(ui);
    ui->vmu_view = UI_VMU_GRID;
    ui->vmu_catalog.count = 0;
    ui->vmu_file_selected = 0;
    ui->vmu_scroll = 0;
}

/* An operation must use the generation from the catalog/destination selection,
   never a new generation sampled when the user confirms. A slot can change
   while the user browses files, including from a client-side transfer. */
static bool invalidate_vmu_selection(struct receiver_ui *ui,
                                    const struct receiver_ui_snapshot *snapshot) {
    if(!snapshot || ui->vmu_view == UI_VMU_GRID)
        return false;

    const struct receiver_ui_slot *source = vmu_slot(snapshot, ui->vmu_selected);
    if(source->info.generation != ui->vmu_catalog.generation ||
       (source->scanned && !slot_available(source))) {
        close_vmu(ui);
        vmu_notice(ui, "The source VMU changed. Open it again to view its files.");
        return true;
    }
    if(ui->vmu_view == UI_VMU_CONFIRM && ui->vmu_operation != TARGET_DELETE) {
        const struct receiver_ui_slot *destination = vmu_slot(snapshot, ui->vmu_destination);
        if(destination->info.generation != ui->vmu_destination_generation ||
           (destination->scanned && !slot_available(destination))) {
            ui->vmu_view = UI_VMU_DESTINATION;
            ui->vmu_replace = false;
            vmu_notice(ui, "The destination VMU changed. Select it again.");
            return true;
        }
    }
    return false;
}

static struct receiver_ui_event vmu_request(struct receiver_ui *ui,
                                            enum receiver_ui_action action,
                                            unsigned source_generation) {
    ui->vmu_pending = action;
    vmu_notice(ui, NULL);
    return (struct receiver_ui_event){
        .action = action,
        .slot = ui->vmu_selected,
        .source_generation = source_generation,
        .destination = ui->vmu_destination,
        .destination_generation = ui->vmu_destination_generation,
        .file_index = ui->vmu_file_selected,
        .operation = ui->vmu_operation,
        .replace = ui->vmu_replace,
    };
}

static bool file_in_action(const struct receiver_ui *ui, size_t index) {
    if(ui->vmu_all)
        return true;
    if(ui->vmu_action_parent == UI_VMU_ACTIONS && ui->vmu_marked_count)
        return ui->vmu_marked[index];
    return index == ui->vmu_file_selected;
}

size_t receiver_ui_vmu_files(const struct receiver_ui *ui, struct target_file *out) {
    size_t count = 0;
    for(size_t i = 0; i < ui->vmu_catalog.count; ++i) {
        if(file_in_action(ui, i))
            out[count++] = ui->vmu_catalog.files[i];
    }
    return count;
}

static void begin_vmu_action(struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    static const enum target_operation menu[] = {TARGET_COPY, TARGET_MOVE, TARGET_DELETE, TARGET_COPY};
    ui->vmu_action_parent = ui->vmu_view;
    ui->vmu_operation = menu[ui->vmu_menu_selected];
    ui->vmu_all = ui->vmu_menu_selected == 3;
    ui->vmu_replace = false;
    ui->vmu_action_count = 0;
    ui->vmu_action_blocks = 0;
    for(size_t i = 0; i < ui->vmu_catalog.count; ++i) {
        if(file_in_action(ui, i)) {
            ++ui->vmu_action_count;
            ui->vmu_action_blocks += ui->vmu_catalog.files[i].blocks;
        }
    }
    vmu_notice(ui, NULL);
    if(ui->vmu_operation == TARGET_DELETE) {
        ui->vmu_view = UI_VMU_CONFIRM;
        return;
    }

    ui->vmu_view = UI_VMU_DESTINATION;
    ui->vmu_destination = (ui->vmu_selected + 1) % 8;
    for(unsigned offset = 1; offset < 8; ++offset) {
        unsigned slot = (ui->vmu_selected + offset) % 8;
        if(slot_available(vmu_slot(snapshot, slot))) {
            ui->vmu_destination = slot;
            break;
        }
    }
}

static struct receiver_ui_event update_vmus(struct receiver_ui *ui, unsigned pressed,
    unsigned direction, bool busy, const struct receiver_ui_snapshot *snapshot) {
    const struct receiver_ui_event none = {0};
    const struct receiver_ui_slot *source = vmu_slot(snapshot, ui->vmu_selected);
    switch(ui->vmu_view) {
        case UI_VMU_GRID:
            if(direction) {
                navigate_vmu_grid(&ui->vmu_selected, direction);
                vmu_notice(ui, NULL);
            }
            else if((pressed & UI_A) && !busy && snapshot) {
                if(slot_available(source))
                    return vmu_request(ui, UI_ACTION_VMU_OPEN, source->info.generation);
                vmu_notice(ui, "Select a readable VMU to browse its files.");
            }
            break;
        case UI_VMU_FILES:
            if(pressed & UI_B) {
                close_vmu(ui);
                vmu_notice(ui, NULL);
            }
            else if(ui->vmu_catalog.count) {
                if(pressed & UI_X) {
                    bool *marked = &ui->vmu_marked[ui->vmu_file_selected];
                    *marked = !*marked;
                    if(*marked)
                        ++ui->vmu_marked_count;
                    else
                        --ui->vmu_marked_count;
                }
                else if(pressed & UI_Y) {
                    ui->vmu_view = UI_VMU_ACTIONS;
                    ui->vmu_menu_selected = ui->vmu_marked_count ? 0 : 3;
                }
                else if(direction) {
                    ui->vmu_file_selected = navigate_list(ui->vmu_file_selected,
                        ui->vmu_catalog.count, RECEIVER_UI_VMU_ROWS, direction);
                    ui->vmu_scroll = scroll_to_selection(ui->vmu_scroll, ui->vmu_file_selected,
                        ui->vmu_catalog.count, RECEIVER_UI_VMU_ROWS);
                }
                else if((pressed & UI_A) && !busy && slot_available(source))
                    return vmu_request(ui, UI_ACTION_VMU_DETAILS, ui->vmu_catalog.generation);
            }
            break;
        case UI_VMU_HEADER:
            if(pressed & (UI_B | UI_X))
                ui->vmu_view = UI_VMU_DETAILS;
            break;
        case UI_VMU_DETAILS:
        case UI_VMU_ACTIONS:
            if(pressed & UI_B)
                ui->vmu_view = UI_VMU_FILES;
            else if(ui->vmu_view == UI_VMU_DETAILS && (pressed & UI_X)) {
                if(ui->vmu_details_available && ui->vmu_details.has_header)
                    ui->vmu_view = UI_VMU_HEADER;
            }
            else if(direction)
                ui->vmu_menu_selected = navigate_list(ui->vmu_menu_selected,
                    ui->vmu_view == UI_VMU_DETAILS ? 3 : 4, 3, direction);
            else if((pressed & UI_A) && !busy)
                begin_vmu_action(ui, snapshot);
            break;
        case UI_VMU_DESTINATION:
            if(pressed & UI_B)
                ui->vmu_view = ui->vmu_action_parent;
            else if(direction) {
                navigate_vmu_grid(&ui->vmu_destination, direction);
                vmu_notice(ui, NULL);
            }
            else if((pressed & UI_A) && !busy) {
                const struct receiver_ui_slot *destination = vmu_slot(snapshot, ui->vmu_destination);
                if(ui->vmu_destination != ui->vmu_selected && slot_available(destination)) {
                    ui->vmu_destination_generation = destination->info.generation;
                    ui->vmu_replace = false;
                    ui->vmu_view = UI_VMU_CONFIRM;
                    vmu_notice(ui, NULL);
                }
                else
                    vmu_notice(ui, "Select another readable VMU.");
            }
            break;
        case UI_VMU_CONFIRM:
            if(pressed & UI_B) {
                ui->vmu_view = ui->vmu_operation == TARGET_DELETE ?
                    ui->vmu_action_parent : UI_VMU_DESTINATION;
                ui->vmu_replace = false;
            }
            else if((pressed & UI_X) && ui->vmu_operation != TARGET_DELETE)
                ui->vmu_replace = !ui->vmu_replace;
            else if((pressed & UI_A) && !busy && slot_available(source) &&
                    source->info.generation == ui->vmu_catalog.generation) {
                if(ui->vmu_operation != TARGET_DELETE) {
                    const struct receiver_ui_slot *destination = vmu_slot(snapshot, ui->vmu_destination);
                    if(!slot_available(destination) ||
                       destination->info.generation != ui->vmu_destination_generation)
                        break;
                }
                return vmu_request(ui, UI_ACTION_VMU_MANAGE, ui->vmu_catalog.generation);
            }
            break;
    }
    return none;
}

static bool same_vmu_files(const struct target_catalog *a, const struct target_catalog *b) {
    if(a->generation != b->generation || a->count != b->count)
        return false;
    for(size_t i = 0; i < a->count; ++i) {
        const struct target_file *left = &a->files[i], *right = &b->files[i];
        if(left->directory_index != right->directory_index || left->type != right->type ||
           left->blocks != right->blocks || memcmp(left->name, right->name, sizeof(left->name)))
            return false;
    }
    return true;
}

void receiver_ui_vmu_complete(struct receiver_ui *ui, enum receiver_ui_action action,
    bool success, const struct target_catalog *catalog,
    const struct target_file_details *details, const char *message) {
    if(action == UI_ACTION_NONE || action != ui->vmu_pending)
        return;
    ui->vmu_pending = UI_ACTION_NONE;

    if(action == UI_ACTION_VMU_OPEN || action == UI_ACTION_VMU_MANAGE) {
        if(catalog && (action == UI_ACTION_VMU_MANAGE || success)) {
            /* A failed copy or preflight may have left the source unchanged.
               Keep its marks so the user can retry without selecting again. */
            bool keep_marks = action == UI_ACTION_VMU_MANAGE && !success &&
                              same_vmu_files(&ui->vmu_catalog, catalog);
            ui->vmu_catalog = *catalog;
            if(keep_marks)
                clear_vmu_action(ui);
            else
                clear_vmu_selection(ui);
            ui->vmu_view = UI_VMU_FILES;
            if(ui->vmu_file_selected >= catalog->count)
                ui->vmu_file_selected = catalog->count ? catalog->count - 1 : 0;
            ui->vmu_scroll = scroll_to_selection(ui->vmu_scroll, ui->vmu_file_selected,
                                                catalog->count, RECEIVER_UI_VMU_ROWS);
        }
        else
            close_vmu(ui);
    }
    else if(action == UI_ACTION_VMU_DETAILS) {
        ui->vmu_view = UI_VMU_DETAILS;
        ui->vmu_menu_selected = 0;
        ui->vmu_details_available = success && details;
        reset_vmu_icon_animation(ui);
        if(ui->vmu_details_available)
            ui->vmu_details = *details;
    }
    if(action == UI_ACTION_VMU_MANAGE || !success)
        vmu_notice(ui, message);
    else
        vmu_notice(ui, NULL);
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
    uint64_t now_ms, bool waiting_to_dial, bool busy, bool launching,
    const struct receiver_ui_snapshot *snapshot) {
    unsigned pressed = buttons & ~ui->previous_buttons;
    ui->previous_buttons = buttons;
    struct receiver_ui_event event = {0};

    /* Consume all input while the launch modal is open. Held directions
       must also be released (or changed) before navigation can resume. */
    if(launching || ui->vmu_pending != UI_ACTION_NONE) {
        ui->repeat_buttons = direction_button(buttons);
        ui->repeat_at = UINT64_MAX;
        return event;
    }
    unsigned direction = navigation_direction(ui, buttons, pressed, now_ms);
    if(invalidate_vmu_selection(ui, snapshot) && ui->tab == UI_TAB_VMUS)
        return event;

    if(pressed & (UI_PREV_TAB | UI_NEXT_TAB | UI_START)) {
        switch_tab(ui, (pressed & UI_PREV_TAB) != 0);
        update_vmu_icon_animation(ui, now_ms);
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
    else if(ui->tab == UI_TAB_VMUS) {
        event = update_vmus(ui, pressed, direction, busy, snapshot);
        update_vmu_icon_animation(ui, now_ms);
    }
    else if(ui->tab == UI_TAB_CONNECTION)
        event = update_connection(ui, pressed, direction, waiting_to_dial, busy, snapshot);

    return event;
}
