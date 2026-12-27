#include "receiver_ui.h"
#include "receiver_timezones.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    REPEAT_DELAY_MS = 350,
    REPEAT_INTERVAL_MS = 90,
};

const char *receiver_ui_filter_name(size_t filter) {
    switch(filter) {
        case UI_FILTER_ALL: return "All games";
        case UI_FILTER_FAVORITES: return "Favorites";
        case UI_FILTER_NON_VGA: return "Non-VGA";
        case UI_FILTER_VGA: return "VGA supported";
        case UI_FILTER_MULTIDISC: return "Multi-disc";
        case UI_FILTER_WINCE: return "Windows CE";
        case UI_FILTER_REGION_U: return "Region: USA (U)";
        case UI_FILTER_REGION_J: return "Region: Japan (J)";
        case UI_FILTER_REGION_E: return "Region: Europe (E)";
        default: return gdemu_collection_name(filter - UI_FILTER_COLLECTION);
    }
}

size_t receiver_ui_filter_count(void) {
    return UI_FILTER_COLLECTION + gdemu_collection_count();
}

const char *receiver_ui_sort_name(unsigned sort) {
    static const char *const names[UI_SORT_COUNT] = {
        "Catalog (slot)",
        "Title (A-Z)",
        "Title (Z-A)",
        "Date (oldest)",
        "Date (newest)",
        "Region",
        "Non-VGA first",
        "VGA first",
    };
    return sort < UI_SORT_COUNT ? names[sort] : names[0];
}

const char *receiver_ui_layout_name(unsigned layout) {
    static const char *const names[RECEIVER_GAMES_LAYOUT_COUNT] = {
        "List",
        "Cover Grid",
        "Compact",
        "Carousel",
        "Large Covers",
    };
    return layout < RECEIVER_GAMES_LAYOUT_COUNT ? names[layout] : names[0];
}

const char *receiver_ui_language_name(unsigned language) {
    static const char *const names[RECEIVER_LANG_COUNT] = {
        "Japanese", "English", "German", "French", "Spanish", "Italian",
    };
    return language < RECEIVER_LANG_COUNT ? names[language] : "Unknown";
}

static const char *const vmu_icon_names[TARGET_ICON_SHAPES] = {
    "VMU", "Earth", "Saturn", "Quarter moon",
    "Laughing face", "Smiling face", "Casual face", "Angry face",
    "Cow", "Horse", "Rabbit", "Cat", "Chick", "Lion", "Monkey", "Panda",
    "Bear", "Pig", "Dog", "Fish", "Octopus", "Squid", "Whale", "Crab",
    "Butterfly", "Ladybug", "Angler fish", "Penguin",
    "Cherries", "Tulip", "Leaf", "Sakura", "Apple", "Ice cream", "Cactus",
    "Piano", "Guitar", "Eighth note", "Treble clef",
    "Boat", "Car", "Helmet", "Motorcycle", "Van", "Truck",
    "Clock", "Telephone", "Pencil", "Cup", "Silverware", "House", "Bell",
    "Crown", "Sock", "Cake", "Key", "Book", "Baseball", "Soccer", "Bulb",
    "Teddy bear", "Bow tie", "Bow & arrow", "Snowman",
    "Lightning", "Sun", "Cloud", "Umbrella",
    "One star", "Two stars", "Three stars", "Four stars",
    "Heart", "Diamond", "Spade", "Club", "Jack", "Queen", "King", "Joker",
    "Island",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "Checker board", "Grid", "Light gray", "Diagonal grid",
    "Pacman grid", "Dark gray", "Embroidery",
};

_Static_assert(sizeof(vmu_icon_names) / sizeof(vmu_icon_names[0]) == TARGET_ICON_SHAPES,
               "BIOS VMU icon name count");

const char *receiver_ui_vmu_icon_name(unsigned shape) {
    return shape < TARGET_ICON_SHAPES ? vmu_icon_names[shape] : "Unknown";
}

static const struct receiver_ui_color_preset vmu_color_presets[] = {
    {"Default", false, 0, 0, 0, 0},
    {"Dreamcast Blue", true, 30, 120, 220, 220},
    {"Ocean", true, 0, 160, 210, 220},
    {"Teal", true, 20, 175, 145, 220},
    {"Emerald", true, 40, 175, 85, 220},
    {"Lime", true, 135, 195, 50, 220},
    {"Gold", true, 235, 185, 35, 220},
    {"Dreamcast Orange", true, 240, 110, 25, 220},
    {"Coral", true, 235, 80, 95, 220},
    {"Crimson", true, 205, 40, 55, 220},
    {"Magenta", true, 195, 55, 165, 220},
    {"Violet", true, 125, 75, 215, 220},
    {"Silver", true, 175, 185, 200, 220},
};

size_t receiver_ui_vmu_preset_count(void) {
    return sizeof(vmu_color_presets) / sizeof(vmu_color_presets[0]);
}

struct receiver_ui_color_preset receiver_ui_vmu_preset(size_t index) {
    size_t count = receiver_ui_vmu_preset_count();
    return vmu_color_presets[index < count ? index : 0];
}

int receiver_ui_vmu_preset_match(const struct target_appearance *appearance) {
    if(!appearance || !appearance->use_custom_color)
        return 0;
    size_t count = receiver_ui_vmu_preset_count();
    for(size_t i = 1; i < count; ++i) {
        if(vmu_color_presets[i].red == appearance->red &&
           vmu_color_presets[i].green == appearance->green &&
           vmu_color_presets[i].blue == appearance->blue &&
           vmu_color_presets[i].alpha == appearance->alpha)
            return (int)i;
    }
    return -1;
}

static bool game_matches(const struct gdemu_game *game, size_t filter) {
    switch(filter) {
        case UI_FILTER_ALL: return true;
        case UI_FILTER_FAVORITES: return game->favorite;
        case UI_FILTER_NON_VGA: return game->vga == GDEMU_VGA_NO;
        case UI_FILTER_VGA: return game->vga == GDEMU_VGA_YES;
        case UI_FILTER_MULTIDISC: return gdemu_game_disc_count(game) > 1;
        case UI_FILTER_WINCE: return game->wince;
        case UI_FILTER_REGION_U: return strchr(game->region, 'U') != NULL;
        case UI_FILTER_REGION_J: return strchr(game->region, 'J') != NULL;
        case UI_FILTER_REGION_E: return strchr(game->region, 'E') != NULL;
        default:
            for(size_t i = 0; i < game->collection_count; ++i)
                if(game->collections[i] == filter - UI_FILTER_COLLECTION)
                    return true;
            return false;
    }
}

size_t receiver_ui_filter_game_count(size_t filter) {
    size_t count, matches = 0;
    const struct gdemu_game *games = gdemu_games(&count);
    for(size_t i = 0; i < count; ++i)
        if(game_matches(&games[i], filter))
            ++matches;
    return matches;
}

static size_t scroll_to_selection(size_t scroll, size_t selected, size_t count,
                                  size_t rows);

static int cmp_ci(const char *a, const char *b) {
    for(;;) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if(ca != cb || !ca)
            return ca - cb;
    }
}

static int vga_rank(uint8_t vga, bool non_vga_first) {
    if(non_vga_first) {
        if(vga == GDEMU_VGA_NO) return 0;
        if(vga == GDEMU_VGA_YES) return 1;
        return 2;
    }
    if(vga == GDEMU_VGA_YES) return 0;
    if(vga == GDEMU_VGA_NO) return 1;
    return 2;
}

static const struct gdemu_game *sort_games_ctx;
static unsigned sort_mode_ctx;

