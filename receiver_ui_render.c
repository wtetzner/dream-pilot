#include "receiver_ui.h"
#include "receiver_font.h"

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
    text_right(337, 31, RIGHT - 15 - 337, UI_FONT_SMALL,
               connected || snapshot->serial ? green : muted, label);
    rounded_box(RIGHT - 9, 36, 8, 8, connected || snapshot->serial ? green : muted);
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

static void vmu_card(const struct receiver_ui_slot *slot, unsigned index, bool selected,
                     int x, int y) {
    const int w = 282;
    const char *detail = "Scanning...";
    const char *title = "Checking VMU";
    uint16_t indicator = muted;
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
            indicator = green;
        }
    }
    card(x, y, w, 62, selected);
    vmu_icon(x + 11, y + 12, indicator);
    char label[] = {(char)('A' + index / 2), (char)('1' + index % 2), '\0'};
    text_at(x + 48, y + 4, 34, UI_FONT_BODY, primary, label);
    text_at(x + 85, y + 8, w - 97, UI_FONT_SMALL, indicator, detail);
    text_at(x + 48, y + 29, w - 60, UI_FONT_BODY,
            slot->scanned && slot->info.presence == TARGET_READY ? primary : muted, title);
}

static void draw_vmus(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    for(unsigned port = 0; port < 4; ++port)
        for(unsigned slot = 0; slot < 2; ++slot) {
            unsigned index = port * 2 + slot;
            vmu_card(&snapshot->slots[port][slot], index, ui->vmu_selected == index,
                     LEFT + (int)slot * 294, 116 + (int)port * 69);
        }
}

static void connection_card(int y, const char *name, const char *state, uint16_t state_color) {
    card(LEFT, y, RIGHT - LEFT, 127, false);
    text_at(LEFT + 15, y + 9, 330, UI_FONT_BODY, primary, name);
    rounded_box(RIGHT - 139, y + 10, 125, 24, background);
    text_center(RIGHT - 135, y + 12, 117, UI_FONT_SMALL, state_color, state);
    box(LEFT + 15, y + 44, RIGHT - LEFT - 30, 1, border);
}

static void draw_connection(const struct receiver_ui_snapshot *snapshot) {
    const bool connected = snapshot->has_address && (!snapshot->modem || snapshot->modem_connected);
    const char *network = snapshot->modem ? "DreamPi modem" :
        snapshot->ethernet ? "Ethernet adapter" : "Network";
    const char *state = connected ? "Ready" : snapshot->waiting_to_dial ? "Ready to dial" :
        snapshot->modem && snapshot->modem_connected ? "Connecting" :
        snapshot->ethernet ? "No IP address" : "Unavailable";
    connection_card(116, network, state, connected ? green : muted);
    if(connected) {
        char address[64];
        snprintf(address, sizeof(address), "IP address   %s", snapshot->ip);
        text_at(LEFT + 15, 168, RIGHT - LEFT - 30, UI_FONT_BODY, accent, address);
        text_at(LEFT + 15, 203, RIGHT - LEFT - 30, UI_FONT_SMALL, muted,
                snapshot->modem ? "Use --host with this IP address (TCP 17421)." :
                                   "Discover on LAN or use --host (TCP 17421).");
    } else {
        const char *network_hint = snapshot->waiting_to_dial ? "Press A to dial DreamPi." :
            snapshot->modem && snapshot->modem_connected ? "Negotiating an IPv4 address." :
            snapshot->modem ? "Restart DreamPilot to dial again." :
            snapshot->ethernet ? "Check the network link and DHCP." :
                                 "Connect a network adapter or a modem and restart.";
        text_wrap(LEFT + 15, 169, RIGHT - LEFT - 30, 2, UI_FONT_BODY, muted, network_hint);
    }

    connection_card(255, "Serial", snapshot->serial ? "Ready" :
                    snapshot->serial_in_use ? "In use" : "Unavailable",
                    snapshot->serial ? green : muted);
    if(snapshot->serial) {
        text_at(LEFT + 15, 308, RIGHT - LEFT - 30, UI_FONT_BODY, accent, "57600 baud");
        text_at(LEFT + 15, 343, RIGHT - LEFT - 30, UI_FONT_SMALL, muted,
                "Automatic discovery over serial USB cable.");
    } else {
        text_wrap(LEFT + 15, 308, RIGHT - LEFT - 30, 2, UI_FONT_BODY, muted,
                  snapshot->serial_in_use ? "Serial port reserved by dcload-serial." :
                                            "Serial transport unavailable.");
    }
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
    if(!snapshot->launch_slot) {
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
            control(x, "D-pad", "Select slot");
        } else if(snapshot->waiting_to_dial) {
            control(x, "A", "Dial");
        }
    }

    box(LEFT, STATUS_TOP, RIGHT - LEFT, 1, border);
    rounded_box(LEFT, 432, 9, 9, snapshot->busy ? amber : muted);
    const char *status = snapshot->status[0] ? snapshot->status : "Ready";
    text_wrap(LEFT + 18, 425, RIGHT - LEFT - 18, 2, UI_FONT_SMALL,
              snapshot->busy ? amber : muted, status);
}

static bool same_view(const struct receiver_ui *ui) {
    if(last_ui.tab != ui->tab || last_ui.has_games != ui->has_games)
        return false;
    if(ui->tab == UI_TAB_VMUS)
        return last_ui.vmu_selected == ui->vmu_selected;
    if(ui->tab != UI_TAB_GAMES)
        return true;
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
        case UI_TAB_CONNECTION: draw_connection(snapshot); break;
    }
    footer(ui, snapshot);
    if(snapshot->launch_slot)
        launch_modal(snapshot);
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
