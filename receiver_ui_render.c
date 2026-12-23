#include "receiver_ui.h"
#include "receiver_font.h"
#include "receiver_timezones.h"

#include <dc/sq.h>
#include <dc/video.h>
#include <stdio.h>
#include <string.h>

enum { WIDTH = 640, HEIGHT = 480, LEFT = 32, RIGHT = 608, STATUS_TOP = 423 };
#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

static const uint16_t background = RGB(21, 27, 38);
static const uint16_t panel = RGB(31, 40, 55);
static const uint16_t border = RGB(48, 61, 79);
static const uint16_t selection = RGB(39, 71, 106);
static const uint16_t accent = RGB(113, 187, 250);
static const uint16_t primary = RGB(234, 240, 248);
static const uint16_t muted = RGB(165, 182, 203);
static const uint16_t green = RGB(120, 214, 168);
static const uint16_t amber = RGB(237, 192, 114);

static uint16_t framebuffer[WIDTH * HEIGHT] __attribute__((aligned(32)));
static struct receiver_ui last_ui;
static struct receiver_ui_snapshot last_snapshot;
static bool frame_valid;

/* The back buffer is ordinary RAM so antialiased glyphs can read their
   underlying colors cheaply. A store-queue copy presents the finished frame. */
static void box(int x, int y, int w, int h, uint16_t color) {
    for(int row = y; row < y + h; ++row) {
        uint16_t *p = framebuffer + row * WIDTH + x;
        for(int col = 0; col < w; ++col)
            p[col] = color;
    }
}

static void rounded_box(int x, int y, int w, int h, uint16_t color) {
    box(x + 3, y, w - 6, 1, color);
    box(x + 1, y + 1, w - 2, 2, color);
    box(x, y + 3, w, h - 6, color);
    box(x + 1, y + h - 3, w - 2, 2, color);
    box(x + 3, y + h - 1, w - 6, 1, color);
}

static void card(int x, int y, int w, int h, bool focused) {
    rounded_box(x, y, w, h, focused ? accent : border);
    rounded_box(x + 1, y + 1, w - 2, h - 2, panel);
}

static void text_at(int x, int y, int width, enum receiver_font_size size,
                    uint16_t color, const char *text) {
    receiver_font_text(framebuffer, x, y, width, size, color, text);
}

static void text_center(int x, int y, int width, enum receiver_font_size size,
                        uint16_t color, const char *text) {
    int measured = receiver_font_width(size, text);
    int offset = measured < width ? (width - measured) / 2 : 0;
    text_at(x + offset, y, width - offset, size, color, text);
}

static void text_right(int x, int y, int width, enum receiver_font_size size,
                       uint16_t color, const char *text) {
    int measured = receiver_font_width(size, text);
    int offset = measured < width ? width - measured : 0;
    text_at(x + offset, y, width - offset, size, color, text);
}

/* Split at a whole UTF-8 character, preferring the last available space.
   The font takes care of clipping the final line if a title is very long. */
static unsigned text_wrap(int x, int y, int width, unsigned rows,
                          enum receiver_font_size size, uint16_t color, const char *text) {
    const int line_height = size == UI_FONT_TITLE ? 30 : size == UI_FONT_BODY ? 22 : 18;
    unsigned row = 0;
    while(*text && row < rows) {
        if(row + 1 == rows) {
            text_at(x, y + (int)row * line_height, width, size, color, text);
            return row + 1;
        }

        char line[128];
        size_t len = 0, last_space = 0;
        while(text[len] && len < sizeof(line) - 1) {
            size_t next = len + 1;
            while(((unsigned char)text[next] & 0xc0) == 0x80)
                ++next;
            if(next >= sizeof(line))
                break;
            memcpy(line + len, text + len, next - len);
            line[next] = '\0';
            if(receiver_font_width(size, line) > width)
                break;
            if(text[len] == ' ')
                last_space = len;
            len = next;
        }
        if(text[len] && last_space)
            len = last_space;
        if(!len)
            break;
        line[len] = '\0';
        text_at(x, y + (int)row * line_height, width, size, color, line);
        text += len;
        while(*text == ' ')
            ++text;
        ++row;
    }
    return row;
}

static void present(void) {
    sq_cpy(vram_s, framebuffer, sizeof(framebuffer));
    vid_waitvbl();
    vid_flip(-1);
}

static void header(const struct receiver_ui_snapshot *snapshot) {
    text_at(LEFT, 21, 300, UI_FONT_TITLE, primary, "DreamPilot");

    bool connected = snapshot->has_address && (!snapshot->modem || snapshot->modem_connected);
    const char *label = connected ? snapshot->ip :
        snapshot->serial ? "Serial ready" : "Offline";
    text_right(337, 31, RIGHT - 112 - 337, UI_FONT_SMALL,
               connected || snapshot->serial ? green : muted, label);
    rounded_box(RIGHT - 104, 36, 8, 8, connected || snapshot->serial ? green : muted);
    box(RIGHT - 87, 23, 1, 29, border);
    text_right(RIGHT - 80, 25, 80, UI_FONT_BODY, primary,
               snapshot->clock[0] ? snapshot->clock : "--:--");
}

static void tab_bar(const struct receiver_ui *ui) {
    static const char *const labels[] = {"Games", "VMUs", "Connection"};
    int tab_x = LEFT + 36;
    rounded_box(LEFT, 63, 28, 32, panel);
    text_center(LEFT, 68, 28, UI_FONT_SMALL, muted, "L");
    unsigned first = ui->has_games ? UI_TAB_GAMES : UI_TAB_VMUS;
    int span = (RIGHT - LEFT - 72 + 6) / (3 - (int)first);
    int tab_width = span - 6;
    for(unsigned i = first; i < 3; ++i) {
        int x = tab_x + (int)(i - first) * span;
        bool active = i == (unsigned)ui->tab;
        if(active) {
            rounded_box(x, 62, tab_width, 34, selection);
            box(x + 5, 92, tab_width - 10, 3, accent);
        }
        text_center(x, 66, tab_width, UI_FONT_BODY, active ? primary : muted, labels[i]);
    }
    rounded_box(RIGHT - 28, 63, 28, 32, panel);
    text_center(RIGHT - 28, 68, 28, UI_FONT_SMALL, muted, "R");
    box(LEFT, 103, RIGHT - LEFT, 1, border);
}

static void scrollbar(int x, int y, int h, size_t scroll, size_t count, size_t visible) {
    if(count <= visible)
        return;

    int thumb = h * (int)visible / (int)count;
    if(thumb < 14)
        thumb = 14;
    int top = y + (h - thumb) * (int)scroll / (int)(count - visible);
    box(x, y, 3, h, border);
    rounded_box(x - 2, top, 7, thumb, muted);
}

/* A simple rasterized favorite star. */
static void star(int x, int y, uint16_t color) {
    static const uint16_t rows[13] = {
        0x0040, 0x0040, 0x00e0, 0x00e0, 0x1fff, 0x0ffe, 0x07fc,
        0x03f8, 0x03f8, 0x07fc, 0x076c, 0x060c, 0x0404
    };
    for(int row = 0; row < 13; ++row)
        for(int col = 0; col < 13; ++col)
            if(rows[row] & (1u << (12 - col)))
                framebuffer[(y + row) * WIDTH + x + col] = color;
}