static int compare_visible_games(const void *a, const void *b) {
    uint16_t ia = *(const uint16_t *)a;
    uint16_t ib = *(const uint16_t *)b;
    const struct gdemu_game *ga = &sort_games_ctx[ia];
    const struct gdemu_game *gb = &sort_games_ctx[ib];
    int cmp = 0;
    switch(sort_mode_ctx) {
        case UI_SORT_TITLE_ASC:
            cmp = cmp_ci(ga->title, gb->title);
            break;
        case UI_SORT_TITLE_DESC:
            cmp = cmp_ci(gb->title, ga->title);
            break;
        case UI_SORT_SLOT:
            cmp = (int)ga->slot - (int)gb->slot;
            break;
        case UI_SORT_DATE_ASC:
        case UI_SORT_DATE_DESC: {
            bool ha = ga->release_date[0] != '\0';
            bool hb = gb->release_date[0] != '\0';
            if(ha != hb)
                cmp = ha ? -1 : 1;
            else if(ha)
                cmp = sort_mode_ctx == UI_SORT_DATE_ASC ?
                      strcmp(ga->release_date, gb->release_date) :
                      strcmp(gb->release_date, ga->release_date);
            break;
        }
        case UI_SORT_REGION: {
            bool ha = ga->region[0] != '\0';
            bool hb = gb->region[0] != '\0';
            if(ha != hb)
                cmp = ha ? -1 : 1;
            else if(ha)
                cmp = strcmp(ga->region, gb->region);
            break;
        }
        case UI_SORT_NON_VGA:
            cmp = vga_rank(ga->vga, true) - vga_rank(gb->vga, true);
            break;
        case UI_SORT_VGA:
            cmp = vga_rank(ga->vga, false) - vga_rank(gb->vga, false);
            break;
        default:
            break;
    }
    if(cmp != 0)
        return cmp;
    cmp = cmp_ci(ga->title, gb->title);
    if(cmp != 0)
        return cmp;
    return (int)ga->slot - (int)gb->slot;
}

static void scroll_games_to_selection(struct receiver_ui *ui) {
    if(!ui->visible_count) {
        ui->selected = 0;
        ui->scroll = 0;
        return;
    }
    if(ui->selected >= ui->visible_count)
        ui->selected = ui->visible_count - 1;
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_GRID) {
        size_t total_rows = (ui->visible_count + RECEIVER_UI_GRID_COLS - 1u) /
                            RECEIVER_UI_GRID_COLS;
        size_t sel_row = ui->selected / RECEIVER_UI_GRID_COLS;
        size_t row_scroll = scroll_to_selection(ui->scroll / RECEIVER_UI_GRID_COLS,
                                                sel_row, total_rows, RECEIVER_UI_GRID_ROWS);
        ui->scroll = row_scroll * RECEIVER_UI_GRID_COLS;
    }
    else if(ui->games_layout == RECEIVER_GAMES_LAYOUT_LARGE) {
        ui->scroll = (ui->selected / RECEIVER_UI_LARGE_COLS) * RECEIVER_UI_LARGE_COLS;
    }
    else if(ui->games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL) {
        ui->scroll = ui->selected;
    }
    else if(ui->games_layout == RECEIVER_GAMES_LAYOUT_COMPACT) {
        ui->scroll = scroll_to_selection(ui->scroll, ui->selected,
                                         ui->visible_count, RECEIVER_UI_COMPACT_ROWS);
    }
    else {
        ui->scroll = scroll_to_selection(ui->scroll, ui->selected,
                                         ui->visible_count, RECEIVER_UI_GAME_ROWS);
    }
}

static void sort_visible(struct receiver_ui *ui, bool preserve_selection) {
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    bool have_prev = preserve_selection && ui->visible_count && ui->selected < ui->visible_count;
    uint16_t prev_game = have_prev ? ui->visible[ui->selected] : 0;

    if(ui->visible_count > 1) {
        sort_games_ctx = games;
        sort_mode_ctx = ui->game_sort;
        qsort(ui->visible, ui->visible_count, sizeof(ui->visible[0]), compare_visible_games);
    }
    ui->selected = 0;
    if(have_prev) {
        for(size_t i = 0; i < ui->visible_count; ++i) {
            if(ui->visible[i] == prev_game) {
                ui->selected = i;
                break;
            }
        }
    }
    ui->scroll = 0;
    scroll_games_to_selection(ui);
}

static void select_filter(struct receiver_ui *ui, size_t filter, bool from_collections) {
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    ui->filter = filter;
    ui->games_view = from_collections && filter != UI_FILTER_ALL ?
        UI_GAMES_COLLECTION : UI_GAMES_LIST;
    ui->selected = 0;
    ui->scroll = 0;
    ui->launch_vga_override = GDEMU_FORCE_VGA_DEFAULT;
    ui->launch_fast_boot_override = GDEMU_FAST_BOOT_DEFAULT;
    ui->visible_count = 0;
    for(size_t i = 0; i < count; ++i)
        if(game_matches(&games[i], filter))
            ui->visible[ui->visible_count++] = (uint16_t)i;
    sort_visible(ui, false);
}

static void jump_label_for_game(const struct gdemu_game *game, unsigned sort,
                                char out[12]) {
    switch(sort) {
        case UI_SORT_TITLE_ASC:
        case UI_SORT_TITLE_DESC: {
            unsigned char c = (unsigned char)game->title[0];
            if(isalpha(c)) {
                out[0] = (char)toupper(c);
                out[1] = '\0';
            }
            else {
                out[0] = '#';
                out[1] = '\0';
            }
            return;
        }
        case UI_SORT_DATE_ASC:
        case UI_SORT_DATE_DESC:
            if(isdigit((unsigned char)game->release_date[0]) &&
               isdigit((unsigned char)game->release_date[1]) &&
               isdigit((unsigned char)game->release_date[2]) &&
               isdigit((unsigned char)game->release_date[3])) {
                memcpy(out, game->release_date, 4);
                out[4] = '\0';
            }
            else {
                out[0] = '?';
                out[1] = '\0';
            }
            return;
        case UI_SORT_REGION:
            if(game->region[0])
                snprintf(out, 12, "%s", game->region);
            else {
                out[0] = '?';
                out[1] = '\0';
            }
            return;
        case UI_SORT_NON_VGA:
        case UI_SORT_VGA:
            if(game->vga == GDEMU_VGA_NO)
                snprintf(out, 12, "No VGA");
            else if(game->vga == GDEMU_VGA_YES)
                snprintf(out, 12, "VGA");
            else
                snprintf(out, 12, "Unknown");
            return;
        default:
            snprintf(out, 12, "%02u", (unsigned)game->slot);
            return;
    }
}

static bool visible_titles_monotonic(const struct receiver_ui *ui,
                                     const struct gdemu_game *games, size_t count) {
    int prev = -1;
    for(size_t i = 0; i < ui->visible_count; ++i) {
        if(ui->visible[i] >= count)
            continue;
        unsigned char c = (unsigned char)games[ui->visible[i]].title[0];
        int bucket = isalpha(c) ? toupper(c) : 0;
        if(bucket < prev)
            return false;
        prev = bucket;
    }
    return true;
}

size_t receiver_ui_jump_groups(const struct receiver_ui *ui,
                               struct receiver_ui_jump_group *out,
                               size_t max_groups) {
    if(!ui || !out || !max_groups || !ui->visible_count)
        return 0;
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    unsigned effective_sort = ui->game_sort;
    if(effective_sort == UI_SORT_SLOT) {
        if(visible_titles_monotonic(ui, games, count)) {
            effective_sort = UI_SORT_TITLE_ASC;
        }
        else {
            size_t target = max_groups < 12 ? max_groups : 12;
            size_t groups = ui->visible_count < target ? ui->visible_count : target;
            size_t n = 0;
            for(size_t g = 0; g < groups; ++g) {
                size_t first = (g * ui->visible_count) / groups;
                size_t next = ((g + 1) * ui->visible_count) / groups;
                if(next <= first || ui->visible[first] >= count)
                    continue;
                snprintf(out[n].label, sizeof(out[n].label), "#%02u",
                         (unsigned)games[ui->visible[first]].slot);
                out[n].first = first;
                out[n].count = next - first;
                ++n;
            }
            return n;
        }
    }
    size_t n = 0;
    for(size_t i = 0; i < ui->visible_count; ++i) {
        if(ui->visible[i] >= count)
            continue;
        char label[12];
        jump_label_for_game(&games[ui->visible[i]], effective_sort, label);
        if(n > 0 && strcmp(out[n - 1].label, label) == 0) {
            ++out[n - 1].count;
            continue;
        }
        if(n >= max_groups)
            break;
        snprintf(out[n].label, sizeof(out[n].label), "%s", label);
        out[n].first = i;
        out[n].count = 1;
        ++n;
    }
    return n;
}

static void sync_jump_selection(struct receiver_ui *ui) {
    struct receiver_ui_jump_group groups[RECEIVER_UI_JUMP_MAX];
    size_t n = receiver_ui_jump_groups(ui, groups, RECEIVER_UI_JUMP_MAX);
    ui->jump_selected = 0;
    for(size_t i = 0; i < n; ++i) {
        if(ui->selected >= groups[i].first &&
           ui->selected < groups[i].first + groups[i].count) {
            ui->jump_selected = i;
            break;
        }
    }
}

static size_t navigate_games_grid_cols(size_t selected, size_t count, size_t cols,
                                       unsigned direction) {
    if(!count)
        return 0;
    if(direction == UI_LEFT)
        return selected ? selected - 1 : count - 1;
    if(direction == UI_RIGHT)
        return (selected + 1) % count;
    if(direction == UI_UP) {
        if(selected >= cols)
            return selected - cols;
        size_t col = selected % cols;
        size_t last_row = (count - 1u) / cols;
        size_t candidate = last_row * cols + col;
        return candidate < count ? candidate : count - 1;
    }
    if(direction == UI_DOWN) {
        if(selected + cols < count)
            return selected + cols;
        size_t cur_row = selected / cols;
        size_t last_row = (count - 1u) / cols;
        if(cur_row < last_row)
            return count - 1;
        size_t col = selected % cols;
        return col < count ? col : count - 1;
    }
    return selected;
}

static size_t navigate_games_carousel(size_t selected, size_t count, unsigned direction) {
    if(!count)
        return 0;
    if(direction == UI_LEFT)
        return selected ? selected - 1 : count - 1;
    if(direction == UI_RIGHT)
        return (selected + 1) % count;
    if(direction == UI_UP)
        return selected >= RECEIVER_UI_CAROUSEL_PAGE ? selected - RECEIVER_UI_CAROUSEL_PAGE : 0;
    if(direction == UI_DOWN)
        return selected + RECEIVER_UI_CAROUSEL_PAGE < count ?
            selected + RECEIVER_UI_CAROUSEL_PAGE : count - 1;
    return selected;
}

void receiver_ui_set_games_layout(struct receiver_ui *ui, uint8_t layout) {
    if(!ui || layout >= RECEIVER_GAMES_LAYOUT_COUNT)
        return;
    ui->games_layout = layout;
    scroll_games_to_selection(ui);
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
        receiver_ui_filter_count(), RECEIVER_UI_FILTER_ROWS);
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
    if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_DISC_PICKER)
        ui->games_view = ui->games_disc_parent;
    if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_OPTIONS)
        ui->games_view = ui->games_options_parent;
    if(ui->tab == UI_TAB_SYSTEM)
        ui->system_view = UI_SYSTEM_OVERVIEW;
    if(ui->tab == UI_TAB_VMUS &&
       (ui->vmu_view == UI_VMU_FORMAT_CONFIRM || ui->vmu_view == UI_VMU_CUSTOMIZE))
        ui->vmu_view = UI_VMU_GRID;
    unsigned first = ui->has_games ? UI_TAB_GAMES : UI_TAB_VMUS;
    unsigned count = 4 - first;
    unsigned offset = (unsigned)ui->tab - first;
    offset = backwards ? (offset + count - 1) % count : (offset + 1) % count;
    ui->tab = (enum receiver_ui_tab)(first + offset);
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
    ui->system_view = UI_SYSTEM_ZONE_REGIONS;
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
    ui->system_view = UI_SYSTEM_OVERVIEW;
    return (struct receiver_ui_event){.action = UI_ACTION_TIMEZONE, .slot = (unsigned)zone};
}

static struct receiver_ui_event update_connection(unsigned pressed, bool waiting_to_dial, bool busy) {
    const struct receiver_ui_event none = {0};
    if((pressed & UI_A) && waiting_to_dial && !busy)
        return (struct receiver_ui_event){.action = UI_ACTION_DIAL};
    return none;
}

static void adjust_clock_field(struct receiver_clock_time *t, unsigned field, int delta) {
    switch(field) {
        case 0: {
            int year = (int)t->year + delta;
            if(year < RECEIVER_CLOCK_MIN_YEAR)
                year = RECEIVER_CLOCK_MIN_YEAR;
            else if(year > RECEIVER_CLOCK_MAX_YEAR)
                year = RECEIVER_CLOCK_MAX_YEAR;
            t->year = (uint16_t)year;
            unsigned max_day = receiver_clock_days_in_month(t->year, t->month);
            if(t->day > max_day)
                t->day = (uint8_t)max_day;
            break;
        }
        case 1: {
            t->month = (uint8_t)(((int)t->month - 1 + 12 + delta) % 12 + 1);
            unsigned max_day = receiver_clock_days_in_month(t->year, t->month);
            if(t->day > max_day)
                t->day = (uint8_t)max_day;
            break;
        }
        case 2: {
            unsigned max_day = receiver_clock_days_in_month(t->year, t->month);
            t->day = (uint8_t)(((int)t->day - 1 + (int)max_day + delta) % (int)max_day + 1);
            break;
        }
        case 3:
            t->hour = (uint8_t)(((int)t->hour + 24 + delta) % 24);
            break;
        case 4:
            t->minute = (uint8_t)(((int)t->minute + 60 + delta) % 60);
            break;
    }
}

static bool text_char_allowed(bool hostname, unsigned char c) {
    if(hostname)
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_';
    return c >= 0x20 && c <= 0x7e;
}

static size_t text_max_len(bool hostname) {
    return hostname ? RECEIVER_HOSTNAME_MAX : RECEIVER_NAME_MAX;
}

static const char *osk_chars(bool hostname, unsigned page, unsigned row) {
    if(row == 0)
        return "1234567890";
    if(hostname) {
        static const char *const lower[3] = {"qwertyuiop", "asdfghjkl-", "zxcvbnm._"};
        static const char *const upper[3] = {"QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM._"};
        if(row >= 1 && row <= 3)
            return page == 1 ? upper[row - 1] : lower[row - 1];
        return "";
    }
    static const char *const pages[3][3] = {
        {"qwertyuiop", "asdfghjkl-", "zxcvbnm,._"},
        {"QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM,._"},
        {"!@#$%^&*()", "+=[]{};:'\"", "<>?\\|~`/-_"},
    };
    if(row >= 1 && row <= 3)
        return pages[page < 3 ? page : 0][row - 1];
    return "";
}

unsigned receiver_ui_osk_row_len(bool hostname, unsigned row) {
    if(row < 4)
        return (unsigned)strlen(osk_chars(hostname, 0, row));
    if(row == 4)
        return hostname ? 4u : 5u;
    return 0;
}