static void draw_filters(const struct receiver_ui *ui) {
    const size_t count = UI_FILTER_COLLECTION + gdemu_collection_count();
    const int x = LEFT;
    const int w = RIGHT - LEFT;
    card(x, 114, w, 278, false);
    text_at(x + 14, 120, w - 28, UI_FONT_BODY, primary, "Collections");
    box(x + 8, 147, w - 16, 1, border);

    for(size_t row = 0; row < RECEIVER_UI_FILTER_ROWS && ui->filter_scroll + row < count; ++row) {
        size_t index = ui->filter_scroll + row;
        int y = 150 + (int)row * 29;
        bool active = index == ui->filter_selected;
        if(active) {
            rounded_box(x + 6, y, w - 22, 27, selection);
            box(x + 6, y + 4, 3, 19, accent);
        }
        text_at(x + 16, y + 1, w - 134, UI_FONT_BODY, active ? primary : muted,
                receiver_ui_filter_name(index));
        if(index == ui->filter)
            text_right(RIGHT - 104, y + 3, 76, UI_FONT_SMALL, accent, "Current");
    }
    scrollbar(RIGHT - 11, 151, 231, ui->filter_scroll, count, RECEIVER_UI_FILTER_ROWS);
}

static void game_details(const struct gdemu_game *game) {
    const int x = 402, w = RIGHT - x;
    card(x, 114, w, 278, false);
    text_at(x + 13, 123, w - 26, UI_FONT_SMALL, muted, "SELECTED GAME");
    if(!game) {
        text_wrap(x + 13, 168, w - 26, 3, UI_FONT_BODY, muted, "No game selected");
        return;
    }
    unsigned rows = text_wrap(x + 13, 149, w - 26, 5, UI_FONT_BODY, primary, game->title);
    int y = 149 + (int)rows * 22 + 12;
    char slot[24];
    snprintf(slot, sizeof(slot), "SD slot %02u", (unsigned)game->slot);
    text_at(x + 13, y, w - 26, UI_FONT_SMALL, muted, slot);
    if(game->favorite) {
        star(x + 14, y + 24, amber);
        text_at(x + 33, y + 19, w - 44, UI_FONT_SMALL, amber, "Favorite");
        y += 21;
    }

    y += 30;
    if(game->collection_count) {
        box(x + 13, y - 5, w - 26, 1, border);
        text_at(x + 13, y, w - 26, UI_FONT_SMALL, muted, "Collections");
        y += 22;
        for(size_t i = 0; i < game->collection_count && y + 20 <= 385; ++i) {
            char more[25];
            size_t remaining = game->collection_count - i;
            const char *name = gdemu_collection_name(game->collections[i]);
            if(remaining > 1 && y + 40 > 385) {
                snprintf(more, sizeof(more), "+%u more", (unsigned)remaining);
                name = more;
            }
            text_at(x + 13, y, w - 26, UI_FONT_SMALL, primary, name);
            y += 19;
        }
    }
}

static void draw_games(const struct receiver_ui *ui) {
    if(ui->games_view == UI_GAMES_COLLECTIONS) {
        draw_filters(ui);
        return;
    }

    const int w = 358;
    card(LEFT, 114, w, 278, false);
    char count_string[24];
    snprintf(count_string, sizeof(count_string), "%u game%s", (unsigned)ui->visible_count,
             ui->visible_count == 1 ? "" : "s");
    const char *filter_name = receiver_ui_filter_name(ui->filter);
    char breadcrumb[GDEMU_TITLE_SIZE + 16];
    if(ui->games_view == UI_GAMES_COLLECTION) {
        snprintf(breadcrumb, sizeof(breadcrumb), "Collections / %s", filter_name);
        filter_name = breadcrumb;
    }
    text_at(LEFT + 13, 120, w - 108, UI_FONT_BODY, primary, filter_name);
    text_right(LEFT + w - 97, 124, 82, UI_FONT_SMALL, muted, count_string);
    box(LEFT + 8, 148, w - 16, 1, border);

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    const struct gdemu_game *selected = NULL;
    if(!ui->visible_count) {
        const char *error = gdemu_catalog_error();
        text_wrap(LEFT + 15, 173, w - 30, 5, UI_FONT_BODY, muted,
                  error ? error : "No games in this collection.");
    }

    for(size_t row = 0; row < RECEIVER_UI_GAME_ROWS && ui->scroll + row < ui->visible_count; ++row) {
        size_t index = ui->scroll + row;
        if(ui->visible[index] >= count)
            continue;
        const struct gdemu_game *game = &games[ui->visible[index]];
        const int y = 151 + (int)row * 32;
        bool active = index == ui->selected;
        if(active) {
            selected = game;
            rounded_box(LEFT + 6, y, w - 22, 30, selection);
            box(LEFT + 6, y + 4, 3, 22, accent);
        }
        char slot[12];
        snprintf(slot, sizeof(slot), "%02u", (unsigned)game->slot);
        text_right(LEFT + 13, y + 5, 38, UI_FONT_SMALL, muted, slot);
        text_at(LEFT + 61, y + 2, w - 101, UI_FONT_BODY, active ? primary : muted, game->title);
        if(game->favorite)
            star(LEFT + w - 35, y + 8, amber);
    }
    scrollbar(LEFT + w - 11, 151, 222, ui->scroll, ui->visible_count, RECEIVER_UI_GAME_ROWS);
    game_details(selected);
}

/* A small VMU shape indicates the presence/readability state of this slot. */
static void vmu_icon(int x, int y, uint16_t color) {
    box(x + 6, y, 15, 4, color);
    rounded_box(x, y + 3, 27, 37, color);
    rounded_box(x + 2, y + 5, 23, 33, panel);
    box(x + 5, y + 8, 17, 13, color);
    box(x + 7, y + 10, 13, 9, panel);
    box(x + 7, y + 25, 3, 9, color);
    box(x + 4, y + 28, 9, 3, color);
    box(x + 18, y + 27, 4, 4, color);
}

static void slot_label(char label[3], unsigned index) {
    label[0] = (char)('A' + index / 2);
    label[1] = (char)('1' + index % 2);
    label[2] = '\0';
}

static void vmu_card(const struct receiver_ui_slot *slot, unsigned index, bool selected,
                     bool source, int x, int y, int h) {
    const int w = 282;
    const char *detail = "Scanning...";
    const char *title = "Checking VMU";
    uint16_t indicator = muted;
    char capacity[40];
    if(slot->scanned) {
        const struct target_info *info = &slot->info;
        if(info->presence == TARGET_NO_CONTROLLER) {
            title = "No controller";
            detail = " ";
        } else if(info->presence == TARGET_NO_VMU) {
            title = "No VMU";
            detail = " ";
        } else if(!info->readable) {
            title = "VMU unreadable";
            detail = "Check card";
            indicator = amber;
        } else {
            title = info->title[0] ? info->title :
                    info->game[0] ? info->game : "No game installed";
            detail = "VMU ready";
            if(info->capacity_known) {
                snprintf(capacity, sizeof(capacity), "%u / %u blocks free",
                         info->free_blocks, info->total_blocks);
                detail = capacity;
            }
            indicator = green;
        }
    }
    if(source) {
        detail = "Source VMU";
        indicator = amber;
    }
    card(x, y, w, h, selected);
    vmu_icon(x + 11, y + (h - 40) / 2, indicator);
    char label[3];
    slot_label(label, index);
    text_at(x + 48, y + 4, 34, UI_FONT_BODY, primary, label);
    text_at(x + 85, y + 8, w - 97, UI_FONT_SMALL, indicator, detail);
    text_at(x + 48, y + h - 33, w - 60, UI_FONT_BODY,
            slot->scanned && slot->info.presence == TARGET_READY ? primary : muted, title);
}