const char *receiver_ui_osk_label(bool hostname, unsigned page, unsigned row,
                                  unsigned col, char scratch[8]) {
    if(row < 4) {
        const char *chars = osk_chars(hostname, page, row);
        size_t len = strlen(chars);
        if(col < len) {
            scratch[0] = chars[col];
            scratch[1] = '\0';
            return scratch;
        }
        return "";
    }
    if(row == 4) {
        if(hostname) {
            switch(col) {
                case 0: return page == 1 ? "abc" : "ABC";
                case 1: return "Bksp";
                case 2: return "Clear";
                case 3: return "Save";
                default: return "";
            }
        }
        switch(col) {
            case 0: return page == 0 ? "ABC" : page == 1 ? "#+=" : "abc";
            case 1: return "Space";
            case 2: return "Bksp";
            case 3: return "Clear";
            case 4: return "Save";
            default: return "";
        }
    }
    return "";
}

static void open_text_editor(struct receiver_ui *ui, bool hostname, const char *initial) {
    ui->system_view = UI_SYSTEM_TEXT_EDIT;
    ui->text_edit_hostname = hostname;
    ui->text_edit_error[0] = '\0';
    ui->osk_row = 1;
    ui->osk_col = 0;
    ui->osk_page = 0;
    size_t max_len = text_max_len(hostname);
    size_t len = 0;
    if(initial) {
        while(initial[len] && len < max_len) {
            ui->text_edit[len] = initial[len];
            ++len;
        }
    }
    ui->text_edit[len] = '\0';
    ui->text_edit_len = len;
    ui->text_edit_cursor = len;
}

static void text_edit_insert(struct receiver_ui *ui, char ch) {
    if(!text_char_allowed(ui->text_edit_hostname, (unsigned char)ch))
        return;
    size_t max_len = text_max_len(ui->text_edit_hostname);
    if(ui->text_edit_len >= max_len)
        return;
    size_t pos = ui->text_edit_cursor <= ui->text_edit_len ? ui->text_edit_cursor : ui->text_edit_len;
    memmove(ui->text_edit + pos + 1, ui->text_edit + pos, ui->text_edit_len - pos + 1);
    ui->text_edit[pos] = ch;
    ++ui->text_edit_len;
    ui->text_edit_cursor = pos + 1;
    ui->text_edit_error[0] = '\0';
}

static void text_edit_backspace(struct receiver_ui *ui) {
    if(!ui->text_edit_cursor || !ui->text_edit_len)
        return;
    size_t pos = ui->text_edit_cursor;
    memmove(ui->text_edit + pos - 1, ui->text_edit + pos, ui->text_edit_len - pos + 1);
    --ui->text_edit_len;
    --ui->text_edit_cursor;
    ui->text_edit_error[0] = '\0';
}

static void text_edit_delete(struct receiver_ui *ui) {
    if(ui->text_edit_cursor >= ui->text_edit_len)
        return;
    size_t pos = ui->text_edit_cursor;
    memmove(ui->text_edit + pos, ui->text_edit + pos + 1, ui->text_edit_len - pos);
    --ui->text_edit_len;
    ui->text_edit_error[0] = '\0';
}

static void text_edit_clear(struct receiver_ui *ui) {
    ui->text_edit[0] = '\0';
    ui->text_edit_len = 0;
    ui->text_edit_cursor = 0;
    ui->text_edit_error[0] = '\0';
}

static struct receiver_ui_event text_edit_commit(struct receiver_ui *ui, bool busy) {
    const struct receiver_ui_event none = {0};
    if(busy)
        return none;
    size_t start = 0, end = ui->text_edit_len;
    while(start < end && ui->text_edit[start] == ' ')
        ++start;
    while(end > start && ui->text_edit[end - 1] == ' ')
        --end;
    size_t len = end - start;
    char trimmed[RECEIVER_NAME_MAX + 1];
    memcpy(trimmed, ui->text_edit + start, len);
    trimmed[len] = '\0';
    if(ui->text_edit_hostname && len > 0) {
        if(trimmed[0] == '-' || trimmed[0] == '.' ||
           trimmed[len - 1] == '-' || trimmed[len - 1] == '.') {
            snprintf(ui->text_edit_error, sizeof(ui->text_edit_error),
                     "Hostname cannot start or end with '-' or '.'.");
            return none;
        }
        for(size_t i = 0; i < len; ++i) {
            if(!text_char_allowed(true, (unsigned char)trimmed[i])) {
                snprintf(ui->text_edit_error, sizeof(ui->text_edit_error),
                         "Hostname allows letters, digits, '-', '.', and '_'.");
                return none;
            }
        }
    }
    ui->system_view = UI_SYSTEM_OVERVIEW;
    ui->text_edit_error[0] = '\0';
    struct receiver_ui_event event = {
        .action = ui->text_edit_hostname ? UI_ACTION_HOSTNAME : UI_ACTION_CONSOLE_NAME,
    };
    memcpy(event.text, trimmed, len + 1);
    return event;
}

struct receiver_ui_event receiver_ui_key_event(struct receiver_ui *ui,
    enum receiver_ui_key key, char ch, bool busy) {
    const struct receiver_ui_event none = {0};
    if(!ui)
        return none;
    if(ui->tab == UI_TAB_GAMES &&
       (ui->games_view == UI_GAMES_LIST || ui->games_view == UI_GAMES_COLLECTION)) {
        if(key == UI_KEY_CHAR && isalnum((unsigned char)ch) && ui->visible_count) {
            size_t count;
            const struct gdemu_game *games = gdemu_games(&count);
            int target = toupper((unsigned char)ch);
            for(size_t step = 1; step <= ui->visible_count; ++step) {
                size_t idx = (ui->selected + step) % ui->visible_count;
                if(ui->visible[idx] >= count)
                    continue;
                int lead = toupper((unsigned char)games[ui->visible[idx]].title[0]);
                if(lead == target) {
                    if(idx != ui->selected) {
                        ui->launch_vga_override = GDEMU_FORCE_VGA_DEFAULT;
                        ui->launch_fast_boot_override = GDEMU_FAST_BOOT_DEFAULT;
                    }
                    ui->selected = idx;
                    scroll_games_to_selection(ui);
                    break;
                }
            }
        }
        return none;
    }
    if(ui->tab != UI_TAB_SYSTEM || ui->system_view != UI_SYSTEM_TEXT_EDIT)
        return none;
    switch(key) {
        case UI_KEY_NONE:
            return none;
        case UI_KEY_CHAR:
            text_edit_insert(ui, ch);
            return none;
        case UI_KEY_BACKSPACE:
            text_edit_backspace(ui);
            return none;
        case UI_KEY_DELETE:
            text_edit_delete(ui);
            return none;
        case UI_KEY_LEFT:
            if(ui->text_edit_cursor > 0)
                --ui->text_edit_cursor;
            return none;
        case UI_KEY_RIGHT:
            if(ui->text_edit_cursor < ui->text_edit_len)
                ++ui->text_edit_cursor;
            return none;
        case UI_KEY_HOME:
            ui->text_edit_cursor = 0;
            return none;
        case UI_KEY_END:
            ui->text_edit_cursor = ui->text_edit_len;
            return none;
        case UI_KEY_CLEAR:
            text_edit_clear(ui);
            return none;
        case UI_KEY_ESCAPE:
            ui->system_view = UI_SYSTEM_OVERVIEW;
            ui->text_edit_error[0] = '\0';
            return none;
        case UI_KEY_ENTER:
            return text_edit_commit(ui, busy);
    }
    return none;
}

static struct receiver_ui_event update_system(struct receiver_ui *ui, unsigned pressed,
    unsigned direction, bool busy, const struct receiver_ui_snapshot *snapshot) {
    const struct receiver_ui_event none = {0};
    if(ui->system_view == UI_SYSTEM_OVERVIEW) {
        if(direction == UI_UP || direction == UI_DOWN) {
            ui->system_selected = navigate_list(ui->system_selected, UI_SYSTEM_ITEM_COUNT,
                                                RECEIVER_UI_SYSTEM_ROWS, direction);
            ui->system_scroll = scroll_to_selection(ui->system_scroll, ui->system_selected,
                                                    UI_SYSTEM_ITEM_COUNT, RECEIVER_UI_SYSTEM_ROWS);
            return none;
        }
        if(!(pressed & UI_A) || busy || !snapshot)
            return none;
        switch(ui->system_selected) {
            case UI_SYSTEM_CONSOLE_NAME:
                open_text_editor(ui, false, snapshot->console_name);
                return none;
            case UI_SYSTEM_HOSTNAME:
                open_text_editor(ui, true, snapshot->hostname);
                return none;
            case UI_SYSTEM_CLOCK_MODE:
                return (struct receiver_ui_event){
                    .action = UI_ACTION_CLOCK_NTP,
                    .slot = !snapshot->ntp_enabled,
                };
            case UI_SYSTEM_DATE_TIME:
                ui->system_view = UI_SYSTEM_CLOCK_EDIT;
                ui->clock_field = 0;
                ui->clock_edit = snapshot->local_time.valid ? snapshot->local_time :
                    (struct receiver_clock_time){2026, 1, 1, 0, 0, true};
                return none;
            case UI_SYSTEM_TIMEZONE:
                open_zone_picker(ui, snapshot);
                return none;
            case UI_SYSTEM_CHECKPOINT:
                return (struct receiver_ui_event){
                    .action = UI_ACTION_CHECKPOINT,
                    .slot = !snapshot->checkpoint,
                };
            case UI_SYSTEM_LANGUAGE_ITEM:
                if(snapshot->system_settings_available) {
                    ui->system_view = UI_SYSTEM_LANGUAGE;
                    ui->language_selected = snapshot->system_settings.language < RECEIVER_LANG_COUNT ?
                        snapshot->system_settings.language : RECEIVER_LANG_ENGLISH;
                }
                return none;
            case UI_SYSTEM_AUDIO:
                if(snapshot->system_settings_available)
                    return (struct receiver_ui_event){
                        .action = UI_ACTION_SYSTEM_AUDIO,
                        .slot = !snapshot->system_settings.stereo,
                    };
                return none;
            case UI_SYSTEM_AUTOSTART:
                if(snapshot->system_settings_available)
                    return (struct receiver_ui_event){
                        .action = UI_ACTION_SYSTEM_AUTOSTART,
                        .slot = !snapshot->system_settings.autostart,
                    };
                return none;
            case UI_SYSTEM_FORCE_VGA:
                return (struct receiver_ui_event){
                    .action = UI_ACTION_FORCE_VGA,
                    .slot = !snapshot->force_vga,
                };
            case UI_SYSTEM_FAST_BOOT:
                return (struct receiver_ui_event){
                    .action = UI_ACTION_FAST_BOOT,
                    .slot = !snapshot->fast_boot,
                };
            case UI_SYSTEM_GAMES_VIEW: {
                unsigned next = ((unsigned)snapshot->default_games_layout + 1u) %
                                RECEIVER_GAMES_LAYOUT_COUNT;
                receiver_ui_set_games_layout(ui, (uint8_t)next);
                return (struct receiver_ui_event){
                    .action = UI_ACTION_GAMES_LAYOUT,
                    .slot = next,
                };
            }
            case UI_SYSTEM_EXIT_BIOS:
                ui->system_view = UI_SYSTEM_BIOS_CONFIRM;
                return none;
        }
        return none;
    }

    if(ui->system_view == UI_SYSTEM_TEXT_EDIT) {
        if(pressed & UI_B) {
            ui->system_view = UI_SYSTEM_OVERVIEW;
            ui->text_edit_error[0] = '\0';
            return none;
        }
        if(pressed & UI_START)
            return text_edit_commit(ui, busy);
        if(pressed & UI_PREV_TAB) {
            if(ui->text_edit_cursor > 0)
                --ui->text_edit_cursor;
            return none;
        }
        if(pressed & UI_NEXT_TAB) {
            if(ui->text_edit_cursor < ui->text_edit_len)
                ++ui->text_edit_cursor;
            return none;
        }
        if(pressed & UI_X) {
            text_edit_backspace(ui);
            return none;
        }
        if(pressed & UI_Y) {
            if(ui->text_edit_hostname)
                ui->osk_page = (ui->osk_page + 1) % 2;
            else
                text_edit_insert(ui, ' ');
            return none;
        }
        if(direction == UI_LEFT || direction == UI_RIGHT) {
            unsigned len = receiver_ui_osk_row_len(ui->text_edit_hostname, ui->osk_row);
            if(len)
                ui->osk_col = direction == UI_LEFT ? (ui->osk_col + len - 1) % len :
                                                     (ui->osk_col + 1) % len;
            return none;
        }
        if(direction == UI_UP || direction == UI_DOWN) {
            unsigned old_len = receiver_ui_osk_row_len(ui->text_edit_hostname, ui->osk_row);
            ui->osk_row = direction == UI_UP ? (ui->osk_row + 4) % 5 : (ui->osk_row + 1) % 5;
            unsigned new_len = receiver_ui_osk_row_len(ui->text_edit_hostname, ui->osk_row);
            if(old_len && new_len && old_len != new_len)
                ui->osk_col = (ui->osk_col * new_len) / old_len;
            if(ui->osk_col >= new_len && new_len)
                ui->osk_col = new_len - 1;
            return none;
        }
        if(pressed & UI_A) {
            if(ui->osk_row < 4) {
                const char *chars = osk_chars(ui->text_edit_hostname, ui->osk_page, ui->osk_row);
                if(ui->osk_col < strlen(chars))
                    text_edit_insert(ui, chars[ui->osk_col]);
                return none;
            }
            if(ui->text_edit_hostname) {
                switch(ui->osk_col) {
                    case 0: ui->osk_page = (ui->osk_page + 1) % 2; break;
                    case 1: text_edit_backspace(ui); break;
                    case 2: text_edit_clear(ui); break;
                    case 3: return text_edit_commit(ui, busy);
                }
            } else {
                switch(ui->osk_col) {
                    case 0: ui->osk_page = (ui->osk_page + 1) % 3; break;
                    case 1: text_edit_insert(ui, ' '); break;
                    case 2: text_edit_backspace(ui); break;
                    case 3: text_edit_clear(ui); break;
                    case 4: return text_edit_commit(ui, busy);
                }
            }
        }
        return none;
    }

    if(ui->system_view == UI_SYSTEM_CLOCK_EDIT) {
        if(pressed & UI_B)
            ui->system_view = UI_SYSTEM_OVERVIEW;
        else if((pressed & UI_A) && !busy) {
            ui->system_view = UI_SYSTEM_OVERVIEW;
            return (struct receiver_ui_event){
                .action = UI_ACTION_CLOCK_SET,
                .clock_time = ui->clock_edit,
            };
        } else if(direction == UI_LEFT)
            ui->clock_field = (ui->clock_field + 4) % 5;
        else if(direction == UI_RIGHT)
            ui->clock_field = (ui->clock_field + 1) % 5;
        else if(direction == UI_UP || direction == UI_DOWN)
            adjust_clock_field(&ui->clock_edit, ui->clock_field, direction == UI_UP ? 1 : -1);
        return none;
    }

    if(ui->system_view == UI_SYSTEM_LANGUAGE) {
        if(pressed & UI_B)
            ui->system_view = UI_SYSTEM_OVERVIEW;
        else if((pressed & UI_A) && !busy) {
            ui->system_view = UI_SYSTEM_OVERVIEW;
            return (struct receiver_ui_event){
                .action = UI_ACTION_SYSTEM_LANGUAGE,
                .slot = ui->language_selected,
            };
        } else if(direction == UI_UP || direction == UI_DOWN)
            ui->language_selected = (unsigned)navigate_list(ui->language_selected,
                RECEIVER_LANG_COUNT, RECEIVER_LANG_COUNT, direction);
        return none;
    }

    if(ui->system_view == UI_SYSTEM_BIOS_CONFIRM) {
        if(pressed & UI_B)
            ui->system_view = UI_SYSTEM_OVERVIEW;
        else if((pressed & UI_A) && !busy) {
            ui->system_view = UI_SYSTEM_OVERVIEW;
            return (struct receiver_ui_event){.action = UI_ACTION_EXIT_BIOS};
        }
        return none;
    }

    if(pressed & UI_X) {
        ui->system_view = UI_SYSTEM_OVERVIEW;
        return none;
    }
    if(pressed & UI_B) {
        ui->system_view = ui->system_view == UI_SYSTEM_ZONE_REGIONS ?
            UI_SYSTEM_OVERVIEW : UI_SYSTEM_ZONE_REGIONS;
        return none;
    }
    if(ui->system_view == UI_SYSTEM_ZONE_OFFSET) {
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
    if(ui->system_view == UI_SYSTEM_ZONE_REGIONS) {
        if(pressed & UI_A) {
            const struct receiver_ui_zone_group group = receiver_ui_zone_group(ui->zone_region);
            if(group.fixed) {
                ui->system_view = UI_SYSTEM_ZONE_OFFSET;
                if(!receiver_zone_fixed_minutes(current_zone(snapshot), &ui->zone_offset_minutes))
                    ui->zone_offset_minutes = 0;
                return none;
            }
            if(!group.count)
                return none;
            if(group.count == 1 && !strcmp(receiver_zone_name(group.first), "UTC"))
                return busy ? none : select_zone(ui, group.first);
            const size_t zone = current_zone(snapshot);
            ui->system_view = UI_SYSTEM_ZONE_CITIES;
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

static bool slot_present(const struct receiver_ui_slot *slot) {
    return slot && slot->scanned && slot->info.presence == TARGET_READY;
}

static bool slot_available(const struct receiver_ui_slot *slot) {
    return slot_present(slot) && slot->info.readable;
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
    if(ui->tab != UI_TAB_VMUS || ui->vmu_pending != UI_ACTION_NONE)
        return false;
    if(ui->vmu_view == UI_VMU_GRID || ui->vmu_view == UI_VMU_DESTINATION)
        return ui->vmu_grid_animating;
    const struct target_file_details *details = &ui->vmu_details;
    return (ui->vmu_view == UI_VMU_DETAILS || ui->vmu_view == UI_VMU_HEADER) &&
           ui->vmu_details_available && details->has_header && details->has_icon &&
           details->icon_count >= 2 && details->icon_count <= 3 &&
           details->icon_anim_speed > 0;
}

static void update_vmu_icon_animation(struct receiver_ui *ui, uint64_t now_ms,
                                      const struct receiver_ui_snapshot *snapshot) {
    if(ui->tab == UI_TAB_VMUS &&
       (ui->vmu_view == UI_VMU_GRID || ui->vmu_view == UI_VMU_DESTINATION) &&
       snapshot) {
        bool any = false;
        for(unsigned i = 0; i < 8; ++i) {
            const struct receiver_ui_slot *slot = &snapshot->slots[i / 2][i % 2];
            if(slot->scanned && slot->info.readable &&
               slot->info.game_icon_count >= 2 && slot->info.game_icon_count <= 3 &&
               slot->info.game_icon_anim_speed > 0) {
                any = true;
                break;
            }
        }
        ui->vmu_grid_animating = any;
        if(!any) {
            memset(ui->vmu_grid_frames, 0, sizeof(ui->vmu_grid_frames));
            ui->vmu_grid_animation_started = false;
            return;
        }
        if(!ui->vmu_grid_animation_started) {
            ui->vmu_grid_started_at = now_ms;
            ui->vmu_grid_animation_started = true;
        }
        uint64_t elapsed = now_ms - ui->vmu_grid_started_at;
        uint64_t ticks = elapsed / 1000 * 30 + elapsed % 1000 * 30 / 1000;
        for(unsigned i = 0; i < 8; ++i) {
            const struct receiver_ui_slot *slot = &snapshot->slots[i / 2][i % 2];
            if(slot->scanned && slot->info.readable &&
               slot->info.game_icon_count >= 2 && slot->info.game_icon_count <= 3 &&
               slot->info.game_icon_anim_speed > 0)
                ui->vmu_grid_frames[i] = (unsigned)(ticks / slot->info.game_icon_anim_speed %
                                                    slot->info.game_icon_count);
            else
                ui->vmu_grid_frames[i] = 0;
        }
        return;
    }
    ui->vmu_grid_animating = false;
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
    if(ui->vmu_view == UI_VMU_FORMAT_CONFIRM) {
        if(source->info.generation != ui->vmu_format_generation ||
           (source->scanned && !slot_present(source))) {
            ui->vmu_view = UI_VMU_GRID;
            vmu_notice(ui, "The selected VMU changed. Select it again to format.");
            return true;
        }
        return false;
    }
    if(ui->vmu_view == UI_VMU_CUSTOMIZE) {
        if(source->info.generation != ui->vmu_customize_generation ||
           (source->scanned && !slot_available(source))) {
            ui->vmu_view = UI_VMU_GRID;
            vmu_notice(ui, "The selected VMU changed. Select it again to customize.");
            return true;
        }
        return false;
    }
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
                vmu_notice(ui, slot_present(source) ?
                    "VMU is unreadable. Press X to format it." :
                    "Select a readable VMU to browse its files.");
            }
            else if((pressed & UI_X) && !busy && snapshot) {
                if(slot_present(source)) {
                    ui->vmu_format_generation = source->info.generation;
                    ui->vmu_view = UI_VMU_FORMAT_CONFIRM;
                    vmu_notice(ui, NULL);
                } else {
                    vmu_notice(ui, "Select a connected VMU to format.");
                }
            }
            else if((pressed & UI_Y) && !busy && snapshot) {
                if(slot_available(source)) {
                    ui->vmu_customize_generation = source->info.generation;
                    ui->vmu_customize_appearance = source->info.appearance;
                    if(ui->vmu_customize_appearance.icon_shape >= TARGET_ICON_SHAPES)
                        ui->vmu_customize_appearance.icon_shape = 0;
                    ui->vmu_customize_has_icondata = source->info.has_icondata;
                    ui->vmu_customize_clear_icondata = false;
                    ui->vmu_customize_row = 0;
                    ui->vmu_view = UI_VMU_CUSTOMIZE;
                    vmu_notice(ui, NULL);
                } else {
                    vmu_notice(ui, slot_present(source) ?
                        "VMU is unreadable. Press X to format it." :
                        "Select a readable VMU to customize.");
                }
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
        case UI_VMU_FORMAT_CONFIRM:
            if(pressed & UI_B)
                ui->vmu_view = UI_VMU_GRID;
            else if((pressed & UI_A) && !busy && slot_present(source) &&
                    source->info.generation == ui->vmu_format_generation)
                return vmu_request(ui, UI_ACTION_VMU_FORMAT, ui->vmu_format_generation);
            break;
        case UI_VMU_CUSTOMIZE: {
            unsigned rows = ui->vmu_customize_has_icondata ? 7 : 6;
            struct target_appearance *app = &ui->vmu_customize_appearance;
            if(pressed & UI_B) {
                ui->vmu_view = UI_VMU_GRID;
                vmu_notice(ui, NULL);
            }
            else if((pressed & UI_A) && !busy && slot_available(source) &&
                    source->info.generation == ui->vmu_customize_generation) {
                struct receiver_ui_event event =
                    vmu_request(ui, UI_ACTION_VMU_APPEARANCE, ui->vmu_customize_generation);
                event.appearance = *app;
                event.clear_icondata = ui->vmu_customize_has_icondata &&
                                       ui->vmu_customize_clear_icondata;
                return event;
            }
            else if(direction == UI_UP)
                ui->vmu_customize_row = ui->vmu_customize_row ? ui->vmu_customize_row - 1 : rows - 1;
            else if(direction == UI_DOWN)
                ui->vmu_customize_row = (ui->vmu_customize_row + 1) % rows;
            else if(ui->vmu_customize_row == 0 && (pressed & (UI_X | UI_Y))) {
                int step = (pressed & UI_X) ? -10 : 10;
                app->icon_shape = (uint8_t)(((int)app->icon_shape + step + TARGET_ICON_SHAPES) %
                                            TARGET_ICON_SHAPES);
            }
            else if(direction == UI_LEFT || direction == UI_RIGHT) {
                int delta = direction == UI_RIGHT ? 1 : -1;
                if(ui->vmu_customize_row == 0) {
                    app->icon_shape = (uint8_t)(((int)app->icon_shape + delta + TARGET_ICON_SHAPES) %
                                                TARGET_ICON_SHAPES);
                } else if(ui->vmu_customize_row == 1) {
                    size_t count = receiver_ui_vmu_preset_count();
                    int match = receiver_ui_vmu_preset_match(app);
                    size_t next = match < 0 ? (delta > 0 ? 1u : 0u) :
                        (delta > 0 ? ((size_t)match + 1) % count : ((size_t)match + count - 1) % count);
                    struct receiver_ui_color_preset p = receiver_ui_vmu_preset(next);
                    app->use_custom_color = p.use_custom_color;
                    app->red = p.red;
                    app->green = p.green;
                    app->blue = p.blue;
                    app->alpha = p.alpha;
                } else if(ui->vmu_customize_row >= 2 && ui->vmu_customize_row <= 5) {
                    if(!app->use_custom_color) {
                        app->use_custom_color = true;
                        app->red = 0;
                        app->green = 0;
                        app->blue = 0;
                        app->alpha = 220;
                    }
                    uint8_t *channel = ui->vmu_customize_row == 2 ? &app->red :
                                       ui->vmu_customize_row == 3 ? &app->green :
                                       ui->vmu_customize_row == 4 ? &app->blue : &app->alpha;
                    int value = (int)*channel + delta * 15;
                    if(value < 0)
                        value = 0;
                    if(value > 255)
                        value = 255;
                    *channel = (uint8_t)value;
                } else if(ui->vmu_customize_row == 6) {
                    ui->vmu_customize_clear_icondata = !ui->vmu_customize_clear_icondata;
                }
            }
            break;
        }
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

    if(action == UI_ACTION_VMU_FORMAT || action == UI_ACTION_VMU_APPEARANCE) {
        close_vmu(ui);
        vmu_notice(ui, action == UI_ACTION_VMU_APPEARANCE && success ? NULL : message);
        return;
    }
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

bool receiver_ui_selected_game(const struct receiver_ui *ui, size_t *game_index) {
    if(!ui || ui->tab != UI_TAB_GAMES || ui->games_view == UI_GAMES_COLLECTIONS ||
       !ui->visible_count || ui->selected >= ui->visible_count)
        return false;
    if(game_index)
        *game_index = ui->visible[ui->selected];
    return true;
}

size_t receiver_ui_visible_grid_games(const struct receiver_ui *ui,
                                      uint16_t out[RECEIVER_UI_GRID_VISIBLE]) {
    if(!ui || !out || ui->tab != UI_TAB_GAMES ||
       ui->games_view == UI_GAMES_COLLECTIONS ||
       !ui->visible_count)
        return 0;
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_GRID) {
        size_t n = 0;
        for(size_t i = 0; i < RECEIVER_UI_GRID_VISIBLE && ui->scroll + i < ui->visible_count; ++i)
            out[n++] = ui->visible[ui->scroll + i];
        return n;
    }
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_LARGE) {
        size_t n = 0;
        for(size_t i = 0; i < RECEIVER_UI_LARGE_VISIBLE && ui->scroll + i < ui->visible_count; ++i)
            out[n++] = ui->visible[ui->scroll + i];
        return n;
    }
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL) {
        if(ui->selected >= ui->visible_count)
            return 0;
        size_t n = 0;
        out[n++] = ui->visible[ui->selected];
        if(ui->visible_count > 1) {
            size_t prev = ui->selected ? ui->selected - 1 : ui->visible_count - 1;
            out[n++] = ui->visible[prev];
        }
        if(ui->visible_count > 2) {
            size_t next = (ui->selected + 1) % ui->visible_count;
            out[n++] = ui->visible[next];
        }
        return n;
    }
    return 0;
}

static void apply_filter_in_options(struct receiver_ui *ui, size_t filter) {
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    ui->filter = filter;
    ui->games_options_parent = filter == UI_FILTER_ALL ? UI_GAMES_LIST : UI_GAMES_COLLECTION;
    ui->selected = 0;
    ui->scroll = 0;
    ui->launch_vga_override = GDEMU_FORCE_VGA_DEFAULT;
    ui->launch_fast_boot_override = GDEMU_FAST_BOOT_DEFAULT;
    ui->visible_count = 0;
    for(size_t i = 0; i < count; ++i)
        if(game_matches(&games[i], filter))
            ui->visible[ui->visible_count++] = (uint16_t)i;
    sort_visible(ui, false);
    sync_jump_selection(ui);
    if(!ui->visible_count && ui->games_options_row >= 4)
        ui->games_options_row = 3;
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

    bool editing_text = ui->tab == UI_TAB_SYSTEM && ui->system_view == UI_SYSTEM_TEXT_EDIT;
    unsigned tab_mask = ui->tab == UI_TAB_GAMES ?
        (UI_PREV_TAB | UI_NEXT_TAB) : (UI_PREV_TAB | UI_NEXT_TAB | UI_START);
    if(!editing_text && (pressed & tab_mask)) {
        switch_tab(ui, (pressed & UI_PREV_TAB) != 0);
        update_vmu_icon_animation(ui, now_ms, snapshot);
        return event;
    }

    if(ui->tab == UI_TAB_GAMES) {
        if(ui->games_view == UI_GAMES_OPTIONS) {
            unsigned rows = ui->visible_count ? 6u : 4u;
            if(pressed & (UI_B | UI_START)) {
                ui->games_view = ui->games_options_parent;
            }
            else if(direction == UI_UP) {
                ui->games_options_row = ui->games_options_row ?
                    ui->games_options_row - 1u : rows - 1u;
            }
            else if(direction == UI_DOWN) {
                ui->games_options_row = (ui->games_options_row + 1u) % rows;
            }
            else if(ui->games_options_row == 0) {
                struct receiver_ui_jump_group groups[RECEIVER_UI_JUMP_MAX];
                size_t n = receiver_ui_jump_groups(ui, groups, RECEIVER_UI_JUMP_MAX);
                if(n > 0) {
                    if(ui->jump_selected >= n)
                        ui->jump_selected = 0;
                    if(direction == UI_LEFT)
                        ui->jump_selected = ui->jump_selected ? ui->jump_selected - 1 : n - 1;
                    else if(direction == UI_RIGHT)
                        ui->jump_selected = (ui->jump_selected + 1) % n;
                    else if(pressed & UI_A) {
                        size_t next = groups[ui->jump_selected].first;
                        if(next != ui->selected) {
                            ui->launch_vga_override = GDEMU_FORCE_VGA_DEFAULT;
                            ui->launch_fast_boot_override = GDEMU_FAST_BOOT_DEFAULT;
                        }
                        ui->selected = next;
                        scroll_games_to_selection(ui);
                        ui->games_view = ui->games_options_parent;
                    }
                }
            }
            else if(ui->games_options_row == 1) {
                if(direction == UI_LEFT) {
                    uint8_t next = (uint8_t)((ui->games_layout + RECEIVER_GAMES_LAYOUT_COUNT - 1u) %
                                             RECEIVER_GAMES_LAYOUT_COUNT);
                    receiver_ui_set_games_layout(ui, next);
                }
                else if(direction == UI_RIGHT || (pressed & UI_A)) {
                    uint8_t next = (uint8_t)((ui->games_layout + 1u) % RECEIVER_GAMES_LAYOUT_COUNT);
                    receiver_ui_set_games_layout(ui, next);
                }
            }
            else if(ui->games_options_row == 2) {
                if(direction == UI_LEFT) {
                    ui->game_sort = (uint8_t)((ui->game_sort + UI_SORT_COUNT - 1u) % UI_SORT_COUNT);
                    sort_visible(ui, true);
                    sync_jump_selection(ui);
                }
                else if(direction == UI_RIGHT || (pressed & UI_A)) {
                    ui->game_sort = (uint8_t)((ui->game_sort + 1u) % UI_SORT_COUNT);
                    sort_visible(ui, true);
                    sync_jump_selection(ui);
                }
            }
            else if(ui->games_options_row == 3) {
                size_t fc = receiver_ui_filter_count();
                if(direction == UI_LEFT && fc > 0)
                    apply_filter_in_options(ui, ui->filter ? ui->filter - 1 : fc - 1);
                else if(direction == UI_RIGHT && fc > 0)
                    apply_filter_in_options(ui, (ui->filter + 1) % fc);
                else if(pressed & UI_A)
                    open_collections(ui);
            }
            else if(ui->games_options_row == 4) {
                /* Cycle: Default (0) -> Force On (2) -> Force Off (1) -> Default (0) */
                if(direction == UI_RIGHT || (pressed & UI_A)) {
                    ui->launch_vga_override = ui->launch_vga_override == GDEMU_FORCE_VGA_DEFAULT ?
                        GDEMU_FORCE_VGA_ON :
                        ui->launch_vga_override == GDEMU_FORCE_VGA_ON ?
                        GDEMU_FORCE_VGA_OFF : GDEMU_FORCE_VGA_DEFAULT;
                }
                else if(direction == UI_LEFT) {
                    ui->launch_vga_override = ui->launch_vga_override == GDEMU_FORCE_VGA_DEFAULT ?
                        GDEMU_FORCE_VGA_OFF :
                        ui->launch_vga_override == GDEMU_FORCE_VGA_OFF ?
                        GDEMU_FORCE_VGA_ON : GDEMU_FORCE_VGA_DEFAULT;
                }
            }
            else if(ui->games_options_row == 5) {
                /* Cycle: Default (0) -> Force On (2) -> Force Off (1) -> Default (0) */
                if(direction == UI_RIGHT || (pressed & UI_A)) {
                    ui->launch_fast_boot_override = ui->launch_fast_boot_override == GDEMU_FAST_BOOT_DEFAULT ?
                        GDEMU_FAST_BOOT_ON :
                        ui->launch_fast_boot_override == GDEMU_FAST_BOOT_ON ?
                        GDEMU_FAST_BOOT_OFF : GDEMU_FAST_BOOT_DEFAULT;
                }
                else if(direction == UI_LEFT) {
                    ui->launch_fast_boot_override = ui->launch_fast_boot_override == GDEMU_FAST_BOOT_DEFAULT ?
                        GDEMU_FAST_BOOT_OFF :
                        ui->launch_fast_boot_override == GDEMU_FAST_BOOT_OFF ?
                        GDEMU_FAST_BOOT_ON : GDEMU_FAST_BOOT_DEFAULT;
                }
            }
        }
        else if(ui->games_view == UI_GAMES_DISC_PICKER) {
            size_t count;
            const struct gdemu_game *games = gdemu_games(&count);
            if(!ui->visible_count || ui->selected >= ui->visible_count ||
               ui->visible[ui->selected] >= count) {
                ui->games_view = ui->games_disc_parent;
            }
            else {
                const struct gdemu_game *game = &games[ui->visible[ui->selected]];
                size_t disc_count = gdemu_game_disc_count(game);
                if(pressed & UI_B)
                    ui->games_view = ui->games_disc_parent;
                else if(direction) {
                    ui->disc_selected = navigate_list(ui->disc_selected, disc_count,
                                                      RECEIVER_UI_DISC_ROWS, direction);
                    ui->disc_scroll = scroll_to_selection(ui->disc_scroll, ui->disc_selected,
                                                          disc_count, RECEIVER_UI_DISC_ROWS);
                }
                else if((pressed & UI_A) && !busy && ui->disc_selected < disc_count) {
                    event.action = UI_ACTION_LAUNCH;
                    event.slot = gdemu_game_disc_slot(game, ui->disc_selected);
                    event.vga_override = ui->launch_vga_override;
                    event.fast_boot_override = ui->launch_fast_boot_override;
                }
            }
        }
        else if(pressed & UI_X) {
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
                size_t count = receiver_ui_filter_count();
                ui->filter_selected = navigate_list(ui->filter_selected, count,
                                                    RECEIVER_UI_FILTER_ROWS, direction);
                ui->filter_scroll = scroll_to_selection(ui->filter_scroll,
                    ui->filter_selected, count, RECEIVER_UI_FILTER_ROWS);
            }
        }
        else if(pressed & UI_START) {
            ui->games_options_parent = ui->games_view;
            ui->games_view = UI_GAMES_OPTIONS;
            ui->games_options_row = ui->visible_count ? 0u : 1u;
            sync_jump_selection(ui);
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
            size_t next;
            if(ui->games_layout == RECEIVER_GAMES_LAYOUT_GRID)
                next = navigate_games_grid_cols(ui->selected, ui->visible_count,
                                                RECEIVER_UI_GRID_COLS, direction);
            else if(ui->games_layout == RECEIVER_GAMES_LAYOUT_LARGE)
                next = navigate_games_grid_cols(ui->selected, ui->visible_count,
                                                RECEIVER_UI_LARGE_COLS, direction);
            else if(ui->games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL)
                next = navigate_games_carousel(ui->selected, ui->visible_count, direction);
            else if(ui->games_layout == RECEIVER_GAMES_LAYOUT_COMPACT)
                next = navigate_list(ui->selected, ui->visible_count,
                                     RECEIVER_UI_COMPACT_ROWS, direction);
            else
                next = navigate_list(ui->selected, ui->visible_count,
                                     RECEIVER_UI_GAME_ROWS, direction);
            if(next != ui->selected) {
                ui->launch_vga_override = GDEMU_FORCE_VGA_DEFAULT;
                ui->launch_fast_boot_override = GDEMU_FAST_BOOT_DEFAULT;
            }
            ui->selected = next;
            scroll_games_to_selection(ui);
        }
        else if((pressed & UI_A) && ui->visible_count && !busy) {
            size_t count;
            const struct gdemu_game *games = gdemu_games(&count);
            const struct gdemu_game *game = &games[ui->visible[ui->selected]];
            if(gdemu_game_disc_count(game) > 1) {
                ui->games_disc_parent = ui->games_view;
                ui->games_view = UI_GAMES_DISC_PICKER;
                ui->disc_selected = 0;
                ui->disc_scroll = 0;
            }
            else {
                event.action = UI_ACTION_LAUNCH;
                event.slot = game->slot;
                event.vga_override = ui->launch_vga_override;
                event.fast_boot_override = ui->launch_fast_boot_override;
            }
        }
    }
    else if(ui->tab == UI_TAB_VMUS) {
        event = update_vmus(ui, pressed, direction, busy, snapshot);
        update_vmu_icon_animation(ui, now_ms, snapshot);
    }
    else if(ui->tab == UI_TAB_CONNECTION)
        event = update_connection(pressed, waiting_to_dial, busy);
    else if(ui->tab == UI_TAB_SYSTEM)
        event = update_system(ui, pressed, direction, busy, snapshot);

    return event;
}