static const char *operation_name(enum target_operation op) {
    switch(op) {
        case TARGET_COPY: return "Copy";
        case TARGET_MOVE: return "Move";
        case TARGET_DELETE: return "Delete";
    }
    return "Manage";
}

static void draw_vmu_grid(const struct receiver_ui *ui,
                          const struct receiver_ui_snapshot *snapshot, bool destination) {
    int top = 116, pitch = 69, height = 62;
    unsigned selected = ui->vmu_selected;
    if(destination) {
        top = 148;
        pitch = 61;
        height = 56;
        selected = ui->vmu_destination;
        char source[3], heading[80], blocks[40];
        slot_label(source, ui->vmu_selected);
        snprintf(heading, sizeof(heading), "%s from %s / Choose destination",
                 operation_name(ui->vmu_operation), source);
        snprintf(blocks, sizeof(blocks), "%u blocks", (unsigned)ui->vmu_action_blocks);
        text_at(LEFT + 1, 117, 432, UI_FONT_BODY, primary, heading);
        text_right(RIGHT - 139, 124, 136, UI_FONT_SMALL, muted, blocks);
    }
    for(unsigned port = 0; port < 4; ++port)
        for(unsigned slot = 0; slot < 2; ++slot) {
            unsigned index = port * 2 + slot;
            vmu_card(&snapshot->slots[port][slot], index, selected == index,
                     destination && ui->vmu_selected == index,
                     LEFT + (int)slot * 294, top + (int)port * pitch, height);
        }
}

static const char *file_type(const struct target_file *file) {
    return file->type == TARGET_GAME_FILE ? "Game" :
           file->type == TARGET_DATA_FILE ? "Data" : "Other";
}

static const char *modified_time(const struct target_file *file) {
    return file->modified[0] ? file->modified : "Unknown";
}

static void checkbox(int x, int y, bool checked, uint16_t color) {
    rounded_box(x, y, 16, 16, checked ? color : muted);
    rounded_box(x + 1, y + 1, 14, 14, panel);
    if(checked) {
        for(int i = 0; i < 4; ++i)
            box(x + 3 + i, y + 7 + i, 2, 2, color);
        for(int i = 0; i < 7; ++i)
            box(x + 6 + i, y + 10 - i, 2, 2, color);
    }
}

static void draw_vmu_files(const struct receiver_ui *ui) {
    const struct target_catalog *catalog = &ui->vmu_catalog;
    const int w = RIGHT - LEFT;
    card(LEFT, 114, w, 278, false);
    char label[3], heading[64], capacity[60], summary[48];
    slot_label(label, ui->vmu_selected);
    snprintf(heading, sizeof(heading), "%s / Files", label);
    snprintf(summary, sizeof(summary), "%u file%s", (unsigned)catalog->count,
             catalog->count == 1 ? "" : "s");
    if(ui->vmu_marked_count)
        snprintf(summary, sizeof(summary), "%u files / %u marked", (unsigned)catalog->count,
                 (unsigned)ui->vmu_marked_count);
    unsigned used_blocks = catalog->total_blocks >= catalog->free_blocks ?
                           catalog->total_blocks - catalog->free_blocks : 0;
    snprintf(capacity, sizeof(capacity), "%u used / %u free", used_blocks, catalog->free_blocks);
    text_at(LEFT + 14, 120, 175, UI_FONT_BODY, primary, heading);
    text_at(LEFT + 168, 126, 182, UI_FONT_SMALL, muted, summary);
    text_right(RIGHT - 202, 124, 185, UI_FONT_SMALL, muted, capacity);
    box(RIGHT - 202, 146, 185, 4, border);
    if(catalog->total_blocks && used_blocks) {
        int used_width = (int)(used_blocks * 185 / catalog->total_blocks);
        if(used_width)
            box(RIGHT - 202, 146, used_width, 4, accent);
    }
    box(LEFT + 8, 156, w - 16, 1, border);
    text_at(LEFT + 39, 160, 170, UI_FONT_SMALL, muted, "Filename");
    text_at(LEFT + 227, 160, 74, UI_FONT_SMALL, muted, "Type");
    text_right(LEFT + 297, 160, 69, UI_FONT_SMALL, muted, "Blocks");
    text_at(LEFT + 384, 160, 158, UI_FONT_SMALL, muted, "Modified");
    if(!catalog->count)
        text_center(LEFT + 12, 248, w - 24, UI_FONT_BODY, muted, "This VMU is empty.");

    for(size_t row = 0; row < RECEIVER_UI_VMU_ROWS && ui->vmu_scroll + row < catalog->count; ++row) {
        size_t index = ui->vmu_scroll + row;
        const struct target_file *file = &catalog->files[index];
        const int y = 182 + (int)row * 29;
        bool active = index == ui->vmu_file_selected;
        if(active) {
            rounded_box(LEFT + 6, y, w - 22, 27, selection);
            box(LEFT + 6, y + 4, 3, 19, accent);
        }
        checkbox(LEFT + 15, y + 5, ui->vmu_marked[index], accent);
        text_at(LEFT + 39, y + 1, 181, UI_FONT_BODY, active ? primary : muted, file->display_name);
        text_at(LEFT + 227, y + 5, 60, UI_FONT_SMALL, muted, file_type(file));
        if(file->protected_file) {
            /* Copy protection lock. */
            const int lock_x = LEFT + 286, lock_y = y + 8;
            box(lock_x + 2, lock_y, 6, 2, amber);
            box(lock_x + 1, lock_y + 1, 2, 5, amber);
            box(lock_x + 7, lock_y + 1, 2, 5, amber);
            box(lock_x, lock_y + 5, 10, 8, amber);
        }
        char blocks[12];
        snprintf(blocks, sizeof(blocks), "%u", file->blocks);
        text_right(LEFT + 300, y + 5, 66, UI_FONT_SMALL, muted, blocks);
        text_at(LEFT + 384, y + 5, 159, UI_FONT_SMALL, muted, modified_time(file));
    }
    scrollbar(RIGHT - 11, 183, 202, ui->vmu_scroll, catalog->count, RECEIVER_UI_VMU_ROWS);
}

/* Composite the artwork's ARGB8888 pixels onto the panel background. */
static uint16_t artwork_color(uint32_t pixel, uint16_t backdrop) {
    unsigned alpha = pixel >> 24;
    unsigned inverse = 255 - alpha;
    unsigned r = ((pixel >> 19 & 31) * alpha + (backdrop >> 11) * inverse + 127) / 255;
    unsigned g = ((pixel >> 10 & 63) * alpha + (backdrop >> 5 & 63) * inverse + 127) / 255;
    unsigned b = ((pixel >> 3 & 31) * alpha + (backdrop & 31) * inverse + 127) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void draw_artwork(int x, int y, int w, int h, const uint32_t *pixels) {
    const int scale = 2;
    for(int row = 0; row < h; ++row)
        for(int col = 0; col < w; ++col)
            box(x + col * scale, y + row * scale, scale, scale,
                artwork_color(pixels[row * w + col], panel));
}

static void draw_vmu_menu_row(int x, int y, int w, const char *label, bool active,
                              uint16_t color) {
    if(active) {
        rounded_box(x + 6, y, w - 12, 32, selection);
        box(x + 6, y + 5, 3, 22, accent);
    }
    text_at(x + 16, y + 4, w - 32, UI_FONT_BODY, active && color == muted ? primary : color, label);
}

static void draw_vmu_details(const struct receiver_ui *ui) {
    const int x = LEFT, w = 346;
    const int menu = 388, menu_w = RIGHT - menu;
    card(x, 114, w, 278, false);
    card(menu, 114, menu_w, 278, false);
    char slot[3], heading[36];
    slot_label(slot, ui->vmu_selected);
    snprintf(heading, sizeof(heading), "%s / File details", slot);
    text_at(x + 14, 120, w - 28, UI_FONT_BODY, primary, heading);
    box(x + 8, 148, w - 16, 1, border);
    text_at(menu + 14, 120, menu_w - 28, UI_FONT_BODY, primary, "Actions");
    box(menu + 8, 148, menu_w - 16, 1, border);
    if(ui->vmu_file_selected >= ui->vmu_catalog.count)
        return;
    const struct target_file *file = &ui->vmu_catalog.files[ui->vmu_file_selected];
    const struct target_file_details *details = &ui->vmu_details;
    int title_x = x + 14;
    if(ui->vmu_details_available && details->has_icon) {
        unsigned frame = ui->vmu_icon_frame < 3 ? ui->vmu_icon_frame : 0;
        draw_artwork(x + 14, 158, 32, 32, details->icon[frame]);
        title_x += 76;
    }
    const int title_width = x + w - 14 - title_x;
    text_at(title_x, 154, title_width, UI_FONT_BODY, primary, file->display_name);
    if(ui->vmu_details_available && details->has_header) {
        text_at(title_x, 181, title_width, UI_FONT_BODY, muted, details->short_description);
        text_wrap(title_x, 205, title_width, 2, UI_FONT_SMALL, muted, details->long_description);
    } else if(ui->vmu_details_available) {
        text_at(title_x, 181, title_width, UI_FONT_SMALL, muted, "No VMS header available");
    }
    box(x + 14, 250, w - 28, 1, border);
    char type[48];
    snprintf(type, sizeof(type), "%s / %u block%s", file_type(file), file->blocks,
             file->blocks == 1 ? "" : "s");
    text_at(x + 14, 260, 124, UI_FONT_SMALL, muted, "Type / size");
    text_at(x + 142, 260, w - 156, UI_FONT_SMALL, primary, type);
    text_at(x + 14, 284, 124, UI_FONT_SMALL, muted, "Modified");
    text_at(x + 142, 284, w - 156, UI_FONT_SMALL, primary, modified_time(file));
    text_at(x + 14, 308, 124, UI_FONT_SMALL, muted, "Copy protection");
    text_at(x + 142, 308, w - 156, UI_FONT_SMALL, file->protected_file ? amber : primary,
            file->protected_file ? "Protected" : "None");
    if(ui->vmu_details_available && details->has_header && details->application[0]) {
        text_at(x + 14, 332, 124, UI_FONT_SMALL, muted, "Application");
        text_at(x + 142, 332, w - 156, UI_FONT_SMALL, primary, details->application);
    }
    draw_vmu_menu_row(menu, 153, menu_w, "Copy file", ui->vmu_menu_selected == 0, muted);
    draw_vmu_menu_row(menu, 187, menu_w, "Move file", ui->vmu_menu_selected == 1, muted);
    draw_vmu_menu_row(menu, 221, menu_w, "Delete file", ui->vmu_menu_selected == 2, amber);
    if(ui->vmu_details_available && details->has_header) {
        if(details->has_eyecatch) {
            text_center(menu + 10, 254, menu_w - 20, UI_FONT_SMALL, muted, "Eyecatch");
            draw_artwork(menu + (menu_w - 144) / 2, 272, 72, 56, details->eyecatch);
        } else {
            text_center(menu + 10, 300, menu_w - 20, UI_FONT_SMALL,
                        details->eyecatch_type ? amber : muted,
                        details->eyecatch_type ? "Eyecatch unavailable" : "No eyecatch");
        }
        if(details->artwork_truncated)
            text_at(x + 14, 358, w - 28, UI_FONT_SMALL, amber, "Artwork incomplete or invalid");
    }
}

static void header_field(int y, const char *label, const char *value) {
    text_at(LEFT + 14, y, 130, UI_FONT_SMALL, muted, label);
    text_at(LEFT + 148, y, 184, UI_FONT_SMALL, primary, value);
}

static void palette_swatch(int x, int y, uint16_t raw_color) {
    /* Expand ARGB4444 and use a checker pattern so alpha is visible. */
    uint32_t alpha = (raw_color >> 12) * 17u;
    uint32_t red = (raw_color >> 8 & 15) * 17u;
    uint32_t green = (raw_color >> 4 & 15) * 17u;
    uint32_t blue = (raw_color & 15) * 17u;
    uint32_t color = (alpha << 24) | (red << 16) | (green << 8) | blue;
    const int w = 36, h = 24, tile = 6;
    box(x - 1, y - 1, w + 2, h + 2, border);
    for(int row = 0; row < h; row += tile)
        for(int col = 0; col < w; col += tile) {
            uint16_t backdrop = ((row + col) / tile) % 2 ? RGB(168, 168, 168) : RGB(102, 102, 102);
            box(x + col, y + row, tile, tile, artwork_color(color, backdrop));
        }
}

static void draw_vmu_header(const struct receiver_ui *ui) {
    const int x = LEFT, w = 346;
    const int palette = 388, palette_w = RIGHT - palette;
    card(x, 114, w, 278, false);
    card(palette, 114, palette_w, 278, false);

    char slot[3], heading[40], value[48];
    slot_label(slot, ui->vmu_selected);
    snprintf(heading, sizeof(heading), "%s / VMS header", slot);
    text_at(x + 14, 120, 170, UI_FONT_BODY, primary, heading);
    if(ui->vmu_file_selected < ui->vmu_catalog.count)
        text_right(x + 182, 124, w - 196, UI_FONT_SMALL, muted,
                   ui->vmu_catalog.files[ui->vmu_file_selected].display_name);
    text_at(palette + 14, 120, palette_w - 28, UI_FONT_BODY, primary, "Icon palette");
    box(x + 8, 148, w - 16, 1, border);
    box(palette + 8, 148, palette_w - 16, 1, border);

    const struct target_file_details *details = &ui->vmu_details;
    if(!ui->vmu_details_available || !details->has_header) {
        text_at(x + 14, 160, w - 28, UI_FONT_SMALL, muted, "No VMS header available");
        return;
    }

    snprintf(value, sizeof(value), "0x%X (%u block%s)", details->header_offset * 512u,
             details->header_offset, details->header_offset == 1 ? "" : "s");
    header_field(157, "Header offset", value);
    snprintf(value, sizeof(value), "%u", (unsigned)details->icon_count);
    header_field(179, "Icon frames", value);
    snprintf(value, sizeof(value), "%u × 1/30 s", (unsigned)details->icon_anim_speed);
    header_field(201, "Frame delay", value);
    switch(details->eyecatch_type) {
        case 0: snprintf(value, sizeof(value), "None (0)"); break;
        case 1: snprintf(value, sizeof(value), "16-bit ARGB4444 (1)"); break;
        case 2: snprintf(value, sizeof(value), "256-color palette (2)"); break;
        case 3: snprintf(value, sizeof(value), "16-color palette (3)"); break;
        default: snprintf(value, sizeof(value), "Unknown (%u)", (unsigned)details->eyecatch_type); break;
    }
    header_field(223, "Eyecatch format", value);
    snprintf(value, sizeof(value), "0x%04X", (unsigned)details->crc);
    header_field(245, "Stored CRC", value);
    snprintf(value, sizeof(value), "%lu bytes", (unsigned long)details->data_length);
    header_field(267, "Declared data size", value);

    box(x + 14, 293, w - 28, 1, border);
    text_at(x + 14, 297, w - 28, UI_FONT_SMALL, muted, "Reserved bytes (hex)");
    for(unsigned row = 0; row < 2; ++row) {
        char bytes[30];
        for(unsigned col = 0; col < 10; ++col)
            snprintf(bytes + col * 3, sizeof(bytes) - col * 3, "%02X%s",
                     (unsigned)details->reserved[row * 10 + col], col == 9 ? "" : " ");
        text_at(x + 14, 317 + (int)row * 20, w - 28, UI_FONT_SMALL, primary, bytes);
    }
    if(details->artwork_truncated)
        text_at(x + 14, 364, w - 28, UI_FONT_SMALL, amber, "Artwork incomplete or invalid");

    text_at(palette + 14, 154, palette_w - 28, UI_FONT_SMALL, muted, "Index / ARGB4444");
    for(unsigned i = 0; i < 16; ++i) {
        int swatch_x = palette + 12 + (int)(i % 4) * 49;
        int swatch_y = 179 + (int)(i / 4) * 50;
        palette_swatch(swatch_x + 6, swatch_y, details->icon_palette[i]);
        snprintf(value, sizeof(value), "%X:%04X", i, (unsigned)details->icon_palette[i]);
        text_center(swatch_x, swatch_y + 25, 48, UI_FONT_SMALL, primary, value);
    }
}

static void draw_vmu_actions(const struct receiver_ui *ui) {
    const int x = LEFT, w = RIGHT - LEFT;
    card(x, 114, w, 278, false);
    char slot[3], heading[48], scope[80];
    slot_label(slot, ui->vmu_selected);
    snprintf(heading, sizeof(heading), "%s / File actions", slot);
    text_at(x + 14, 120, w - 28, UI_FONT_BODY, primary, heading);
    box(x + 8, 148, w - 16, 1, border);
    if(ui->vmu_marked_count)
        snprintf(scope, sizeof(scope), "%u marked file%s", (unsigned)ui->vmu_marked_count,
                 ui->vmu_marked_count == 1 ? "" : "s");
    else if(ui->vmu_file_selected < ui->vmu_catalog.count)
        snprintf(scope, sizeof(scope), "Selected file: %s",
                 ui->vmu_catalog.files[ui->vmu_file_selected].display_name);
    else
        snprintf(scope, sizeof(scope), "No files selected");
    text_at(x + 15, 163, w - 30, UI_FONT_SMALL, muted, scope);
    draw_vmu_menu_row(x, 188, w, "Copy", ui->vmu_menu_selected == 0, muted);
    draw_vmu_menu_row(x, 224, w, "Move", ui->vmu_menu_selected == 1, muted);
    draw_vmu_menu_row(x, 260, w, "Delete", ui->vmu_menu_selected == 2, amber);
    box(x + 14, 302, w - 28, 1, border);
    draw_vmu_menu_row(x, 311, w, "Copy all files (backup)", ui->vmu_menu_selected == 3, muted);
    text_at(x + 16, 349, w - 32, UI_FONT_SMALL, muted, "Copy every game and data file to another VMU.");
}

static void draw_vmu_confirm(const struct receiver_ui *ui,
                             const struct receiver_ui_snapshot *snapshot) {
    const int x = 92, w = WIDTH - 184;
    card(x, 127, w, 255, true);
    char source[3], dest[3], heading[72], summary[80];
    slot_label(source, ui->vmu_selected);
    if(ui->vmu_destination < 8)
        slot_label(dest, ui->vmu_destination);
    else
        memcpy(dest, "??", sizeof(dest));
    if(ui->vmu_operation == TARGET_DELETE)
        snprintf(heading, sizeof(heading), "Delete %s from %s?",
                 ui->vmu_action_count == 1 ? "file" : "files", source);
    else if(ui->vmu_all)
        snprintf(heading, sizeof(heading), "Back up %s to %s?", source, dest);
    else
        snprintf(heading, sizeof(heading), "%s %s from %s to %s?",
                 operation_name(ui->vmu_operation), ui->vmu_action_count == 1 ? "file" : "files", source, dest);
    size_t index = ui->vmu_file_selected;
    if(ui->vmu_all)
        index = 0;
    else if(ui->vmu_action_parent == UI_VMU_ACTIONS && ui->vmu_marked_count == 1) {
        for(size_t i = 0; i < ui->vmu_catalog.count; ++i)
            if(ui->vmu_marked[i]) {
                index = i;
                break;
            }
    }
    if(ui->vmu_action_count == 1 && index < ui->vmu_catalog.count)
        snprintf(summary, sizeof(summary), "%s / %u block%s",
                 ui->vmu_catalog.files[index].display_name, ui->vmu_action_blocks,
                 ui->vmu_action_blocks == 1 ? "" : "s");
    else
        snprintf(summary, sizeof(summary), "%u files / %u blocks",
                 (unsigned)ui->vmu_action_count, ui->vmu_action_blocks);
    text_center(x + 16, 145, w - 32, UI_FONT_TITLE, primary, heading);
    text_center(x + 16, 186, w - 32, UI_FONT_BODY, muted, summary);
    box(x + 16, 219, w - 32, 1, border);
    if(ui->vmu_operation == TARGET_DELETE) {
        text_center(x + 16, 263, w - 32, UI_FONT_BODY, amber,
                    ui->vmu_action_count == 1 ? "This permanently removes the selected file." :
                                                "This permanently removes the selected files.");
        return;
    }
    if(ui->vmu_destination < 8) {
        const struct target_info *info = &snapshot->slots[ui->vmu_destination / 2][ui->vmu_destination % 2].info;
        if(info->capacity_known) {
            char free_space[64];
            snprintf(free_space, sizeof(free_space), "%u blocks free on %s", info->free_blocks, dest);
            text_center(x + 16, 229, w - 32, UI_FONT_SMALL,
                        info->free_blocks < ui->vmu_action_blocks ? amber : muted, free_space);
        }
    }
    checkbox(x + 24, 264, ui->vmu_replace, accent);
    text_at(x + 50, 259, w - 74, UI_FONT_BODY, ui->vmu_replace ? amber : primary, "Replace matching files or installed game");
    text_at(x + 50, 283, w - 74, UI_FONT_SMALL, muted, "X to change replacement setting");
    if(ui->vmu_operation == TARGET_MOVE)
        text_center(x + 16, 317, w - 32, UI_FONT_SMALL, muted, "Each source file is removed after its copy is verified.");
    if(ui->vmu_replace)
        text_center(x + 16, 345, w - 32, UI_FONT_SMALL, amber, "Conflicting files on the destination will be overwritten.");
}

static void draw_vmus(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    switch(ui->vmu_view) {
        case UI_VMU_GRID: draw_vmu_grid(ui, snapshot, false); break;
        case UI_VMU_FILES: draw_vmu_files(ui); break;
        case UI_VMU_DETAILS: draw_vmu_details(ui); break;
        case UI_VMU_HEADER: draw_vmu_header(ui); break;
        case UI_VMU_ACTIONS: draw_vmu_actions(ui); break;
        case UI_VMU_DESTINATION: draw_vmu_grid(ui, snapshot, true); break;
        case UI_VMU_CONFIRM: draw_vmu_confirm(ui, snapshot); break;
    }
}

static void connection_card(int y, int height, const char *name, const char *state, uint16_t state_color) {
    card(LEFT, y, RIGHT - LEFT, height, false);
    text_at(LEFT + 15, y + 9, 330, UI_FONT_BODY, primary, name);
    rounded_box(RIGHT - 139, y + 10, 125, 24, background);
    text_center(RIGHT - 135, y + 12, 117, UI_FONT_SMALL, state_color, state);
    box(LEFT + 15, y + 44, RIGHT - LEFT - 30, 1, border);
}

static void draw_connection_overview(const struct receiver_ui_snapshot *snapshot) {
    const bool connected = snapshot->has_address && (!snapshot->modem || snapshot->modem_connected);
    const char *network = snapshot->modem ? "DreamPi modem" :
        snapshot->ethernet ? "Ethernet adapter" : "Network";
    const char *state = connected ? "Ready" : snapshot->waiting_to_dial ? "Ready to dial" :
        snapshot->modem && snapshot->modem_connected ? "Connecting" :
        snapshot->ethernet ? "No IP address" : "Unavailable";
    connection_card(114, 96, network, state, connected ? green : muted);
    if(connected) {
        char address[64];
        snprintf(address, sizeof(address), "IP address   %s", snapshot->ip);
        text_at(LEFT + 15, 160, RIGHT - LEFT - 30, UI_FONT_BODY, accent, address);
        text_at(LEFT + 15, 185, RIGHT - LEFT - 30, UI_FONT_SMALL, muted,
                snapshot->modem ? "Use --host with this IP address (TCP 17421)." :
                                   "Discover on LAN or use --host (TCP 17421).");
    } else {
        const char *network_hint = snapshot->waiting_to_dial ? "Press A to dial DreamPi." :
            snapshot->modem && snapshot->modem_connected ? "Negotiating an IPv4 address." :
            snapshot->modem ? "Restart DreamPilot to dial again." :
            snapshot->ethernet ? "Check the network link and DHCP." :
                                 "Connect a network adapter or a modem and restart.";
        text_wrap(LEFT + 15, 161, RIGHT - LEFT - 30, 2, UI_FONT_BODY, muted, network_hint);
    }

    connection_card(217, 68, "Serial", snapshot->serial ? "Ready" :
                    snapshot->serial_in_use ? "In use" : "Unavailable",
                    snapshot->serial ? green : muted);
    text_at(LEFT + 15, 264, RIGHT - LEFT - 30, UI_FONT_SMALL, muted,
            snapshot->serial ? "57600 baud / Automatic serial USB discovery." :
            snapshot->serial_in_use ? "Serial port reserved by dcload-serial." :
                                      "Serial transport unavailable.");

    const char *clock_state = "Offline";
    uint16_t clock_color = muted;
    switch(snapshot->clock_status) {
        case CLOCK_OFFLINE: break;
        case CLOCK_SYNCING: clock_state = "Syncing"; clock_color = accent; break;
        case CLOCK_RETRYING: clock_state = "Retrying"; clock_color = amber; break;
        case CLOCK_SYNCED: clock_state = "Synchronized"; clock_color = green; break;
    }
    connection_card(292, 100, "Clock", clock_state, clock_color);
    const char *zone = receiver_zone_name(snapshot->timezone);
    text_at(LEFT + 15, 339, RIGHT - LEFT - 156, UI_FONT_BODY, accent, zone ? zone : "UTC");
    text_right(RIGHT - 140, 344, 125, UI_FONT_SMALL,
               snapshot->timezone_saved ? green : muted,
               snapshot->timezone_saved ? "Saved on console" : "Session only");
    text_at(LEFT + 15, 366, 245, UI_FONT_BODY, primary,
            snapshot->checkpoint_enabled ? "BIOS checkpoint: On" : "BIOS checkpoint: Off");
    const char *checkpoint_state = snapshot->checkpoint_saved ? "Saved on console" : "Default / session only";
    uint16_t checkpoint_color = snapshot->checkpoint_saved ? green : muted;
    if(snapshot->checkpoint_enabled) {
        switch(snapshot->checkpoint_status) {
            case RECEIVER_SETTINGS_OK:
                if(snapshot->checkpoint_saved)
                    checkpoint_state = "Updated";
                break;
            case RECEIVER_SETTINGS_MISSING:
                if(snapshot->clock_status == CLOCK_SYNCED) {
                    checkpoint_state = "No BIOS settings record";
                    checkpoint_color = amber;
                }
                break;
            case RECEIVER_SETTINGS_FULL:
                checkpoint_state = "BIOS settings flash full"; checkpoint_color = amber; break;
            case RECEIVER_SETTINGS_UNAVAILABLE:
            case RECEIVER_SETTINGS_IO_ERROR:
            case RECEIVER_SETTINGS_INVALID:
                checkpoint_state = "Checkpoint update failed"; checkpoint_color = amber; break;
        }
    }
    text_right(RIGHT - 280, 370, 265, UI_FONT_SMALL, checkpoint_color, checkpoint_state);
}

static void zone_region_name(struct receiver_ui_zone_group group, char *out, size_t size) {
    if(group.fixed) {
        snprintf(out, size, "Fixed UTC offset");
        return;
    }
    const char *name = receiver_zone_name(group.first);
    snprintf(out, size, "%.*s", (int)strcspn(name, "/"), name);
}

static void zone_city_name(size_t zone, char *out, size_t size) {
    const char *name = receiver_zone_name(zone);
    const char *slash = strchr(name, '/');
    snprintf(out, size, "%s", slash ? slash + 1 : name);
    for(char *p = out; *p; ++p)
        if(*p == '_')
            *p = ' ';
}

static void draw_zone_picker(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    bool regions = ui->connection_view == UI_CONNECTION_REGIONS;
    struct receiver_ui_zone_group group = receiver_ui_zone_group(ui->zone_region);
    const size_t count = regions ? receiver_ui_zone_group_count() : group.count;
    const size_t scroll = regions ? ui->zone_region_scroll : ui->zone_scroll;
    const size_t selected = regions ? ui->zone_region : ui->zone_selected;
    char region[64], heading[100];
    if(regions)
        snprintf(heading, sizeof(heading), "Time zone / Region");
    else {
        zone_region_name(group, region, sizeof(region));
        snprintf(heading, sizeof(heading), "Time zone / %s", region);
    }

    const int x = LEFT, w = RIGHT - LEFT;
    card(x, 114, w, 278, false);
    text_at(x + 14, 120, w - 28, UI_FONT_BODY, primary, heading);
    box(x + 8, 147, w - 16, 1, border);
    for(size_t row = 0; row < RECEIVER_UI_ZONE_ROWS && scroll + row < count; ++row) {
        size_t index = scroll + row;
        int y = 150 + (int)row * 29;
        bool active = index == selected;
        bool current;
        char name[100];
        if(regions) {
            struct receiver_ui_zone_group entry = receiver_ui_zone_group(index);
            zone_region_name(entry, name, sizeof(name));
            int fixed_minutes;
            current = entry.fixed ? receiver_zone_fixed_minutes(snapshot->timezone, &fixed_minutes) :
                snapshot->timezone >= entry.first && snapshot->timezone - entry.first < entry.count;
        } else {
            zone_city_name(group.first + index, name, sizeof(name));
            current = snapshot->timezone == group.first + index;
        }
        if(active) {
            rounded_box(x + 6, y, w - 22, 27, selection);
            box(x + 6, y + 4, 3, 19, accent);
        }
        text_at(x + 16, y + 1, w - 134, UI_FONT_BODY, active ? primary : muted, name);
        if(current)
            text_right(RIGHT - 104, y + 3, 76, UI_FONT_SMALL, accent, "Current");
    }
    scrollbar(RIGHT - 11, 151, 231, scroll, count, RECEIVER_UI_ZONE_ROWS);
}

static void draw_offset_editor(const struct receiver_ui *ui) {
    const int w = RIGHT - LEFT;
    card(LEFT, 114, w, 278, false);
    text_at(LEFT + 14, 120, w - 28, UI_FONT_BODY, primary, "Time zone / Fixed UTC offset");
    box(LEFT + 8, 147, w - 16, 1, border);
    const char *offset = receiver_zone_name(receiver_zone_fixed(ui->zone_offset_minutes));
    rounded_box(WIDTH / 2 - 118, 187, 236, 72, selection);
    text_center(WIDTH / 2 - 118, 207, 236, UI_FONT_TITLE, primary, offset ? offset : "UTC+00:00");
    text_center(LEFT + 14, 278, w - 28, UI_FONT_BODY, muted, "Up / down   Adjust hours");
    text_center(LEFT + 14, 302, w - 28, UI_FONT_BODY, muted, "Left / right   Adjust minutes");
    text_center(LEFT + 14, 353, w - 28, UI_FONT_SMALL, muted, "Constant offset throughout the year");
}

static void draw_connection(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    if(ui->connection_view == UI_CONNECTION_OVERVIEW)
        draw_connection_overview(snapshot);
    else if(ui->connection_view == UI_CONNECTION_OFFSET)
        draw_offset_editor(ui);
    else
        draw_zone_picker(ui, snapshot);
}

static void spinner(int x, int y, unsigned phase) {
    /* Evenly spaced dots follow an open spiral from the inner curl outward. */
    static const int offsets[RECEIVER_UI_SPINNER_STEPS][2] = {
        {-3, 6}, {-7, -1}, {0, -5}, {7, 0}, {8, 9}, {2, 15},
        {-7, 16}, {-14, 11}, {-17, 3}, {-16, -5}, {-11, -12}, {-3, -15},
        {6, -14}, {13, -10}, {18, -2}, {19, 6}, {16, 14}, {11, 21},
        {3, 25}, {-5, 26}, {-13, 24}, {-20, 19}, {-26, 12}, {-28, 4},
        {-27, -4}, {-24, -12}, {-19, -19}, {-11, -23}, {-3, -26}, {6, -25},
        {14, -22}, {21, -17}, {26, -10}, {29, -2}
    };
    const uint16_t trail[] = {
        accent, RGB(93, 158, 213), RGB(78, 132, 179), RGB(64, 107, 146),
        RGB(52, 84, 116), RGB(44, 68, 93), border
    };
    for(unsigned i = 0; i < RECEIVER_UI_SPINNER_STEPS; ++i) {
        unsigned age = (phase % RECEIVER_UI_SPINNER_STEPS + RECEIVER_UI_SPINNER_STEPS - i) %
                       RECEIVER_UI_SPINNER_STEPS;
        uint16_t color = trail[age < 6 ? age : 6];
        int dot_x = x + offsets[i][0];
        int dot_y = y + offsets[i][1];
        rounded_box(dot_x - 3, dot_y - 3, 7, 7, color);
    }
}

static void vmu_modal(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    for(size_t i = 0; i < WIDTH * STATUS_TOP; ++i)
        framebuffer[i] = (framebuffer[i] & 0xf7de) >> 1;

    const int x = 100, y = 122, w = 440, h = 176;
    rounded_box(x + 3, y + 5, w, h, RGB(5, 8, 13));
    card(x, y, w, h, true);
    spinner(WIDTH / 2, y + 48, snapshot->launch_spinner_phase);
    const char *message = "Reading VMU…";
    if(ui->vmu_pending == UI_ACTION_VMU_DETAILS)
        message = "Reading file details…";
    else if(ui->vmu_pending == UI_ACTION_VMU_MANAGE) {
        switch(ui->vmu_operation) {
            case TARGET_COPY: message = "Copying files…"; break;
            case TARGET_MOVE: message = "Moving files…"; break;
            case TARGET_DELETE: message = "Deleting files…"; break;
        }
    }
    text_center(x + 16, y + 82, w - 32, UI_FONT_TITLE, primary, message);
    text_center(x + 16, y + 126, w - 32, UI_FONT_BODY, muted,
                "Keep your VMUs connected until this finishes.");
}

static void launch_modal(const struct receiver_ui_snapshot *snapshot) {
    /* Dim the underlying view in RGB565, leaving the footer readable. */
    for(size_t i = 0; i < WIDTH * STATUS_TOP; ++i)
        framebuffer[i] = (framebuffer[i] & 0xf7de) >> 1;

    const int x = 100, y = 122, w = 440, h = 176;
    rounded_box(x + 3, y + 5, w, h, RGB(5, 8, 13));
    card(x, y, w, h, true);
    spinner(WIDTH / 2, y + 48, snapshot->launch_spinner_phase);

    char message[48];
    snprintf(message, sizeof(message), "%s GDEMU slot %02u…",
             snapshot->launch_ready ? "Launching" : "Preparing", snapshot->launch_slot);
    text_center(x + 16, y + 82, w - 32, UI_FONT_TITLE, primary, message);

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    for(size_t i = 0; i < count; ++i)
        if(games[i].slot == snapshot->launch_slot && games[i].title[0]) {
            text_center(x + 16, y + 126, w - 32, UI_FONT_BODY, muted, games[i].title);
            break;
        }
}

static int control(int x, const char *key, const char *label) {
    int key_width = receiver_font_width(UI_FONT_SMALL, key) + 12;
    rounded_box(x, 395, key_width, 24, border);
    text_center(x, 397, key_width, UI_FONT_SMALL, primary, key);
    x += key_width + 5;
    int label_width = receiver_font_width(UI_FONT_SMALL, label);
    text_at(x, 397, label_width + 1, UI_FONT_SMALL, muted, label);
    return x + label_width + 15;
}

static void footer(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    if(!snapshot->launch_slot && ui->vmu_pending == UI_ACTION_NONE) {
        int x = LEFT;
        if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_COLLECTIONS) {
            x = control(x, "A", "Select");
            x = control(x, "B", "Back");
            x = control(x, "X", "Favorites");
            control(x, "D-pad", "Browse / page");
        } else if(ui->tab == UI_TAB_GAMES) {
            x = control(x, "A", "Launch");
            if(ui->filter != UI_FILTER_ALL)
                x = control(x, "B", "Back");
            x = control(x, "X", ui->filter == UI_FILTER_FAVORITES ? "All games" : "Favorites");
            x = control(x, "Y", "Collections");
            control(x, "D-pad", "Browse / page");
        } else if(ui->tab == UI_TAB_VMUS) {
            switch(ui->vmu_view) {
                case UI_VMU_GRID:
                    x = control(x, "A", "Open VMU");
                    control(x, "D-pad", "Select slot");
                    break;
                case UI_VMU_FILES:
                    if(ui->vmu_catalog.count) {
                        x = control(x, "A", "Details");
                        x = control(x, "X", "Mark");
                        x = control(x, "Y", "Actions");
                    }
                    x = control(x, "B", "Back");
                    control(x, "D-pad", "Browse / page");
                    break;
                case UI_VMU_DETAILS:
                    x = control(x, "A", "Select");
                    x = control(x, "B", "Back");
                    if(ui->vmu_details_available && ui->vmu_details.has_header)
                        x = control(x, "X", "Header");
                    control(x, "D-pad", "Browse");
                    break;
                case UI_VMU_HEADER:
                    x = control(x, "B", "Back");
                    control(x, "X", "Details");
                    break;
                case UI_VMU_ACTIONS:
                    x = control(x, "A", "Select");
                    x = control(x, "B", "Back");
                    control(x, "D-pad", "Browse");
                    break;
                case UI_VMU_DESTINATION:
                    x = control(x, "A", "Select");
                    x = control(x, "B", "Back");
                    control(x, "D-pad", "Select slot");
                    break;
                case UI_VMU_CONFIRM:
                    x = control(x, "A", "Confirm");
                    x = control(x, "B", "Cancel");
                    if(ui->vmu_operation != TARGET_DELETE)
                        control(x, "X", "Replace");
                    break;
            }
        } else if(ui->connection_view == UI_CONNECTION_OVERVIEW) {
            if(snapshot->waiting_to_dial)
                x = control(x, "A", "Dial");
            x = control(x, "X", "Time zone");
            control(x, "Y", "BIOS checkpoint");
        } else {
            bool editing_offset = ui->connection_view == UI_CONNECTION_OFFSET;
            x = control(x, "A", editing_offset ? "Apply" : "Select");
            x = control(x, "B", "Back");
            x = control(x, "X", "Close");
            control(x, "D-pad", editing_offset ? "Adjust offset" : "Browse / page");
        }
    }

    box(LEFT, STATUS_TOP, RIGHT - LEFT, 1, border);
    rounded_box(LEFT, 432, 9, 9, snapshot->busy ? amber : muted);
    const char *status = snapshot->status[0] ? snapshot->status : "Ready";
    if(ui->tab == UI_TAB_VMUS && !snapshot->busy && ui->vmu_notice[0])
        status = ui->vmu_notice;
    text_wrap(LEFT + 18, 425, RIGHT - LEFT - 18, 2, UI_FONT_SMALL,
              snapshot->busy ? amber : muted, status);
}

static bool same_view(const struct receiver_ui *ui) {
    if(last_ui.tab != ui->tab || last_ui.has_games != ui->has_games)
        return false;
    if(ui->tab == UI_TAB_VMUS) {
        if(last_ui.vmu_selected != ui->vmu_selected || last_ui.vmu_view != ui->vmu_view ||
           last_ui.vmu_pending != ui->vmu_pending || strcmp(last_ui.vmu_notice, ui->vmu_notice))
            return false;
        if(ui->vmu_view == UI_VMU_GRID)
            return true;
        if(ui->vmu_view == UI_VMU_DETAILS && last_ui.vmu_icon_frame != ui->vmu_icon_frame)
            return false;
        return last_ui.vmu_file_selected == ui->vmu_file_selected &&
               last_ui.vmu_scroll == ui->vmu_scroll &&
               last_ui.vmu_marked_count == ui->vmu_marked_count &&
               last_ui.vmu_menu_selected == ui->vmu_menu_selected &&
               last_ui.vmu_destination == ui->vmu_destination &&
               last_ui.vmu_operation == ui->vmu_operation &&
               last_ui.vmu_replace == ui->vmu_replace && last_ui.vmu_all == ui->vmu_all &&
               last_ui.vmu_action_parent == ui->vmu_action_parent &&
               last_ui.vmu_action_count == ui->vmu_action_count &&
               last_ui.vmu_action_blocks == ui->vmu_action_blocks &&
               last_ui.vmu_details_available == ui->vmu_details_available &&
               !memcmp(&last_ui.vmu_catalog, &ui->vmu_catalog, sizeof(ui->vmu_catalog)) &&
               !memcmp(&last_ui.vmu_details, &ui->vmu_details, sizeof(ui->vmu_details)) &&
               !memcmp(last_ui.vmu_marked, ui->vmu_marked, sizeof(ui->vmu_marked));
    }
    if(ui->tab == UI_TAB_CONNECTION)
        return last_ui.connection_view == ui->connection_view &&
               last_ui.zone_region == ui->zone_region && last_ui.zone_region_scroll == ui->zone_region_scroll &&
               last_ui.zone_selected == ui->zone_selected && last_ui.zone_scroll == ui->zone_scroll &&
               last_ui.zone_offset_minutes == ui->zone_offset_minutes;
    if(last_ui.games_view != ui->games_view || last_ui.filter != ui->filter)
        return false;
    if(ui->games_view == UI_GAMES_COLLECTIONS)
        return last_ui.filter_selected == ui->filter_selected &&
               last_ui.filter_scroll == ui->filter_scroll;
    return last_ui.selected == ui->selected && last_ui.scroll == ui->scroll &&
           last_ui.visible_count == ui->visible_count &&
           !memcmp(last_ui.visible, ui->visible, ui->visible_count * sizeof(ui->visible[0]));
}

void receiver_ui_draw(const struct receiver_ui *ui,
                      const struct receiver_ui_snapshot *snapshot) {
    /* The snapshot is zero-initialized by the caller. Ignore input repeat
       state so idle screens do not consume CPU or VRAM bandwidth. */
    if(!snapshot->launch_slot && ui->vmu_pending == UI_ACTION_NONE)
        last_snapshot.launch_spinner_phase = snapshot->launch_spinner_phase;
    if(frame_valid && same_view(ui) && !memcmp(&last_snapshot, snapshot, sizeof(*snapshot)))
        return;

    last_ui = *ui;
    memcpy(&last_snapshot, snapshot, sizeof(*snapshot));
    frame_valid = true;
    box(0, 0, WIDTH, HEIGHT, background);
    header(snapshot);
    tab_bar(ui);
    switch(ui->tab) {
        case UI_TAB_GAMES: draw_games(ui); break;
        case UI_TAB_VMUS: draw_vmus(ui, snapshot); break;
        case UI_TAB_CONNECTION: draw_connection(ui, snapshot); break;
    }
    footer(ui, snapshot);
    if(snapshot->launch_slot)
        launch_modal(snapshot);
    else if(ui->vmu_pending != UI_ACTION_NONE)
        vmu_modal(ui, snapshot);
    present();
}

void receiver_ui_draw_startup(const char *message) {
    frame_valid = false;
    box(0, 0, WIDTH, HEIGHT, background);
    card(112, 157, 416, 149, false);
    text_center(120, 181, 400, UI_FONT_TITLE, primary, "DreamPilot");
    box(286, 221, 68, 3, accent);
    if(message)
        text_center(124, 242, 392, UI_FONT_BODY, muted, message);
    present();
}
