#include "receiver_ui.h"
#include "receiver_font.h"
#include "receiver_timezones.h"

#include <dc/sq.h>
#include <dc/video.h>
#include <stdio.h>
#include <string.h>

enum {
    WIDTH = 640,
    HEIGHT = 480,
    LEFT = 28,
    RIGHT = 612,
    CONTENT_TOP = 86,
    CONTENT_H = 326,
    CONTENT_BOTTOM = CONTENT_TOP + CONTENT_H,
    HINT_TOP = 417,
    STATUS_TOP = 441,
};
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
    text_at(LEFT, 14, 160, UI_FONT_TITLE, primary, "DreamPilot");
    const char *title_name = snapshot->console_name[0] ? snapshot->console_name :
                             snapshot->hostname[0] ? snapshot->hostname : NULL;
    if(title_name) {
        int name_x = LEFT + receiver_font_width(UI_FONT_TITLE, "DreamPilot") + 10;
        int avail = 334 - name_x;
        if(avail > 24)
            text_at(name_x, 22, avail, UI_FONT_SMALL, accent, title_name);
    }

    bool connected = snapshot->has_address && (!snapshot->modem || snapshot->modem_connected);
    const char *display_ip = snapshot->lan_ip[0] ? snapshot->lan_ip : snapshot->ip;
    const char *label = connected ? display_ip :
        snapshot->serial ? "Serial ready" : "Offline";
    text_right(337, 23, RIGHT - 112 - 337, UI_FONT_SMALL,
               connected || snapshot->serial ? green : muted, label);
    rounded_box(RIGHT - 104, 28, 8, 8, connected || snapshot->serial ? green : muted);
    box(RIGHT - 87, 16, 1, 26, border);
    text_right(RIGHT - 80, 18, 80, UI_FONT_BODY, primary,
               snapshot->clock[0] ? snapshot->clock : "--:--");
}

static void tab_bar(const struct receiver_ui *ui) {
    static const char *const labels[] = {"Games", "VMUs", "Connection", "System"};
    int tab_x = LEFT + 34;
    rounded_box(LEFT, 47, 28, 28, panel);
    text_center(LEFT, 51, 28, UI_FONT_SMALL, muted, "L");
    unsigned first = ui->has_games ? UI_TAB_GAMES : UI_TAB_VMUS;
    int span = (RIGHT - LEFT - 68 + 6) / (4 - (int)first);
    int tab_width = span - 6;
    for(unsigned i = first; i < 4; ++i) {
        int x = tab_x + (int)(i - first) * span;
        bool active = i == (unsigned)ui->tab;
        if(active) {
            rounded_box(x, 46, tab_width, 30, selection);
            box(x + 5, 73, tab_width - 10, 3, accent);
        }
        text_center(x, 49, tab_width, UI_FONT_BODY, active ? primary : muted, labels[i]);
    }
    rounded_box(RIGHT - 28, 47, 28, 28, panel);
    text_center(RIGHT - 28, 51, 28, UI_FONT_SMALL, muted, "R");
    box(LEFT, 80, RIGHT - LEFT, 1, border);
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
    const size_t count = receiver_ui_filter_count();
    const int x = LEFT;
    const int w = RIGHT - LEFT;
    card(x, CONTENT_TOP, w, CONTENT_H, false);
    text_at(x + 14, CONTENT_TOP + 6, w - 28, UI_FONT_BODY, primary, "Filter & Collections");
    box(x + 8, CONTENT_TOP + 33, w - 16, 1, border);

    for(size_t row = 0; row < RECEIVER_UI_FILTER_ROWS && ui->filter_scroll + row < count; ++row) {
        size_t index = ui->filter_scroll + row;
        int y = CONTENT_TOP + 38 + (int)row * 35;
        bool active = index == ui->filter_selected;
        if(active) {
            rounded_box(x + 6, y, w - 22, 31, selection);
            box(x + 6, y + 4, 3, 23, accent);
        }
        text_at(x + 16, y + 3, w - 180, UI_FONT_BODY, active ? primary : muted,
                receiver_ui_filter_name(index));
        char count_buf[32];
        size_t matches = receiver_ui_filter_game_count(index);
        if(index == ui->filter)
            snprintf(count_buf, sizeof(count_buf), "Current · %u", (unsigned)matches);
        else
            snprintf(count_buf, sizeof(count_buf), "%u", (unsigned)matches);
        text_right(RIGHT - 154, y + 5, 126, UI_FONT_SMALL,
                   index == ui->filter ? accent : muted, count_buf);
    }
    scrollbar(RIGHT - 11, CONTENT_TOP + 39, 276, ui->filter_scroll, count, RECEIVER_UI_FILTER_ROWS);
}

static int cover_dim_from_bytes(size_t vq_bytes) {
    if(vq_bytes == GDEMU_COVER_VQ_BYTES)
        return (int)GDEMU_COVER_SIZE;
    if(vq_bytes == GDEMU_COVER_V1_VQ_BYTES)
        return (int)GDEMU_COVER_V1_SIZE;
    return 0;
}

static void draw_cover_vq(int x, int y, const uint8_t *vq, size_t vq_bytes) {
    int dim = cover_dim_from_bytes(vq_bytes);
    if(!dim)
        return;
    const uint8_t *cb = vq;
    const uint8_t *idx = vq + GDEMU_COVER_VQ_CODEBOOK_BYTES;
    const int half = dim / 2;
    for(int by = 0; by < half; ++by) {
        uint16_t *row0 = framebuffer + (y + by * 2) * WIDTH + x;
        uint16_t *row1 = row0 + WIDTH;
        const uint8_t *irow = idx + by * half;
        for(int bx = 0; bx < half; ++bx) {
            const uint8_t *e = cb + (size_t)irow[bx] * 8u;
            row0[bx * 2] = (uint16_t)(e[0] | ((uint16_t)e[1] << 8));
            row0[bx * 2 + 1] = (uint16_t)(e[2] | ((uint16_t)e[3] << 8));
            row1[bx * 2] = (uint16_t)(e[4] | ((uint16_t)e[5] << 8));
            row1[bx * 2 + 1] = (uint16_t)(e[6] | ((uint16_t)e[7] << 8));
        }
    }
}

/* Box-filter each 2x2 VQ codebook block to render an exact half-size thumbnail
   (128x128 for 256x256 DPART002 covers, 80x80 for legacy 160x160 DPART001). */
static void draw_cover_vq_half(int x, int y, const uint8_t *vq, size_t vq_bytes, bool dim_tint) {
    int dim = cover_dim_from_bytes(vq_bytes);
    if(!dim)
        return;
    const uint8_t *cb = vq;
    const uint8_t *idx = vq + GDEMU_COVER_VQ_CODEBOOK_BYTES;
    uint16_t lut[256];
    for(unsigned i = 0; i < 256; ++i) {
        const uint8_t *e = cb + (size_t)i * 8u;
        unsigned r = 0, g = 0, b = 0;
        for(unsigned k = 0; k < 4; ++k) {
            uint16_t p = (uint16_t)(e[k * 2] | ((uint16_t)e[k * 2 + 1] << 8));
            r += (p >> 11) & 31u;
            g += (p >> 5) & 63u;
            b += p & 31u;
        }
        r >>= 2;
        g >>= 2;
        b >>= 2;
        if(dim_tint) {
            r = (r * 3u) >> 2;
            g = (g * 3u) >> 2;
            b = (b * 3u) >> 2;
        }
        lut[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
    const int half = dim / 2;
    for(int by = 0; by < half; ++by) {
        uint16_t *dst = framebuffer + (y + by) * WIDTH + x;
        const uint8_t *irow = idx + by * half;
        for(int bx = 0; bx < half; ++bx)
            dst[bx] = lut[irow[bx]];
    }
}

static void format_game_meta(const struct gdemu_game *game, char *buf, size_t size) {
    size_t dc = gdemu_game_disc_count(game);
    size_t pos = 0;
    if(dc > 1) {
        uint16_t first = gdemu_game_disc_slot(game, 0);
        uint16_t last = gdemu_game_disc_slot(game, dc - 1);
        pos += (size_t)snprintf(buf + pos, size - pos, "SD %02u-%02u · %uD",
                                (unsigned)first, (unsigned)last, (unsigned)dc);
    }
    else {
        pos += (size_t)snprintf(buf + pos, size - pos, "SD %02u", (unsigned)game->slot);
    }
    if(game->region[0] && pos < size)
        pos += (size_t)snprintf(buf + pos, size - pos, " · %s", game->region);
    if(game->release_date[0] && pos < size)
        pos += (size_t)snprintf(buf + pos, size - pos, " · %.4s", game->release_date);
    if(game->version[0] && pos < size)
        pos += (size_t)snprintf(buf + pos, size - pos, " · %s", game->version);
}

static void format_game_peripherals(uint32_t mask, char *buf, size_t size) {
    static const struct { uint32_t bit; const char *name; } items[] = {
        {GDEMU_PERIPH_VMU, "VMU"},
        {GDEMU_PERIPH_JUMP_PACK, "Jump Pack"},
        {GDEMU_PERIPH_MIC, "Mic"},
        {GDEMU_PERIPH_KEYBOARD, "Keyboard"},
        {GDEMU_PERIPH_MOUSE, "Mouse"},
        {GDEMU_PERIPH_GUN, "Light Gun"},
    };
    buf[0] = '\0';
    size_t pos = 0;
    for(size_t i = 0; i < sizeof(items) / sizeof(items[0]); ++i) {
        if((mask & items[i].bit) && pos + 2 < size)
            pos += (size_t)snprintf(buf + pos, size - pos, "%s%s",
                                    pos ? ", " : "", items[i].name);
    }
}

static const char *game_video_badge(const struct gdemu_game *game, uint16_t *color_out) {
    if(game->wince) {
        if(color_out) *color_out = amber;
        return game->vga == GDEMU_VGA_NO ? "WinCE/No VGA" : "WinCE";
    }
    if(game->vga == GDEMU_VGA_NO) {
        if(color_out) *color_out = amber;
        return "No VGA";
    }
    if(game->vga == GDEMU_VGA_YES) {
        if(color_out) *color_out = green;
        return "VGA";
    }
    if(color_out) *color_out = muted;
    return NULL;
}

static void draw_cover_placeholder(int x, int y, int size, const struct gdemu_game *game) {
    rounded_box(x, y, size, size, panel);
    int mid = y + size / 2;
    char slot_str[16];
    snprintf(slot_str, sizeof(slot_str), "SD %02u", (unsigned)game->slot);
    if(size >= 200) {
        text_center(x + 12, mid - 38, size - 24, UI_FONT_BODY, muted, slot_str);
        text_wrap(x + 16, mid - 12, size - 32, 3, UI_FONT_BODY, primary, game->title);
        uint16_t vc = muted;
        const char *vb = game_video_badge(game, &vc);
        if(vb)
            text_center(x + 12, y + size - 30, size - 24, UI_FONT_SMALL, vc, vb);
    }
    else {
        text_center(x + 6, mid - 30, size - 12, UI_FONT_SMALL, muted, slot_str);
        if(game->region[0])
            text_center(x + 6, mid - 8, size - 12, UI_FONT_SMALL, accent, game->region);
        uint16_t vc = muted;
        const char *vb = game_video_badge(game, &vc);
        if(vb)
            text_center(x + 4, mid + 14, size - 8, UI_FONT_SMALL, vc,
                        game->vga == GDEMU_VGA_NO ? "No VGA" : vb);
    }
}

static void game_details(const struct gdemu_game *game, size_t game_index,
                         const struct receiver_ui_snapshot *snapshot) {
    const int x = LEFT + 308, w = RIGHT - x;
    card(x, CONTENT_TOP, w, CONTENT_H, false);
    if(!game) {
        text_at(x + 13, CONTENT_TOP + 10, w - 26, UI_FONT_SMALL, muted, "SELECTED GAME");
        text_wrap(x + 13, CONTENT_TOP + 54, w - 26, 3, UI_FONT_BODY, muted, "No game selected");
        return;
    }

    char meta[80];
    format_game_meta(game, meta, sizeof(meta));
    uint16_t vcolor = muted;
    const char *vbadge = game_video_badge(game, &vcolor);

    static uint8_t cover_buf[GDEMU_COVER_VQ_BYTES];
    size_t vq_bytes = 0;
    if(snapshot && snapshot->has_game_cover && snapshot->game_cover_index == game_index)
        vq_bytes = gdemu_cached_cover_vq(game_index, cover_buf);
    int dim = cover_dim_from_bytes(vq_bytes);
    if(dim > 0) {
        int cx = x + (w - dim) / 2;
        int cy = dim >= 256 ? CONTENT_TOP + 6 : CONTENT_TOP + 12;
        box(cx - 1, cy - 1, dim + 2, dim + 2, border);
        draw_cover_vq(cx, cy, cover_buf, vq_bytes);

        int y = cy + dim + 4;
        if(dim < 256) {
            unsigned rows = text_wrap(x + 10, y + 2, w - 20, 2, UI_FONT_SMALL, primary, game->title);
            y += (int)rows * 18 + 4;
        }
        int meta_w = game->favorite ? w - 38 : w - 20;
        text_at(x + 10, y, meta_w, UI_FONT_SMALL, muted, meta);
        if(game->favorite)
            star(x + w - 24, y + 2, amber);
        y += 18;
        if(y + 17 <= CONTENT_BOTTOM - 2) {
            char line2[96];
            size_t lp = 0;
            line2[0] = '\0';
            if(game->product_id[0])
                lp += (size_t)snprintf(line2 + lp, sizeof(line2) - lp, "%s", game->product_id);
            if(game->maker[0] && lp + 4 < sizeof(line2))
                lp += (size_t)snprintf(line2 + lp, sizeof(line2) - lp, "%s%s",
                                       lp ? " · " : "", game->maker);
            int right_w = vbadge ? receiver_font_width(UI_FONT_SMALL, vbadge) + 8 : 0;
            if(line2[0])
                text_at(x + 10, y, w - 20 - right_w, UI_FONT_SMALL, muted, line2);
            if(vbadge)
                text_right(x + w - 10 - right_w, y, right_w, UI_FONT_SMALL, vcolor, vbadge);
            y += 18;
            if(y + 17 <= CONTENT_BOTTOM - 2) {
                if(game->collection_count) {
                    char col_line[96];
                    size_t len = 0;
                    col_line[0] = '\0';
                    for(size_t i = 0; i < game->collection_count && len + 4 < sizeof(col_line); ++i) {
                        const char *name = gdemu_collection_name(game->collections[i]);
                        len += (size_t)snprintf(col_line + len, sizeof(col_line) - len, "%s%s",
                                                i ? ", " : "", name);
                    }
                    text_at(x + 10, y, w - 20, UI_FONT_SMALL, primary, col_line);
                }
                else if(game->has_peripherals) {
                    char periph[96];
                    format_game_peripherals(game->peripherals, periph, sizeof(periph));
                    if(periph[0])
                        text_at(x + 10, y, w - 20, UI_FONT_SMALL, accent, periph);
                }
            }
        }
        return;
    }

    text_at(x + 13, CONTENT_TOP + 8, w - 92, UI_FONT_SMALL, muted, "SELECTED GAME");
    if(vbadge)
        text_right(x + w - 82, CONTENT_TOP + 8, 70, UI_FONT_SMALL, vcolor, vbadge);
    unsigned rows = text_wrap(x + 13, CONTENT_TOP + 32, w - 26, 3, UI_FONT_BODY, primary, game->title);
    int y = CONTENT_TOP + 32 + (int)rows * 22 + 8;
    text_at(x + 13, y, w - 26, UI_FONT_SMALL, muted, meta);
    y += 20;
    if(game->product_id[0] || game->release_date[0]) {
        char sub[64];
        if(game->product_id[0] && game->release_date[0])
            snprintf(sub, sizeof(sub), "%s · %s", game->product_id, game->release_date);
        else
            snprintf(sub, sizeof(sub), "%s",
                     game->product_id[0] ? game->product_id : game->release_date);
        text_at(x + 13, y, w - 26, UI_FONT_SMALL, muted, sub);
        y += 20;
    }
    if(game->maker[0] && y + 18 <= CONTENT_BOTTOM - 8) {
        text_at(x + 13, y, w - 26, UI_FONT_SMALL, muted, game->maker);
        y += 20;
    }
    if(game->has_peripherals && y + 18 <= CONTENT_BOTTOM - 8) {
        char periph[96];
        format_game_peripherals(game->peripherals, periph, sizeof(periph));
        if(periph[0]) {
            text_at(x + 13, y, w - 26, UI_FONT_SMALL, accent, periph);
            y += 20;
        }
    }
    if(game->favorite && y + 18 <= CONTENT_BOTTOM - 8) {
        star(x + 14, y + 3, amber);
        text_at(x + 33, y, w - 44, UI_FONT_SMALL, amber, "Favorite");
        y += 20;
    }

    y += 4;
    if(game->collection_count && y + 34 <= CONTENT_BOTTOM - 8) {
        box(x + 13, y - 3, w - 26, 1, border);
        text_at(x + 13, y + 1, w - 26, UI_FONT_SMALL, muted, "Collections");
        y += 20;
        for(size_t i = 0; i < game->collection_count && y + 18 <= CONTENT_BOTTOM - 8; ++i) {
            char more[25];
            size_t remaining = game->collection_count - i;
            const char *name = gdemu_collection_name(game->collections[i]);
            if(remaining > 1 && y + 36 > CONTENT_BOTTOM - 8) {
                snprintf(more, sizeof(more), "+%u more", (unsigned)remaining);
                name = more;
            }
            text_at(x + 13, y, w - 26, UI_FONT_SMALL, primary, name);
            y += 18;
        }
    }
}

static void draw_disc_picker(const struct receiver_ui *ui) {
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    if(!ui->visible_count || ui->selected >= ui->visible_count ||
       ui->visible[ui->selected] >= count)
        return;
    const struct gdemu_game *game = &games[ui->visible[ui->selected]];
    size_t disc_count = gdemu_game_disc_count(game);

    const int w = 404, h = 258;
    const int x = (WIDTH - w) / 2, y = 118;
    card(x, y, w, h, true);
    text_at(x + 16, y + 12, w - 32, UI_FONT_BODY, primary, "Select disc");
    text_at(x + 16, y + 38, w - 32, UI_FONT_SMALL, muted, game->title);
    box(x + 10, y + 63, w - 20, 1, border);

    for(size_t row = 0; row < RECEIVER_UI_DISC_ROWS && ui->disc_scroll + row < disc_count; ++row) {
        size_t idx = ui->disc_scroll + row;
        int ry = y + 70 + (int)row * 29;
        bool active = idx == ui->disc_selected;
        if(active) {
            rounded_box(x + 8, ry, w - 26, 27, selection);
            box(x + 8, ry + 4, 3, 19, accent);
        }
        char label_buf[40];
        const char *label = gdemu_game_disc_label(game, idx);
        if(!label) {
            snprintf(label_buf, sizeof(label_buf), "Disc %u",
                     (unsigned)gdemu_game_disc_number(game, idx));
            label = label_buf;
        }
        char slot_buf[20];
        snprintf(slot_buf, sizeof(slot_buf), "SD slot %02u",
                 (unsigned)gdemu_game_disc_slot(game, idx));
        text_at(x + 18, ry + 1, w - 132, UI_FONT_BODY, active ? primary : muted, label);
        text_right(x + w - 114, ry + 3, 88, UI_FONT_SMALL, active ? accent : muted, slot_buf);
    }
    scrollbar(x + w - 13, y + 71, 173, ui->disc_scroll, disc_count, RECEIVER_UI_DISC_ROWS);
}

static void draw_games_options(const struct receiver_ui *ui,
                               const struct receiver_ui_snapshot *snapshot) {
    for(size_t i = 0; i < WIDTH * STATUS_TOP; ++i)
        framebuffer[i] = (framebuffer[i] & 0xf7de) >> 1;

    const int w = 486, h = 286;
    const int x = (WIDTH - w) / 2, y = 96;
    rounded_box(x + 3, y + 5, w, h, RGB(5, 8, 13));
    card(x, y, w, h, true);
    text_at(x + 16, y + 10, 240, UI_FONT_BODY, primary, "View, Sort & Quick Jump");
    if(snapshot->keyboard_connected)
        text_right(x + 256, y + 13, w - 272, UI_FONT_SMALL, green, "Keyboard jump ready");
    box(x + 10, y + 38, w - 20, 1, border);

    /* Row 0: Quick jump strip + live preview */
    struct receiver_ui_jump_group groups[RECEIVER_UI_JUMP_MAX];
    size_t group_count = receiver_ui_jump_groups(ui, groups, RECEIVER_UI_JUMP_MAX);
    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    int r0y = y + 44;
    bool r0_active = ui->games_options_row == 0;
    if(r0_active) {
        rounded_box(x + 8, r0y, w - 16, 54, selection);
        box(x + 8, r0y + 4, 3, 46, accent);
    }
    text_at(x + 18, r0y + 4, 110, UI_FONT_SMALL, r0_active ? primary : muted, "Quick jump");
    if(!group_count) {
        text_at(x + 128, r0y + 4, w - 146, UI_FONT_SMALL, muted, "No games in current filter");
    }
    else {
        size_t sel = ui->jump_selected < group_count ? ui->jump_selected : 0;
        const int strip_x = x + 116;
        const int strip_w = w - 132;
        size_t start = sel > 3 ? sel - 3 : 0;
        int cx = strip_x;
        if(start > 0) {
            text_at(cx, r0y + 4, 14, UI_FONT_SMALL, muted, "<");
            cx += 14;
        }
        for(size_t i = start; i < group_count; ++i) {
            int chip_w = receiver_font_width(UI_FONT_SMALL, groups[i].label) + 12;
            if(chip_w < 24)
                chip_w = 24;
            if(cx + chip_w + 14 > strip_x + strip_w) {
                text_at(strip_x + strip_w - 12, r0y + 4, 12, UI_FONT_SMALL, muted, ">");
                break;
            }
            bool is_sel = i == sel;
            rounded_box(cx, r0y + 3, chip_w, 22, is_sel ? accent : border);
            text_center(cx, r0y + 4, chip_w, UI_FONT_SMALL,
                        is_sel ? background : primary, groups[i].label);
            cx += chip_w + 4;
        }
        char preview[192];
        const char *first_title = "";
        if(groups[sel].first < ui->visible_count && ui->visible[groups[sel].first] < count)
            first_title = games[ui->visible[groups[sel].first]].title;
        snprintf(preview, sizeof(preview), "%.11s (%u) · %.96s",
                 groups[sel].label, (unsigned)groups[sel].count, first_title);
        text_at(x + 18, r0y + 31, w - 36, UI_FONT_SMALL, r0_active ? accent : muted, preview);
    }

    /* Rows 1..5: View, Sort, Filter, Force VGA, Fast Boot */
    const int base_y = y + 104;
    const int row_h = 32;
    for(unsigned r = 1; r <= 5; ++r) {
        if(r >= 4 && !ui->visible_count)
            break;
        int ry = base_y + (int)(r - 1) * (row_h + 3);
        bool active = ui->games_options_row == r;
        if(active) {
            rounded_box(x + 8, ry, w - 16, row_h, selection);
            box(x + 8, ry + 4, 3, row_h - 8, accent);
        }
        const char *label = "";
        char val[96];
        val[0] = '\0';
        uint16_t val_color = active ? primary : muted;
        if(r == 1) {
            label = "View layout";
            snprintf(val, sizeof(val), "<  %s  >", receiver_ui_layout_name(ui->games_layout));
            val_color = active ? accent : primary;
        }
        else if(r == 2) {
            label = "Sort by";
            snprintf(val, sizeof(val), "<  %s  >", receiver_ui_sort_name(ui->game_sort));
            val_color = active ? accent : primary;
        }
        else if(r == 3) {
            label = "Filter";
            snprintf(val, sizeof(val), "<  %s  >", receiver_ui_filter_name(ui->filter));
            val_color = active ? accent : primary;
        }
        else if(r == 4) {
            label = "Force VGA (launch)";
            const struct gdemu_game *g = (ui->selected < ui->visible_count &&
                                          ui->visible[ui->selected] < count) ?
                &games[ui->visible[ui->selected]] : NULL;
            bool auto_on = g && g->force_vga != GDEMU_FORCE_VGA_DEFAULT ?
                (g->force_vga == GDEMU_FORCE_VGA_ON) : snapshot->force_vga;
            if(ui->launch_vga_override == GDEMU_FORCE_VGA_ON) {
                snprintf(val, sizeof(val), "<  Force On  >");
                val_color = green;
            }
            else if(ui->launch_vga_override == GDEMU_FORCE_VGA_OFF) {
                snprintf(val, sizeof(val), "<  Force Off  >");
                val_color = amber;
            }
            else {
                snprintf(val, sizeof(val), "<  Auto (%s)  >", auto_on ? "On" : "Off");
                val_color = active ? accent : muted;
            }
        }
        else if(r == 5) {
            label = "Fast boot (launch)";
            const struct gdemu_game *g = (ui->selected < ui->visible_count &&
                                          ui->visible[ui->selected] < count) ?
                &games[ui->visible[ui->selected]] : NULL;
            if(g && g->wince) {
                snprintf(val, sizeof(val), "BIOS (WinCE)");
                val_color = muted;
            }
            else if(ui->launch_fast_boot_override == GDEMU_FAST_BOOT_ON) {
                snprintf(val, sizeof(val), "<  Force On  >");
                val_color = green;
            }
            else if(ui->launch_fast_boot_override == GDEMU_FAST_BOOT_OFF) {
                snprintf(val, sizeof(val), "<  Force Off  >");
                val_color = amber;
            }
            else {
                bool auto_on = g && g->fast_boot != GDEMU_FAST_BOOT_DEFAULT ?
                    (g->fast_boot == GDEMU_FAST_BOOT_ON) : snapshot->fast_boot;
                snprintf(val, sizeof(val), "<  Auto (%s)  >", auto_on ? "On" : "Off");
                val_color = active ? accent : muted;
            }
        }
        text_at(x + 18, ry + 4, 196, UI_FONT_BODY, active ? primary : muted, label);
        text_right(x + 216, ry + 4, w - 234, UI_FONT_BODY, val_color, val);
    }
}

static void format_games_header(const struct receiver_ui *ui, char *out, size_t size) {
    const char *filter_name = receiver_ui_filter_name(ui->filter);
    enum receiver_ui_games_view view = ui->games_view;
    if(view == UI_GAMES_DISC_PICKER)
        view = ui->games_disc_parent;
    else if(view == UI_GAMES_OPTIONS)
        view = ui->games_options_parent;
    if(view == UI_GAMES_COLLECTION) {
        if(ui->game_sort != UI_SORT_SLOT)
            snprintf(out, size, "%s · %s", filter_name, receiver_ui_sort_name(ui->game_sort));
        else
            snprintf(out, size, "Filter / %s", filter_name);
    }
    else if(ui->game_sort != UI_SORT_SLOT) {
        snprintf(out, size, "%s · %s", filter_name, receiver_ui_sort_name(ui->game_sort));
    }
    else {
        snprintf(out, size, "%s", filter_name);
    }
}

static void draw_games_grid(const struct receiver_ui *ui,
                            const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;
    card(LEFT, CONTENT_TOP, w, CONTENT_H, false);

    char heading[GDEMU_TITLE_SIZE + 40];
    format_games_header(ui, heading, sizeof(heading));
    char count_string[24];
    snprintf(count_string, sizeof(count_string), "%u game%s", (unsigned)ui->visible_count,
             ui->visible_count == 1 ? "" : "s");

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    text_at(LEFT + 12, CONTENT_TOP + 3, 250, UI_FONT_BODY, primary, heading);
    if(ui->visible_count && ui->selected < ui->visible_count &&
       ui->visible[ui->selected] < count) {
        const struct gdemu_game *sel = &games[ui->visible[ui->selected]];
        char meta[96];
        format_game_meta(sel, meta, sizeof(meta));
        uint16_t vc = muted;
        const char *vb = game_video_badge(sel, &vc);
        char right_summary[192];
        if(vb)
            snprintf(right_summary, sizeof(right_summary), "%s · %s · %s",
                     meta, vb, count_string);
        else
            snprintf(right_summary, sizeof(right_summary), "%s · %s", meta, count_string);
        text_right(LEFT + 266, CONTENT_TOP + 6, w - 278, UI_FONT_SMALL,
                   sel->vga == GDEMU_VGA_NO ? amber : muted, right_summary);
    }
    else {
        text_right(LEFT + w - 97, CONTENT_TOP + 6, 84, UI_FONT_SMALL, muted, count_string);
    }
    box(LEFT + 8, CONTENT_TOP + 26, w - 16, 1, border);

    if(!ui->visible_count) {
        const char *error = gdemu_catalog_error();
        text_wrap(LEFT + 18, CONTENT_TOP + 60, w - 36, 5, UI_FONT_BODY, muted,
                  error ? error : "No games match this filter.");
        return;
    }

    static uint8_t cover_buf[GDEMU_COVER_VQ_BYTES];
    const int tile_w = 138, tile_h = 146, gap_x = 4, gap_y = 3;
    const int start_x = LEFT + 5, start_y = CONTENT_TOP + 29;
    for(size_t i = 0; i < RECEIVER_UI_GRID_VISIBLE && ui->scroll + i < ui->visible_count; ++i) {
        size_t index = ui->scroll + i;
        if(ui->visible[index] >= count)
            continue;
        size_t gidx = ui->visible[index];
        const struct gdemu_game *game = &games[gidx];
        int col = (int)(i % RECEIVER_UI_GRID_COLS);
        int row = (int)(i / RECEIVER_UI_GRID_COLS);
        int tx = start_x + col * (tile_w + gap_x);
        int ty = start_y + row * (tile_h + gap_y);
        bool active = index == ui->selected;

        rounded_box(tx, ty, tile_w, tile_h, active ? accent : border);
        rounded_box(tx + 1, ty + 1, tile_w - 2, tile_h - 2, active ? selection : background);

        const int box_size = 128;
        int ax = tx + (tile_w - box_size) / 2;
        int ay = ty + 2;
        size_t vq_bytes = 0;
        if(snapshot && (snapshot->grid_cover_mask & (1u << i)) &&
           snapshot->grid_cover_indices[i] == gidx)
            vq_bytes = gdemu_cached_cover_vq(gidx, cover_buf);
        int dim = cover_dim_from_bytes(vq_bytes);
        if(dim > 0) {
            int half = dim / 2;
            if(half < box_size)
                rounded_box(ax, ay, box_size, box_size, panel);
            int ox = ax + (box_size - half) / 2;
            int oy = ay + (box_size - half) / 2;
            draw_cover_vq_half(ox, oy, cover_buf, vq_bytes, false);
        }
        else {
            draw_cover_placeholder(ax, ay, box_size, game);
        }

        if(game->favorite)
            star(tx + tile_w - 17, ty + 4, amber);
        size_t dc = gdemu_game_disc_count(game);
        if(dc > 1) {
            char dbuf[16];
            snprintf(dbuf, sizeof(dbuf), "%uD", (unsigned)dc);
            rounded_box(tx + 4, ty + 4, 24, 16, panel);
            text_center(tx + 4, ty + 3, 24, UI_FONT_SMALL, accent, dbuf);
        }
        if(game->vga == GDEMU_VGA_NO && dim > 0)
            rounded_box(tx + 6, ty + 118, 9, 9, amber);

        text_center(tx + 4, ty + 130, tile_w - 8, UI_FONT_SMALL,
                    active ? primary : muted, game->title);
    }

    size_t total_rows = (ui->visible_count + RECEIVER_UI_GRID_COLS - 1u) / RECEIVER_UI_GRID_COLS;
    size_t row_scroll = ui->scroll / RECEIVER_UI_GRID_COLS;
    scrollbar(RIGHT - 8, start_y, 293, row_scroll, total_rows, RECEIVER_UI_GRID_ROWS);
}

static bool carousel_cover_for(size_t gidx, const struct receiver_ui_snapshot *snapshot,
                               uint8_t out[GDEMU_COVER_VQ_BYTES], size_t *bytes_out) {
    if(!snapshot)
        return false;
    for(size_t i = 0; i < 3; ++i) {
        if((snapshot->grid_cover_mask & (1u << i)) && snapshot->grid_cover_indices[i] == gidx) {
            size_t n = gdemu_cached_cover_vq(gidx, out);
            if(n) {
                *bytes_out = n;
                return true;
            }
        }
    }
    return false;
}

static void draw_games_carousel(const struct receiver_ui *ui,
                                const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;
    card(LEFT, CONTENT_TOP, w, CONTENT_H, false);

    char heading[GDEMU_TITLE_SIZE + 40];
    format_games_header(ui, heading, sizeof(heading));
    char right_label[48];
    if(ui->visible_count)
        snprintf(right_label, sizeof(right_label), "%u / %u",
                 (unsigned)(ui->selected + 1), (unsigned)ui->visible_count);
    else
        snprintf(right_label, sizeof(right_label), "0 games");
    text_at(LEFT + 12, CONTENT_TOP + 3, w - 120, UI_FONT_BODY, primary, heading);
    text_right(RIGHT - 104, CONTENT_TOP + 6, 92, UI_FONT_SMALL, muted, right_label);
    box(LEFT + 8, CONTENT_TOP + 26, w - 16, 1, border);

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    if(!ui->visible_count || ui->selected >= ui->visible_count ||
       ui->visible[ui->selected] >= count) {
        const char *error = gdemu_catalog_error();
        text_wrap(LEFT + 18, CONTENT_TOP + 60, w - 36, 5, UI_FONT_BODY, muted,
                  error ? error : "No games match this filter.");
        return;
    }

    static uint8_t cover_buf[GDEMU_COVER_VQ_BYTES];
    size_t cur_gidx = ui->visible[ui->selected];
    const struct gdemu_game *cur = &games[cur_gidx];

    /* Left (prev) 128x128 flanking cover when 2+ games */
    if(ui->visible_count > 1) {
        size_t prev_vis = ui->selected ? ui->selected - 1 : ui->visible_count - 1;
        size_t prev_gidx = ui->visible[prev_vis];
        if(prev_gidx < count) {
            const struct gdemu_game *prev = &games[prev_gidx];
            const int lx = LEFT + 16, ly = CONTENT_TOP + 80;
            text_center(lx, ly - 20, 128, UI_FONT_SMALL, muted, "<");
            box(lx - 1, ly - 1, 130, 130, border);
            size_t bytes = 0;
            if(carousel_cover_for(prev_gidx, snapshot, cover_buf, &bytes)) {
                int half = cover_dim_from_bytes(bytes) / 2;
                if(half < 128)
                    box(lx, ly, 128, 128, panel);
                draw_cover_vq_half(lx + (128 - half) / 2, ly + (128 - half) / 2,
                                   cover_buf, bytes, true);
            }
            else {
                draw_cover_placeholder(lx, ly, 128, prev);
            }
            text_wrap(lx, ly + 133, 128, 2, UI_FONT_SMALL, muted, prev->title);
        }
    }

    /* Right (next) 128x128 flanking cover when 3+ games */
    if(ui->visible_count > 2) {
        size_t next_vis = (ui->selected + 1) % ui->visible_count;
        size_t next_gidx = ui->visible[next_vis];
        if(next_gidx < count) {
            const struct gdemu_game *next = &games[next_gidx];
            const int rx = RIGHT - 16 - 128, ry = CONTENT_TOP + 80;
            text_center(rx, ry - 20, 128, UI_FONT_SMALL, muted, ">");
            box(rx - 1, ry - 1, 130, 130, border);
            size_t bytes = 0;
            if(carousel_cover_for(next_gidx, snapshot, cover_buf, &bytes)) {
                int half = cover_dim_from_bytes(bytes) / 2;
                if(half < 128)
                    box(rx, ry, 128, 128, panel);
                draw_cover_vq_half(rx + (128 - half) / 2, ry + (128 - half) / 2,
                                   cover_buf, bytes, true);
            }
            else {
                draw_cover_placeholder(rx, ry, 128, next);
            }
            text_wrap(rx, ry + 133, 128, 2, UI_FONT_SMALL, muted, next->title);
        }
    }

    /* Center 256x256 hero cover */
    const int cx = (WIDTH - 256) / 2;
    const int cy = CONTENT_TOP + 30;
    box(cx - 2, cy - 2, 260, 260, accent);
    box(cx - 1, cy - 1, 258, 258, background);
    size_t hero_bytes = 0;
    if(carousel_cover_for(cur_gidx, snapshot, cover_buf, &hero_bytes)) {
        int dim = cover_dim_from_bytes(hero_bytes);
        if(dim < 256)
            box(cx, cy, 256, 256, panel);
        draw_cover_vq(cx + (256 - dim) / 2, cy + (256 - dim) / 2, cover_buf, hero_bytes);
    }
    else {
        draw_cover_placeholder(cx, cy, 256, cur);
    }

    /* Centered selected-game title and metadata below hero cover */
    int title_y = cy + 258;
    int title_w = receiver_font_width(UI_FONT_BODY, cur->title);
    int max_tw = w - (cur->favorite ? 44 : 24);
    if(title_w > max_tw)
        title_w = max_tw;
    int tx = LEFT + (w - title_w - (cur->favorite ? 18 : 0)) / 2;
    text_at(tx, title_y, max_tw, UI_FONT_BODY, primary, cur->title);
    if(cur->favorite)
        star(tx + title_w + 5, title_y + 5, amber);

    char meta[96];
    format_game_meta(cur, meta, sizeof(meta));
    uint16_t vc = muted;
    const char *vb = game_video_badge(cur, &vc);
    char info[192];
    size_t ipos = (size_t)snprintf(info, sizeof(info), "%s", meta);
    if(cur->maker[0] && ipos + 4 < sizeof(info))
        ipos += (size_t)snprintf(info + ipos, sizeof(info) - ipos, " · %.28s", cur->maker);
    if(vb && ipos + 4 < sizeof(info))
        snprintf(info + ipos, sizeof(info) - ipos, " · %s", vb);
    text_center(LEFT + 12, title_y + 19, w - 24, UI_FONT_SMALL,
                cur->vga == GDEMU_VGA_NO ? amber : muted, info);
}

static void draw_games_large(const struct receiver_ui *ui,
                             const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;
    char heading[GDEMU_TITLE_SIZE + 40];
    format_games_header(ui, heading, sizeof(heading));
    char right_label[48];
    if(ui->visible_count) {
        size_t pages = (ui->visible_count + RECEIVER_UI_LARGE_COLS - 1u) / RECEIVER_UI_LARGE_COLS;
        size_t page = ui->scroll / RECEIVER_UI_LARGE_COLS + 1u;
        snprintf(right_label, sizeof(right_label), "%u / %u · %u games",
                 (unsigned)page, (unsigned)pages, (unsigned)ui->visible_count);
    }
    else {
        snprintf(right_label, sizeof(right_label), "0 games");
    }
    text_at(LEFT + 2, CONTENT_TOP, w - 160, UI_FONT_BODY, primary, heading);
    text_right(RIGHT - 154, CONTENT_TOP + 3, 152, UI_FONT_SMALL, muted, right_label);
    box(LEFT, CONTENT_TOP + 22, w, 1, border);

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    if(!ui->visible_count) {
        card(LEFT, CONTENT_TOP + 26, w, CONTENT_H - 26, false);
        const char *error = gdemu_catalog_error();
        text_wrap(LEFT + 18, CONTENT_TOP + 62, w - 36, 5, UI_FONT_BODY, muted,
                  error ? error : "No games match this filter.");
        return;
    }

    static uint8_t cover_buf[GDEMU_COVER_VQ_BYTES];
    const int card_w = (w - 12) / 2; /* 286 */
    const int card_y = CONTENT_TOP + 25; /* 111 */
    const int card_h = CONTENT_BOTTOM - card_y; /* 301 */
    for(size_t i = 0; i < RECEIVER_UI_LARGE_VISIBLE && ui->scroll + i < ui->visible_count; ++i) {
        size_t index = ui->scroll + i;
        if(ui->visible[index] >= count)
            continue;
        size_t gidx = ui->visible[index];
        const struct gdemu_game *game = &games[gidx];
        int cx0 = LEFT + (int)i * (card_w + 12);
        bool active = index == ui->selected;

        card(cx0, card_y, card_w, card_h, active);
        int ax = cx0 + (card_w - 256) / 2;
        int ay = card_y + 6;
        box(ax - 1, ay - 1, 258, 258, active ? accent : border);

        size_t bytes = 0;
        if(snapshot && (snapshot->grid_cover_mask & (1u << i)) &&
           snapshot->grid_cover_indices[i] == gidx)
            bytes = gdemu_cached_cover_vq(gidx, cover_buf);
        int dim = cover_dim_from_bytes(bytes);
        if(dim > 0) {
            if(dim < 256)
                box(ax, ay, 256, 256, background);
            draw_cover_vq(ax + (256 - dim) / 2, ay + (256 - dim) / 2, cover_buf, bytes);
        }
        else {
            draw_cover_placeholder(ax, ay, 256, game);
        }

        int ty = ay + 259;
        int tw = game->favorite ? card_w - 40 : card_w - 22;
        text_at(cx0 + 11, ty, tw, UI_FONT_SMALL, active ? primary : muted, game->title);
        if(game->favorite)
            star(cx0 + card_w - 24, ty + 2, amber);

        char meta[96];
        format_game_meta(game, meta, sizeof(meta));
        uint16_t vc = muted;
        const char *vb = game_video_badge(game, &vc);
        int badge_w = vb ? receiver_font_width(UI_FONT_SMALL, vb) + 8 : 0;
        text_at(cx0 + 11, ty + 17, card_w - 22 - badge_w, UI_FONT_SMALL, muted, meta);
        if(vb)
            text_right(cx0 + card_w - 11 - badge_w, ty + 17, badge_w, UI_FONT_SMALL, vc, vb);
    }
}

static void draw_games_compact(const struct receiver_ui *ui) {
    const int w = RIGHT - LEFT;
    card(LEFT, CONTENT_TOP, w, CONTENT_H, false);

    char heading[GDEMU_TITLE_SIZE + 40];
    format_games_header(ui, heading, sizeof(heading));
    char count_string[24];
    snprintf(count_string, sizeof(count_string), "%u game%s", (unsigned)ui->visible_count,
             ui->visible_count == 1 ? "" : "s");
    text_at(LEFT + 13, CONTENT_TOP + 3, w - 115, UI_FONT_BODY, primary, heading);
    text_right(LEFT + w - 100, CONTENT_TOP + 6, 86, UI_FONT_SMALL, muted, count_string);
    box(LEFT + 8, CONTENT_TOP + 27, w - 16, 1, border);

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    if(!ui->visible_count) {
        const char *error = gdemu_catalog_error();
        text_wrap(LEFT + 18, CONTENT_TOP + 60, w - 36, 5, UI_FONT_BODY, muted,
                  error ? error : "No games match this filter.");
        return;
    }

    for(size_t row = 0; row < RECEIVER_UI_COMPACT_ROWS && ui->scroll + row < ui->visible_count; ++row) {
        size_t index = ui->scroll + row;
        if(ui->visible[index] >= count)
            continue;
        const struct gdemu_game *game = &games[ui->visible[index]];
        const int y = CONTENT_TOP + 32 + (int)row * 24;
        bool active = index == ui->selected;
        if(active) {
            rounded_box(LEFT + 6, y, w - 22, 22, selection);
            box(LEFT + 6, y + 3, 3, 16, accent);
        }

        char slot[16];
        size_t dc = gdemu_game_disc_count(game);
        if(dc > 1)
            snprintf(slot, sizeof(slot), "%02u-%02u", (unsigned)gdemu_game_disc_slot(game, 0),
                     (unsigned)gdemu_game_disc_slot(game, dc - 1));
        else
            snprintf(slot, sizeof(slot), "%02u", (unsigned)game->slot);
        text_right(LEFT + 12, y + 2, 44, UI_FONT_SMALL, muted, slot);
        text_at(LEFT + 64, y + 2, 282, UI_FONT_SMALL, active ? primary : muted, game->title);

        if(game->region[0])
            text_center(LEFT + 350, y + 2, 34, UI_FONT_SMALL, muted, game->region);
        if(game->release_date[0]) {
            char yr[8];
            snprintf(yr, sizeof(yr), "%.4s", game->release_date);
            text_center(LEFT + 388, y + 2, 40, UI_FONT_SMALL, muted, yr);
        }
        uint16_t vc = muted;
        const char *vb = game_video_badge(game, &vc);
        if(vb)
            text_center(LEFT + 430, y + 2, 82, UI_FONT_SMALL, vc,
                        game->wince ? "WinCE" : vb);
        if(dc > 1) {
            char badge[12];
            snprintf(badge, sizeof(badge), "%uD", (unsigned)dc);
            text_center(LEFT + 516, y + 2, 26, UI_FONT_SMALL, active ? accent : muted, badge);
        }
        if(game->favorite)
            star(LEFT + w - 35, y + 4, amber);
    }
    scrollbar(RIGHT - 11, CONTENT_TOP + 32, 286, ui->scroll, ui->visible_count,
              RECEIVER_UI_COMPACT_ROWS);
}

static void draw_games(const struct receiver_ui *ui,
                       const struct receiver_ui_snapshot *snapshot) {
    if(ui->games_view == UI_GAMES_COLLECTIONS) {
        draw_filters(ui);
        return;
    }
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_GRID) {
        draw_games_grid(ui, snapshot);
        return;
    }
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_CAROUSEL) {
        draw_games_carousel(ui, snapshot);
        return;
    }
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_LARGE) {
        draw_games_large(ui, snapshot);
        return;
    }
    if(ui->games_layout == RECEIVER_GAMES_LAYOUT_COMPACT) {
        draw_games_compact(ui);
        return;
    }

    const int w = 298;
    card(LEFT, CONTENT_TOP, w, CONTENT_H, false);
    char count_string[24];
    snprintf(count_string, sizeof(count_string), "%u game%s", (unsigned)ui->visible_count,
             ui->visible_count == 1 ? "" : "s");
    char heading[GDEMU_TITLE_SIZE + 40];
    format_games_header(ui, heading, sizeof(heading));
    text_at(LEFT + 12, CONTENT_TOP + 4, w - 102, UI_FONT_BODY, primary, heading);
    text_right(LEFT + w - 92, CONTENT_TOP + 8, 78, UI_FONT_SMALL, muted, count_string);
    box(LEFT + 8, CONTENT_TOP + 31, w - 16, 1, border);

    size_t count;
    const struct gdemu_game *games = gdemu_games(&count);
    const struct gdemu_game *selected = NULL;
    size_t selected_game_index = 0;
    if(!ui->visible_count) {
        const char *error = gdemu_catalog_error();
        text_wrap(LEFT + 15, CONTENT_TOP + 60, w - 30, 5, UI_FONT_BODY, muted,
                  error ? error : "No games match this filter.");
    }

    for(size_t row = 0; row < RECEIVER_UI_GAME_ROWS && ui->scroll + row < ui->visible_count; ++row) {
        size_t index = ui->scroll + row;
        if(ui->visible[index] >= count)
            continue;
        size_t gidx = ui->visible[index];
        const struct gdemu_game *game = &games[gidx];
        const int y = CONTENT_TOP + 34 + (int)row * 32;
        bool active = index == ui->selected;
        if(active) {
            selected = game;
            selected_game_index = gidx;
            rounded_box(LEFT + 6, y, w - 22, 30, selection);
            box(LEFT + 6, y + 4, 3, 22, accent);
        }
        char slot[12];
        snprintf(slot, sizeof(slot), "%02u", (unsigned)game->slot);
        text_right(LEFT + 11, y + 5, 34, UI_FONT_SMALL, muted, slot);
        size_t dc = gdemu_game_disc_count(game);
        bool non_vga = game->vga == GDEMU_VGA_NO;
        int right_x = LEFT + w - 20;
        if(game->favorite) {
            star(right_x - 13, y + 8, amber);
            right_x -= 17;
        }
        if(dc > 1) {
            char badge[16];
            snprintf(badge, sizeof(badge), "%uD", (unsigned)dc);
            right_x -= 22;
            rounded_box(right_x, y + 6, 22, 18, border);
            text_center(right_x, y + 6, 22, UI_FONT_SMALL, active ? accent : muted, badge);
            right_x -= 3;
        }
        if(non_vga) {
            right_x -= 44;
            rounded_box(right_x, y + 6, 44, 18, border);
            text_center(right_x, y + 6, 44, UI_FONT_SMALL, amber, "No VGA");
            right_x -= 3;
        }
        text_at(LEFT + 52, y + 2, right_x - (LEFT + 52) - 2, UI_FONT_BODY,
                active ? primary : muted, game->title);
    }
    scrollbar(LEFT + w - 10, CONTENT_TOP + 34, 286, ui->scroll, ui->visible_count,
              RECEIVER_UI_GAME_ROWS);
    game_details(selected, selected_game_index, snapshot);
}

/* Composite the artwork's ARGB8888 pixels onto an RGB565 backdrop. */
static uint16_t artwork_color(uint32_t pixel, uint16_t backdrop) {
    unsigned alpha = pixel >> 24;
    unsigned inverse = 255 - alpha;
    unsigned r = ((pixel >> 19 & 31) * alpha + (backdrop >> 11) * inverse + 127) / 255;
    unsigned g = ((pixel >> 10 & 63) * alpha + (backdrop >> 5 & 63) * inverse + 127) / 255;
    unsigned b = ((pixel >> 3 & 31) * alpha + (backdrop & 31) * inverse + 127) / 255;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static uint32_t argb4444_to_8888(uint16_t raw_color) {
    uint32_t a = ((raw_color >> 12) & 15) * 17u;
    uint32_t r = ((raw_color >> 8) & 15) * 17u;
    uint32_t g = ((raw_color >> 4) & 15) * 17u;
    uint32_t b = (raw_color & 15) * 17u;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

static uint32_t pack_rgba(unsigned r, unsigned g, unsigned b, unsigned a) {
    if(r > 255) r = 255;
    if(g > 255) g = 255;
    if(b > 255) b = 255;
    if(a > 255) a = 255;
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static void draw_4bpp_icon(int x, int y, int scale, const uint8_t pixels[TARGET_ICON_COLOR_PIXELS],
                           const uint16_t palette[16], uint16_t backdrop) {
    uint32_t colors[16];
    for(unsigned i = 0; i < 16; ++i)
        colors[i] = argb4444_to_8888(palette[i]);
    for(int row = 0; row < 32; ++row) {
        for(int col = 0; col < 32; col += 2) {
            uint8_t byte = pixels[row * 16 + col / 2];
            uint32_t left = colors[byte >> 4];
            uint32_t right = colors[byte & 15];
            if(left >> 24)
                box(x + col * scale, y + row * scale, scale, scale,
                    artwork_color(left, backdrop));
            if(right >> 24)
                box(x + (col + 1) * scale, y + row * scale, scale, scale,
                    artwork_color(right, backdrop));
        }
    }
}

static void draw_mono_icon(int x, int y, int scale, const uint8_t bits[TARGET_ICON_MONO_BYTES],
                           uint16_t fg) {
    for(int row = 0; row < 32; ++row)
        for(int col = 0; col < 32; ++col)
            if(bits[row * 4 + (col >> 3)] & (0x80u >> (col & 7)))
                box(x + col * scale, y + row * scale, scale, scale, fg);
}

enum {
    VMU_FULL_W = 48,
    VMU_FULL_H = 74,
    VMU_COMPACT_W = 42,
    VMU_COMPACT_H = 58,
};

struct vmu_shell_palette {
    uint32_t body, outline, hi, mid_hi, shadow, seam, groove;
    uint32_t bezel, bezel_mid, ctrl, ctrl_hi, well;
};

static uint16_t checker_color(int sx, int sy) {
    return (((sx / 8) + (sy / 8)) & 1) ? RGB(66, 76, 92) : RGB(38, 46, 60);
}

static void vmu_shell_px(int x, int y, int scale, int lx, int ly, uint32_t rgba,
                         uint16_t backdrop, bool checkerboard) {
    int sx = x + lx * scale, sy = y + ly * scale;
    if(!checkerboard || (rgba >> 24) == 255) {
        box(sx, sy, scale, scale, artwork_color(rgba, backdrop));
        return;
    }
    for(int dy = 0; dy < scale; ++dy)
        for(int dx = 0; dx < scale; ++dx)
            framebuffer[(sy + dy) * WIDTH + (sx + dx)] =
                artwork_color(rgba, checker_color(sx + dx, sy + dy));
}

static void vmu_shell_rect(int x, int y, int scale, int lx, int ly, int w, int h,
                           uint32_t rgba, uint16_t backdrop, bool checkerboard) {
    if(!checkerboard || (rgba >> 24) == 255) {
        box(x + lx * scale, y + ly * scale, w * scale, h * scale,
            artwork_color(rgba, backdrop));
        return;
    }
    for(int py = ly; py < ly + h; ++py)
        for(int px = lx; px < lx + w; ++px)
            vmu_shell_px(x, y, scale, px, py, rgba, backdrop, true);
}

static void vmu_shell_colors(const struct target_appearance *app, struct vmu_shell_palette *pal) {
    unsigned r = 216, g = 222, b = 232, a = 255;
    if(app && app->use_custom_color) {
        r = app->red;
        g = app->green;
        b = app->blue;
        a = app->alpha;
    }
    unsigned luma = (r * 299u + g * 587u + b * 114u) / 1000u;
    unsigned outline_a = a > 204 ? a : 204;
    unsigned control_a = a > 228 ? a : 228;
    unsigned seam_a = a > 200 ? a : 200;
    pal->body = pack_rgba(r, g, b, a);
    if(luma < 55) {
        pal->outline = pack_rgba(r + 58, g + 64, b + 74, outline_a);
        pal->hi = pack_rgba(r + 74, g + 80, b + 92, a > 184 ? a : 184);
        pal->mid_hi = pack_rgba(r + 34, g + 38, b + 46, a > 165 ? a : 165);
        pal->shadow = pack_rgba(r * 55 / 100, g * 55 / 100, b * 55 / 100, outline_a);
        pal->seam = pack_rgba(r + 44, g + 50, b + 60, seam_a);
        pal->groove = pack_rgba(r + 28, g + 32, b + 40, a > 175 ? a : 175);
        pal->bezel = pack_rgba(20, 26, 36, 255);
        pal->bezel_mid = pack_rgba(38, 46, 60, 255);
        pal->ctrl = pack_rgba(r + 52, g + 58, b + 68, control_a);
        pal->ctrl_hi = pack_rgba(r + 92, g + 98, b + 112, control_a);
        pal->well = pack_rgba(r * 50 / 100, g * 50 / 100, b * 50 / 100, a > 180 ? a : 180);
    } else {
        pal->outline = pack_rgba(r * 38 / 100, g * 38 / 100, b * 38 / 100, outline_a);
        pal->hi = pack_rgba(r + (255 - r) * 46 / 100, g + (255 - g) * 46 / 100,
                            b + (255 - b) * 46 / 100, a);
        pal->mid_hi = pack_rgba(r + (255 - r) * 20 / 100, g + (255 - g) * 20 / 100,
                                b + (255 - b) * 20 / 100, a);
        pal->shadow = pack_rgba(r * 68 / 100, g * 68 / 100, b * 68 / 100, a);
        pal->seam = pack_rgba(r * 50 / 100, g * 50 / 100, b * 50 / 100, seam_a);
        pal->groove = pack_rgba(r * 78 / 100, g * 78 / 100, b * 78 / 100, a);
        pal->bezel = pack_rgba(26, 34, 46, 255);
        pal->bezel_mid = pack_rgba(46, 56, 72, 255);
        pal->ctrl = pack_rgba(r * 35 / 100, g * 35 / 100, b * 35 / 100, control_a);
        pal->ctrl_hi = pack_rgba(r * 64 / 100, g * 64 / 100, b * 64 / 100, control_a);
        pal->well = pack_rgba(r * 80 / 100, g * 80 / 100, b * 80 / 100, a);
    }
}

static void vmu_shell_empty_colors(bool warning, struct vmu_shell_palette *pal) {
    uint32_t acc = warning ? pack_rgba(232, 182, 74, 255) : pack_rgba(104, 118, 138, 255);
    *pal = (struct vmu_shell_palette){
        .body = pack_rgba(30, 38, 52, 224),
        .outline = acc,
        .hi = pack_rgba(44, 56, 74, 232),
        .mid_hi = pack_rgba(36, 46, 62, 224),
        .shadow = pack_rgba(20, 26, 38, 232),
        .seam = acc,
        .groove = pack_rgba(42, 52, 68, 224),
        .bezel = acc,
        .bezel_mid = pack_rgba(24, 32, 44, 255),
        .ctrl = acc,
        .ctrl_hi = pack_rgba(56, 70, 90, 240),
        .well = pack_rgba(22, 29, 40, 232),
    };
}

static void draw_vmu_silhouette(int x, int y, int scale, int w, int h, const uint8_t *insets,
                                bool full, const struct vmu_shell_palette *pal,
                                uint16_t backdrop, bool checkerboard) {
    for(int ly = 0; ly < h; ++ly) {
        int ins = insets[ly];
        int left = ins, right = w - 1 - ins;
        int prev_l = ly > 0 ? insets[ly - 1] : w;
        int prev_r = ly > 0 ? w - 1 - prev_l : -1;
        int next_l = ly + 1 < h ? insets[ly + 1] : w;
        int next_r = ly + 1 < h ? w - 1 - next_l : -1;
        for(int lx = left; lx <= right; ++lx) {
            bool is_edge = ly == 0 || ly == h - 1 || lx == left || lx == right ||
                           lx < prev_l || lx > prev_r || lx < next_l || lx > next_r;
            uint32_t c;
            if(is_edge)
                c = pal->outline;
            else if(ly == 1 || (ly <= (full ? 5 : 3) && lx <= left + 1) || lx == left + 1)
                c = pal->hi;
            else if(ly == h - 2 || lx == right - 1 || (full && ly >= h - 6 && lx >= right - 1))
                c = pal->shadow;
            else if(full ? (ly == 2 || ly == 3) : (ly == 2))
                c = pal->mid_hi;
            else
                c = pal->body;
            vmu_shell_px(x, y, scale, lx, ly, c, backdrop, checkerboard);
        }
    }
}

static void draw_vmu_lcd(int x, int y, int scale, int lcd_x, int lcd_y, int lcd_w,
                         int icon_x, int icon_y,
                         const uint8_t *color_pixels, const uint16_t *color_palette,
                         const uint8_t *mono_bits, bool warning) {
    int lx = x + lcd_x * scale, ly = y + lcd_y * scale;
    int ix = x + icon_x * scale, iy = y + icon_y * scale;
    if(color_pixels && color_palette) {
        uint16_t screen_bg = RGB(22, 30, 42);
        box(lx, ly, lcd_w * scale, 32 * scale, screen_bg);
        draw_4bpp_icon(ix, iy, scale, color_pixels, color_palette, screen_bg);
    } else if(mono_bits) {
        uint16_t lcd_bg = RGB(158, 178, 150);
        uint16_t lcd_sh = RGB(132, 152, 124);
        uint16_t lcd_ink = RGB(24, 38, 30);
        box(lx, ly, lcd_w * scale, 32 * scale, lcd_bg);
        box(lx, ly, lcd_w * scale, scale, lcd_sh);
        box(lx, ly, scale, 32 * scale, lcd_sh);
        draw_mono_icon(ix, iy, scale, mono_bits, lcd_ink);
    } else {
        box(lx, ly, lcd_w * scale, 32 * scale, RGB(18, 24, 34));
        if(warning) {
            static const uint8_t q[7] = {0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04};
            int ox = ix + 11 * scale, oy = iy + 9 * scale;
            for(int r = 0; r < 7; ++r)
                for(int c = 0; c < 5; ++c)
                    if(q[r] & (0x10u >> c))
                        box(ox + c * 2 * scale, oy + r * 2 * scale, 2 * scale, 2 * scale, amber);
        }
    }
}

/* Full-proportion 48x74 Dreamcast VMU (HKT-7000 with cap on) for the Customize preview. */
static void draw_vmu_shell_full(int x, int y, int scale, const struct target_appearance *app,
                                uint16_t backdrop, bool checkerboard,
                                const uint8_t *color_pixels, const uint16_t *color_palette,
                                const uint8_t *mono_bits) {
    static const uint8_t insets[VMU_FULL_H] = {
        /* Arched cap crown + beveled shoulders (rows 0..11) */
        10, 6, 4, 3, 2, 1, 1, 0, 0, 0, 0, 0,
        /* Horizontal cap seam with subtle side grip notch (row 12) */
        1,
        /* Body sides (rows 13..63) */
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        /* Chamfered/rounded lower corners & arched bottom (rows 64..73) */
        1, 1, 2, 2, 3, 4, 5, 6, 8, 11,
    };
    struct vmu_shell_palette pal;
    vmu_shell_colors(app, &pal);
    draw_vmu_silhouette(x, y, scale, VMU_FULL_W, VMU_FULL_H, insets, true, &pal, backdrop, checkerboard);

    /* Cap seam + lower ridge highlight + subtle cap side grips. */
    vmu_shell_rect(x, y, scale, 2, 12, VMU_FULL_W - 4, 1, pal.seam, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 2, 13, VMU_FULL_W - 4, 1, pal.hi, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 1, 7, pal.seam, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, VMU_FULL_W - 2, 7, pal.seam, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 1, 9, pal.seam, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, VMU_FULL_W - 2, 9, pal.seam, backdrop, checkerboard);

    /* Vertical front faceplate contour rails. */
    vmu_shell_rect(x, y, scale, 2, 15, 1, 49, pal.groove, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, VMU_FULL_W - 3, 15, 1, 49, pal.groove, backdrop, checkerboard);

    /* Recessed landscape LCD bezel (42x35 outer surrounding 38x32 LCD). */
    vmu_shell_rect(x, y, scale, 4, 15, 40, 1, pal.bezel, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 4, 49, 40, 1, pal.bezel, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 3, 16, 1, 33, pal.bezel, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 44, 16, 1, 33, pal.bezel, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 4, 16, 40, 1, pal.bezel_mid, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 4, 17, 1, 32, pal.bezel_mid, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 43, 17, 1, 32, pal.bezel_mid, backdrop, checkerboard);

    /* Subtle emblem groove below LCD. */
    vmu_shell_rect(x, y, scale, 21, 51, 6, 1, pal.groove, backdrop, checkerboard);

    /* Recessed circular D-pad well + 11x11 '+' D-pad on lower left. */
    for(int dy = -5; dy <= 5; ++dy)
        for(int dx = -5; dx <= 5; ++dx)
            if(dx * dx + dy * dy <= 30)
                vmu_shell_px(x, y, scale, 14 + dx, 60 + dy, pal.well, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 13, 55, 3, 11, pal.ctrl, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 9, 59, 11, 3, pal.ctrl, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 13, 55, pal.ctrl_hi, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 9, 59, pal.ctrl_hi, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 14, 60, pal.ctrl_hi, backdrop, checkerboard);

    /* SLEEP (left) & MODE (right) horizontal pill buttons upper-right. */
    vmu_shell_rect(x, y, scale, 26, 54, 4, 2, pal.ctrl, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 26, 54, pal.ctrl_hi, backdrop, checkerboard);
    vmu_shell_rect(x, y, scale, 34, 54, 4, 2, pal.ctrl, backdrop, checkerboard);
    vmu_shell_px(x, y, scale, 34, 54, pal.ctrl_hi, backdrop, checkerboard);

    /* B (left) & A (right) horizontally aligned round buttons below SLEEP & MODE. */
    for(int i = 0; i < 2; ++i) {
        int bx = i == 0 ? 26 : 34;
        vmu_shell_rect(x, y, scale, bx + 1, 59, 3, 1, pal.ctrl, backdrop, checkerboard);
        vmu_shell_rect(x, y, scale, bx, 60, 5, 3, pal.ctrl, backdrop, checkerboard);
        vmu_shell_rect(x, y, scale, bx + 1, 63, 3, 1, pal.ctrl, backdrop, checkerboard);
        vmu_shell_px(x, y, scale, bx + 1, 60, pal.ctrl_hi, backdrop, checkerboard);
    }

    /* Centered bottom lanyard notch. */
    vmu_shell_rect(x, y, scale, 22, 70, 4, 1, pal.seam, backdrop, checkerboard);

    draw_vmu_lcd(x, y, scale, 5, 17, 38, 8, 17, color_pixels, color_palette, mono_bits, false);
}

/* Compact 42x58 Dreamcast VMU silhouette for the 4x2 VMU grid cards. */
static void draw_vmu_shell_compact_frame(int x, int y, int scale,
                                         const struct vmu_shell_palette *pal,
                                         uint16_t backdrop) {
    static const uint8_t insets[VMU_COMPACT_H] = {
        /* Arched cap crown + beveled shoulders (rows 0..6) */
        8, 5, 3, 2, 1, 0, 0,
        /* Horizontal cap seam with side grip notch (row 7) */
        1,
        /* Body sides (rows 8..49) */
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        /* Chamfered/rounded lower corners & arched bottom (rows 50..57) */
        1, 1, 2, 3, 4, 5, 7, 10,
    };
    draw_vmu_silhouette(x, y, scale, VMU_COMPACT_W, VMU_COMPACT_H, insets, false, pal, backdrop, false);

    /* Cap seam + lower ridge highlight. */
    vmu_shell_rect(x, y, scale, 2, 7, VMU_COMPACT_W - 4, 1, pal->seam, backdrop, false);
    vmu_shell_rect(x, y, scale, 2, 8, VMU_COMPACT_W - 4, 1, pal->hi, backdrop, false);

    /* Recessed landscape LCD bezel (38x34 outer surrounding 36x32 LCD). */
    vmu_shell_rect(x, y, scale, 3, 9, 36, 1, pal->bezel, backdrop, false);
    vmu_shell_rect(x, y, scale, 3, 42, 36, 1, pal->bezel, backdrop, false);
    vmu_shell_rect(x, y, scale, 2, 10, 1, 32, pal->bezel, backdrop, false);
    vmu_shell_rect(x, y, scale, 39, 10, 1, 32, pal->bezel, backdrop, false);

    /* '+' D-pad on lower left. */
    vmu_shell_rect(x, y, scale, 11, 44, 3, 9, pal->ctrl, backdrop, false);
    vmu_shell_rect(x, y, scale, 8, 47, 9, 3, pal->ctrl, backdrop, false);
    vmu_shell_px(x, y, scale, 11, 44, pal->ctrl_hi, backdrop, false);
    vmu_shell_px(x, y, scale, 8, 47, pal->ctrl_hi, backdrop, false);
    vmu_shell_px(x, y, scale, 12, 48, pal->ctrl_hi, backdrop, false);

    /* SLEEP & MODE horizontal pill buttons upper-right. */
    vmu_shell_rect(x, y, scale, 23, 44, 4, 2, pal->ctrl, backdrop, false);
    vmu_shell_px(x, y, scale, 23, 44, pal->ctrl_hi, backdrop, false);
    vmu_shell_rect(x, y, scale, 30, 44, 4, 2, pal->ctrl, backdrop, false);
    vmu_shell_px(x, y, scale, 30, 44, pal->ctrl_hi, backdrop, false);

    /* B & A horizontally aligned round buttons below SLEEP & MODE. */
    for(int i = 0; i < 2; ++i) {
        int bx = i == 0 ? 23 : 30;
        vmu_shell_rect(x, y, scale, bx + 1, 48, 2, 1, pal->ctrl, backdrop, false);
        vmu_shell_rect(x, y, scale, bx, 49, 4, 2, pal->ctrl, backdrop, false);
        vmu_shell_rect(x, y, scale, bx + 1, 51, 2, 1, pal->ctrl, backdrop, false);
        vmu_shell_px(x, y, scale, bx + 1, 49, pal->ctrl_hi, backdrop, false);
    }

    /* Centered bottom lanyard notch. */
    vmu_shell_rect(x, y, scale, 19, 55, 4, 1, pal->seam, backdrop, false);
}

static void draw_vmu_shell_compact(int x, int y, const struct target_appearance *app,
                                   uint16_t backdrop,
                                   const uint8_t *color_pixels, const uint16_t *color_palette,
                                   const uint8_t *mono_bits) {
    struct vmu_shell_palette pal;
    vmu_shell_colors(app, &pal);
    draw_vmu_shell_compact_frame(x, y, 1, &pal, backdrop);
    draw_vmu_lcd(x, y, 1, 3, 10, 36, 5, 10, color_pixels, color_palette, mono_bits, false);
}

static void draw_vmu_shell_empty(int x, int y, bool warning, uint16_t backdrop) {
    struct vmu_shell_palette pal;
    vmu_shell_empty_colors(warning, &pal);
    draw_vmu_shell_compact_frame(x, y, 1, &pal, backdrop);
    draw_vmu_lcd(x, y, 1, 3, 10, 36, 5, 10, NULL, NULL, NULL, warning);
}

static void slot_label(char label[3], unsigned index) {
    label[0] = (char)('A' + index / 2);
    label[1] = (char)('1' + index % 2);
    label[2] = '\0';
}

static void vmu_card(const struct receiver_ui_slot *slot, unsigned index, unsigned game_frame,
                     bool selected, bool source, int x, int y, int h) {
    const int w = (RIGHT - LEFT - 12) / 2;
    const char *detail = "Scanning...";
    const char *title = "Checking VMU";
    uint16_t indicator = muted;
    char capacity[40];
    bool readable = slot->scanned && slot->info.presence == TARGET_READY && slot->info.readable;
    bool has_game_icon = readable && slot->info.game_icon_count > 0 && slot->info.game_icon_count <= 3;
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
                snprintf(capacity, sizeof(capacity),
                         has_game_icon ? "%u / %u free" : "%u / %u blocks free",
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

    int shell_x = x + 7, shell_y = y + (h - VMU_COMPACT_H) / 2;
    if(readable) {
        const struct target_info *info = &slot->info;
        const uint8_t *bios_icon = target_bios_icon(info->appearance.icon_shape);
        const uint8_t *color_px = info->has_custom_color_icon ? info->custom_color_pixels : NULL;
        const uint16_t *color_pal = info->has_custom_color_icon ? info->custom_color_palette : NULL;
        const uint8_t *mono = info->has_custom_mono_icon ? info->custom_mono_icon : bios_icon;
        draw_vmu_shell_compact(shell_x, shell_y, &info->appearance, panel,
                               color_px, color_pal, mono);
    } else {
        bool warning = slot->scanned && slot->info.presence == TARGET_READY && !slot->info.readable;
        draw_vmu_shell_empty(shell_x, shell_y, warning, panel);
    }

    if(has_game_icon) {
        const struct target_info *info = &slot->info;
        int gx = x + w - 44, gy = y + (h - 36) / 2;
        uint16_t game_bg = RGB(15, 20, 29);
        rounded_box(gx, gy, 36, 36, border);
        box(gx + 1, gy + 1, 34, 34, game_bg);
        unsigned frame = game_frame < info->game_icon_count ? game_frame : 0;
        draw_4bpp_icon(gx + 2, gy + 2, 1, info->game_icon_pixels[frame],
                       info->game_icon_palette, game_bg);
    }

    int text_x = x + 55;
    int text_right_edge = has_game_icon ? x + w - 48 : x + w - 10;
    char label[3];
    slot_label(label, index);
    text_at(text_x, y + 4, 32, UI_FONT_BODY, primary, label);
    text_at(text_x + 34, y + 8, text_right_edge - (text_x + 34), UI_FONT_SMALL, indicator, detail);
    text_at(text_x, y + h - 33, text_right_edge - text_x, UI_FONT_BODY,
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
    const int card_w = (RIGHT - LEFT - 12) / 2;
    int top = CONTENT_TOP + 6, pitch = 79, height = 73;
    unsigned selected = ui->vmu_selected;
    if(destination) {
        top = CONTENT_TOP + 34;
        pitch = 72;
        height = 66;
        selected = ui->vmu_destination;
        char source[3], heading[80], blocks[40];
        slot_label(source, ui->vmu_selected);
        snprintf(heading, sizeof(heading), "%s from %s / Choose destination",
                 operation_name(ui->vmu_operation), source);
        snprintf(blocks, sizeof(blocks), "%u blocks", (unsigned)ui->vmu_action_blocks);
        text_at(LEFT + 1, CONTENT_TOP + 4, 432, UI_FONT_BODY, primary, heading);
        text_right(RIGHT - 139, CONTENT_TOP + 9, 136, UI_FONT_SMALL, muted, blocks);
    }
    for(unsigned port = 0; port < 4; ++port)
        for(unsigned slot = 0; slot < 2; ++slot) {
            unsigned index = port * 2 + slot;
            vmu_card(&snapshot->slots[port][slot], index, ui->vmu_grid_frames[index],
                     selected == index, destination && ui->vmu_selected == index,
                     LEFT + (int)slot * (card_w + 12), top + (int)port * pitch, height);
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
    box(LEFT + 8, 154, w - 16, 1, border);
    text_at(LEFT + 76, 158, 168, UI_FONT_SMALL, muted, "Filename");
    text_at(LEFT + 250, 158, 56, UI_FONT_SMALL, muted, "Type");
    text_right(LEFT + 320, 158, 58, UI_FONT_SMALL, muted, "Blocks");
    text_at(LEFT + 392, 158, 158, UI_FONT_SMALL, muted, "Modified");
    if(!catalog->count)
        text_center(LEFT + 12, 248, w - 24, UI_FONT_BODY, muted, "This VMU is empty.");

    for(size_t row = 0; row < RECEIVER_UI_VMU_ROWS && ui->vmu_scroll + row < catalog->count; ++row) {
        size_t index = ui->vmu_scroll + row;
        const struct target_file *file = &catalog->files[index];
        const struct target_file_icon *icon = &catalog->icons[index];
        const int y = 178 + (int)row * 35;
        bool active = index == ui->vmu_file_selected;
        if(active) {
            rounded_box(LEFT + 6, y, w - 22, 34, selection);
            box(LEFT + 6, y + 4, 3, 26, accent);
        }
        checkbox(LEFT + 14, y + 9, ui->vmu_marked[index], accent);
        uint16_t icon_bg = RGB(15, 20, 29);
        box(LEFT + 36, y + 1, 32, 32, icon_bg);
        if(icon->valid) {
            draw_4bpp_icon(LEFT + 36, y + 1, 1, icon->pixels, icon->palette, icon_bg);
        } else {
            /* Subtle placeholder frame for files without a VMS icon. */
            box(LEFT + 36, y + 1, 32, 1, border);
            box(LEFT + 36, y + 32, 32, 1, border);
            box(LEFT + 36, y + 1, 1, 32, border);
            box(LEFT + 67, y + 1, 1, 32, border);
        }
        text_at(LEFT + 76, y + 5, 168, UI_FONT_BODY, active ? primary : muted, file->display_name);
        text_at(LEFT + 250, y + 9, 54, UI_FONT_SMALL, muted, file_type(file));
        if(file->protected_file) {
            /* Copy protection lock. */
            const int lock_x = LEFT + 306, lock_y = y + 11;
            box(lock_x + 2, lock_y, 6, 2, amber);
            box(lock_x + 1, lock_y + 1, 2, 5, amber);
            box(lock_x + 7, lock_y + 1, 2, 5, amber);
            box(lock_x, lock_y + 5, 10, 8, amber);
        }
        char blocks[12];
        snprintf(blocks, sizeof(blocks), "%u", file->blocks);
        text_right(LEFT + 320, y + 9, 58, UI_FONT_SMALL, muted, blocks);
        text_at(LEFT + 392, y + 9, 158, UI_FONT_SMALL, muted, modified_time(file));
    }
    scrollbar(RIGHT - 11, 179, 208, ui->vmu_scroll, catalog->count, RECEIVER_UI_VMU_ROWS);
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
    if(ui->vmu_details_available &&
       (details->has_header || details->short_description[0] || details->long_description[0])) {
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
    if(ui->vmu_details_available && details->application[0]) {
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

static void draw_vmu_format_confirm(const struct receiver_ui *ui,
                                    const struct receiver_ui_snapshot *snapshot) {
    const int x = 92, w = WIDTH - 184;
    card(x, 127, w, 255, true);
    char slot[3], heading[48], detail[72], warning[72];
    slot_label(slot, ui->vmu_selected);
    snprintf(heading, sizeof(heading), "Format %s?", slot);
    const struct receiver_ui_slot *selected = &snapshot->slots[ui->vmu_selected / 2][ui->vmu_selected % 2];
    if(selected->scanned && selected->info.readable && selected->info.capacity_known)
        snprintf(detail, sizeof(detail), "%u / %u blocks currently free",
                 selected->info.free_blocks, selected->info.total_blocks);
    else if(selected->scanned && !selected->info.readable)
        snprintf(detail, sizeof(detail), "Currently unformatted or unreadable");
    else
        snprintf(detail, sizeof(detail), "Standard 200-block Dreamcast VMU");
    snprintf(warning, sizeof(warning), "This permanently erases all files on %s.", slot);
    text_center(x + 16, 148, w - 32, UI_FONT_TITLE, primary, heading);
    text_center(x + 16, 190, w - 32, UI_FONT_BODY, muted, detail);
    box(x + 16, 224, w - 32, 1, border);
    text_center(x + 16, 252, w - 32, UI_FONT_BODY, amber, warning);
    text_center(x + 16, 294, w - 32, UI_FONT_SMALL, muted,
                "Initializes a clean 200-block Dreamcast filesystem.");
    text_center(x + 16, 326, w - 32, UI_FONT_SMALL, muted,
                "Keep the VMU connected until formatting finishes.");
}

static void draw_customize_bar(int x, int y, int w, uint8_t value, uint16_t fill, bool active) {
    box(x, y, w, 10, border);
    box(x + 1, y + 1, w - 2, 8, RGB(15, 20, 29));
    int filled = (int)((unsigned)value * (unsigned)(w - 2) / 255u);
    if(filled > 0)
        box(x + 1, y + 1, filled, 8, active ? fill : muted);
}

static void draw_vmu_customize(const struct receiver_ui *ui,
                               const struct receiver_ui_snapshot *snapshot) {
    const int left_x = LEFT, left_w = 212;
    const int right_x = LEFT + 224, right_w = RIGHT - right_x;
    card(left_x, 114, left_w, 278, false);
    card(right_x, 114, right_w, 278, false);

    char slot[3], heading[36];
    slot_label(slot, ui->vmu_selected);
    snprintf(heading, sizeof(heading), "%s / Preview", slot);
    text_at(left_x + 14, 120, left_w - 28, UI_FONT_BODY, primary, heading);
    box(left_x + 8, 148, left_w - 16, 1, border);

    text_at(right_x + 14, 120, right_w - 28, UI_FONT_BODY, primary, "Customize VMU");
    box(right_x + 8, 148, right_w - 16, 1, border);

    const struct target_appearance *app = &ui->vmu_customize_appearance;
    const struct receiver_ui_slot *cur_slot =
        &snapshot->slots[ui->vmu_selected / 2][ui->vmu_selected % 2];

    /* Live 2x full-proportion Dreamcast VMU shell preview (96x148) over an alpha checkerboard. */
    const int box_w = 112, box_h = 156;
    const int bx = left_x + (left_w - box_w) / 2, by = 151;
    rounded_box(bx - 1, by - 1, box_w + 2, box_h + 2, border);
    for(int row = 0; row < box_h; ++row)
        for(int col = 0; col < box_w; ++col)
            framebuffer[(by + row) * WIDTH + (bx + col)] = checker_color(bx + col, by + row);
    const int px = bx + (box_w - VMU_FULL_W * 2) / 2;
    const int py = by + (box_h - VMU_FULL_H * 2) / 2;

    bool custom_active = ui->vmu_customize_has_icondata && !ui->vmu_customize_clear_icondata;
    bool preview_custom = custom_active && ui->vmu_customize_row != 0 &&
                          (cur_slot->info.has_custom_color_icon || cur_slot->info.has_custom_mono_icon);
    const uint8_t *color_px = preview_custom && cur_slot->info.has_custom_color_icon ?
        cur_slot->info.custom_color_pixels : NULL;
    const uint16_t *color_pal = color_px ? cur_slot->info.custom_color_palette : NULL;
    const uint8_t *mono = preview_custom && cur_slot->info.has_custom_mono_icon ?
        cur_slot->info.custom_mono_icon : target_bios_icon(app->icon_shape);
    draw_vmu_shell_full(px, py, 2, app, panel, true, color_px, color_pal, mono);

    char icon_caption[48], color_caption[40];
    if(preview_custom)
        snprintf(icon_caption, sizeof(icon_caption), "ICONDATA_VMS");
    else
        snprintf(icon_caption, sizeof(icon_caption), "#%u  %s",
                 (unsigned)app->icon_shape, receiver_ui_vmu_icon_name(app->icon_shape));
    text_center(left_x + 10, 311, left_w - 20, UI_FONT_BODY, primary, icon_caption);

    if(app->use_custom_color)
        snprintf(color_caption, sizeof(color_caption), "#%02X%02X%02X  A:%u",
                 (unsigned)app->red, (unsigned)app->green, (unsigned)app->blue,
                 (unsigned)app->alpha);
    else
        snprintf(color_caption, sizeof(color_caption), "Default color");
    text_center(left_x + 10, 335, left_w - 20, UI_FONT_SMALL, muted, color_caption);

    if(ui->vmu_customize_has_icondata) {
        const char *note = ui->vmu_customize_clear_icondata ?
            "ICONDATA_VMS will be removed on Apply." :
            "ICONDATA_VMS overrides the built-in icon.";
        text_wrap(left_x + 14, 354, left_w - 28, 2, UI_FONT_SMALL,
                  ui->vmu_customize_clear_icondata ? green : amber, note);
    }

    /* Right panel rows. */
    const unsigned rows = ui->vmu_customize_has_icondata ? 7 : 6;
    for(unsigned row = 0; row < rows; ++row) {
        int ry = 152 + (int)row * 30;
        bool active = row == ui->vmu_customize_row;
        if(active) {
            rounded_box(right_x + 6, ry, right_w - 12, 27, selection);
            box(right_x + 6, ry + 4, 3, 19, accent);
        }
        if(row == 0) {
            char val[48];
            snprintf(val, sizeof(val), "< #%u %s >",
                     (unsigned)app->icon_shape, receiver_ui_vmu_icon_name(app->icon_shape));
            text_at(right_x + 16, ry + 1, 118, UI_FONT_BODY, active ? primary : muted, "Icon shape");
            text_right(right_x + 136, ry + 1, right_w - 152, UI_FONT_BODY,
                       active ? accent : primary, val);
        } else if(row == 1) {
            int match = receiver_ui_vmu_preset_match(app);
            const char *pname = match >= 0 ? receiver_ui_vmu_preset((size_t)match).name : "Custom";
            char val[40];
            snprintf(val, sizeof(val), "< %s >", pname);
            text_at(right_x + 16, ry + 1, 118, UI_FONT_BODY, active ? primary : muted, "Color");
            text_right(right_x + 136, ry + 1, right_w - 152, UI_FONT_BODY,
                       active ? accent : primary, val);
        } else if(row >= 2 && row <= 5) {
            static const char *const labels[4] = {"Red", "Green", "Blue", "Opacity"};
            const uint16_t fills[4] = {RGB(220, 72, 72), RGB(76, 198, 108), RGB(74, 154, 240), primary};
            uint8_t val = row == 2 ? app->red : row == 3 ? app->green :
                          row == 4 ? app->blue : app->alpha;
            char num[12];
            if(app->use_custom_color)
                snprintf(num, sizeof(num), "%u", (unsigned)val);
            else
                snprintf(num, sizeof(num), "--");
            text_at(right_x + 16, ry + 1, 96, UI_FONT_BODY, active ? primary : muted, labels[row - 2]);
            draw_customize_bar(right_x + 118, ry + 9, right_w - 190,
                               app->use_custom_color ? val : 0, fills[row - 2],
                               app->use_custom_color);
            text_right(right_x + right_w - 64, ry + 1, 48, UI_FONT_BODY,
                       app->use_custom_color ? (active ? accent : primary) : muted, num);
        } else {
            text_at(right_x + 16, ry + 1, 148, UI_FONT_BODY,
                    ui->vmu_customize_clear_icondata ? amber : (active ? primary : muted),
                    "Custom icon");
            text_right(right_x + 168, ry + 1, right_w - 184, UI_FONT_BODY,
                       ui->vmu_customize_clear_icondata ? amber : (active ? accent : primary),
                       ui->vmu_customize_clear_icondata ? "< Remove >" : "< Keep >");
        }
    }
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
        case UI_VMU_FORMAT_CONFIRM: draw_vmu_format_confirm(ui, snapshot); break;
        case UI_VMU_CUSTOMIZE: draw_vmu_customize(ui, snapshot); break;
    }
}

static void draw_connection(const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;

    /* Console identity card (Name, Hostname, 64-bit Console ID) */
    char cid_label[32] = "";
    if(snapshot->console_id[0])
        snprintf(cid_label, sizeof(cid_label), "ID %s", snapshot->console_id);
    card(LEFT, CONTENT_TOP + 6, w, 100, false);
    text_at(LEFT + 15, CONTENT_TOP + 12, 180, UI_FONT_BODY, primary, "Console");
    if(cid_label[0])
        text_right(LEFT + 195, CONTENT_TOP + 15, w - 210, UI_FONT_SMALL, muted, cid_label);
    box(LEFT + 15, CONTENT_TOP + 40, w - 30, 1, border);
    text_at(LEFT + 15, CONTENT_TOP + 46, 120, UI_FONT_BODY, muted, "Name");
    text_right(LEFT + 140, CONTENT_TOP + 46, w - 155, UI_FONT_BODY,
               snapshot->console_name[0] ? primary : muted,
               snapshot->console_name[0] ? snapshot->console_name : "Not set");
    text_at(LEFT + 15, CONTENT_TOP + 74, 120, UI_FONT_BODY, muted, "Hostname");
    text_right(LEFT + 140, CONTENT_TOP + 74, w - 155, UI_FONT_BODY,
               snapshot->hostname[0] ? accent : muted,
               snapshot->hostname[0] ? snapshot->hostname : "Not set");

    /* Network card (IP, MAC, status) */
    const bool connected = snapshot->has_address && (!snapshot->modem || snapshot->modem_connected);
    const char *network = snapshot->modem ? "DreamPi modem" :
        snapshot->ethernet ? "Ethernet adapter" : "Network";
    const char *state = connected ? "Ready" : snapshot->waiting_to_dial ? "Ready to dial" :
        snapshot->modem && snapshot->modem_connected ? "Connecting" :
        snapshot->ethernet ? "No IP address" : "Unavailable";
    card(LEFT, CONTENT_TOP + 116, w, 106, false);
    text_at(LEFT + 15, CONTENT_TOP + 122, 300, UI_FONT_BODY, primary, network);
    text_right(RIGHT - 190, CONTENT_TOP + 125, 175, UI_FONT_SMALL, connected ? green : muted, state);
    box(LEFT + 15, CONTENT_TOP + 150, w - 30, 1, border);
    if(connected) {
        bool has_lan_ip = snapshot->lan_ip[0] && strcmp(snapshot->lan_ip, snapshot->ip) != 0;
        bool dreampi_nat_only = snapshot->modem && !snapshot->lan_ip[0] &&
            strncmp(snapshot->ip, "10.", 3) == 0;
        char address[64];
        snprintf(address, sizeof(address), "%s  %s",
                 dreampi_nat_only ? "PPP" : "IP",
                 has_lan_ip ? snapshot->lan_ip : snapshot->ip);
        bool has_right = snapshot->mac[0] || has_lan_ip;
        text_at(LEFT + 15, CONTENT_TOP + 158, has_right ? 250 : w - 30, UI_FONT_BODY, accent, address);
        if(snapshot->mac[0]) {
            char mac_line[32];
            snprintf(mac_line, sizeof(mac_line), "MAC  %s", snapshot->mac);
            text_right(LEFT + 270, CONTENT_TOP + 161, w - 285, UI_FONT_SMALL, muted, mac_line);
        } else if(has_lan_ip) {
            char ppp_line[32];
            snprintf(ppp_line, sizeof(ppp_line), "PPP  %s", snapshot->ip);
            text_right(LEFT + 270, CONTENT_TOP + 161, w - 285, UI_FONT_SMALL, muted, ppp_line);
        }
        text_at(LEFT + 15, CONTENT_TOP + 190, w - 30, UI_FONT_SMALL, muted,
                dreampi_nat_only ? "Auto-discover on LAN or connect to DreamPi LAN IP (usually .98)." :
                                   "Discover on LAN or use --host (TCP 17421).");
    } else {
        const char *network_hint = snapshot->waiting_to_dial ? "Press A to dial DreamPi." :
            snapshot->modem && snapshot->modem_connected ? "Negotiating an IPv4 address." :
            snapshot->modem ? "Restart DreamPilot to dial again." :
            snapshot->ethernet ? "Check the network link and DHCP." :
                                 "Connect a network adapter or a modem and restart.";
        if(snapshot->mac[0]) {
            text_at(LEFT + 15, CONTENT_TOP + 158, w - 30, UI_FONT_BODY, muted, network_hint);
            char mac_line[32];
            snprintf(mac_line, sizeof(mac_line), "MAC  %s", snapshot->mac);
            text_at(LEFT + 15, CONTENT_TOP + 190, w - 30, UI_FONT_SMALL, muted, mac_line);
        } else {
            text_wrap(LEFT + 15, CONTENT_TOP + 158, w - 30, 2, UI_FONT_BODY, muted, network_hint);
        }
    }

    /* Serial card */
    card(LEFT, CONTENT_TOP + 232, w, 86, false);
    text_at(LEFT + 15, CONTENT_TOP + 238, 240, UI_FONT_BODY, primary, "Serial");
    text_right(RIGHT - 190, CONTENT_TOP + 241, 175, UI_FONT_SMALL, snapshot->serial ? green : muted,
               snapshot->serial ? "Ready" : snapshot->serial_in_use ? "In use" : "Unavailable");
    box(LEFT + 15, CONTENT_TOP + 266, w - 30, 1, border);
    text_at(LEFT + 15, CONTENT_TOP + 276, w - 30, UI_FONT_SMALL,
            snapshot->serial ? primary : muted,
            snapshot->serial ? "57600 baud (8N1) / Rear serial port (auto-discover or --serial)" :
            snapshot->serial_in_use ? "Serial port reserved by dcload-serial." :
                                      "Serial transport unavailable.");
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
    bool regions = ui->system_view == UI_SYSTEM_ZONE_REGIONS;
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

static void system_row(int y, const char *label, const char *value,
                       uint16_t value_color, bool active, bool destructive) {
    const int w = RIGHT - LEFT;
    if(active) {
        rounded_box(LEFT + 6, y, w - 22, 27, selection);
        box(LEFT + 6, y + 4, 3, 19, accent);
    }
    uint16_t label_color = destructive ? amber : (active ? primary : muted);
    text_at(LEFT + 16, y + 1, 210, UI_FONT_BODY, label_color, label);
    if(value && value[0])
        text_right(LEFT + 228, y + 1, w - 252, UI_FONT_BODY, value_color, value);
}

static void draw_system_overview(const struct receiver_ui *ui,
                                 const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;
    card(LEFT, CONTENT_TOP, w, CONTENT_H, false);
    text_at(LEFT + 14, CONTENT_TOP + 6, 180, UI_FONT_BODY, primary, "System");
    if(snapshot->console_id[0]) {
        char cid[32];
        snprintf(cid, sizeof(cid), "ID %s", snapshot->console_id);
        text_right(LEFT + 200, CONTENT_TOP + 9, w - 216, UI_FONT_SMALL, muted, cid);
    }
    box(LEFT + 8, CONTENT_TOP + 33, w - 16, 1, border);

    const char *clock_mode = "NTP / Offline";
    uint16_t clock_color = muted;
    switch(snapshot->clock_status) {
        case CLOCK_MANUAL: clock_mode = "Manual"; clock_color = primary; break;
        case CLOCK_OFFLINE: break;
        case CLOCK_SYNCING: clock_mode = "NTP / Syncing"; clock_color = accent; break;
        case CLOCK_RETRYING: clock_mode = "NTP / Retrying"; clock_color = amber; break;
        case CLOCK_SYNCED: clock_mode = "NTP / Synchronized"; clock_color = green; break;
    }

    char date_time[32];
    if(snapshot->local_time.valid)
        snprintf(date_time, sizeof(date_time), "%04u-%02u-%02u %02u:%02u",
                 (unsigned)snapshot->local_time.year, (unsigned)snapshot->local_time.month,
                 (unsigned)snapshot->local_time.day, (unsigned)snapshot->local_time.hour,
                 (unsigned)snapshot->local_time.minute);
    else
        snprintf(date_time, sizeof(date_time), "%s",
                 snapshot->clock[0] ? snapshot->clock : "--:--");

    const char *zone = receiver_zone_name(snapshot->timezone);

    const char *checkpoint_value = "Off";
    uint16_t checkpoint_color = muted;
    if(snapshot->checkpoint) {
        checkpoint_value = "On";
        checkpoint_color = primary;
        switch(snapshot->checkpoint_status) {
            case RECEIVER_SETTINGS_OK:
                checkpoint_value = "On / Current"; checkpoint_color = green; break;
            case RECEIVER_SETTINGS_MISSING:
                if(snapshot->clock_status == CLOCK_SYNCED) {
                    checkpoint_value = "On / No BIOS record";
                    checkpoint_color = amber;
                }
                break;
            case RECEIVER_SETTINGS_FULL:
                checkpoint_value = "On / Flash full"; checkpoint_color = amber; break;
            case RECEIVER_SETTINGS_UNAVAILABLE:
            case RECEIVER_SETTINGS_IO_ERROR:
            case RECEIVER_SETTINGS_INVALID:
                checkpoint_value = "On / Update failed"; checkpoint_color = amber; break;
        }
    }

    const bool sys_ok = snapshot->system_settings_available;
    const size_t scroll = ui->system_scroll;
    for(size_t row = 0; row < RECEIVER_UI_SYSTEM_ROWS && scroll + row < UI_SYSTEM_ITEM_COUNT; ++row) {
        size_t item = scroll + row;
        int y = CONTENT_TOP + 38 + (int)row * 35;
        bool active = item == ui->system_selected;
        switch(item) {
            case UI_SYSTEM_CONSOLE_NAME:
                system_row(y, "Console name",
                           snapshot->console_name[0] ? snapshot->console_name : "Not set",
                           snapshot->console_name[0] ? primary : muted, active, false);
                break;
            case UI_SYSTEM_HOSTNAME:
                system_row(y, "Hostname",
                           snapshot->hostname[0] ? snapshot->hostname : "Not set",
                           snapshot->hostname[0] ? accent : muted, active, false);
                break;
            case UI_SYSTEM_CLOCK_MODE:
                system_row(y, "Clock sync", clock_mode, clock_color, active, false);
                break;
            case UI_SYSTEM_DATE_TIME:
                system_row(y, "Date & time", date_time,
                           snapshot->local_time.valid ? primary : muted, active, false);
                break;
            case UI_SYSTEM_TIMEZONE:
                system_row(y, "Time zone", zone ? zone : "UTC",
                           snapshot->ntp_enabled ? accent : muted, active, false);
                break;
            case UI_SYSTEM_CHECKPOINT:
                system_row(y, "BIOS checkpoint", checkpoint_value, checkpoint_color, active, false);
                break;
            case UI_SYSTEM_LANGUAGE_ITEM:
                system_row(y, "Language",
                           sys_ok ? receiver_ui_language_name(snapshot->system_settings.language) : "Unavailable",
                           sys_ok ? primary : muted, active, false);
                break;
            case UI_SYSTEM_AUDIO:
                system_row(y, "Audio output",
                           sys_ok ? (snapshot->system_settings.stereo ? "Stereo" : "Mono") : "Unavailable",
                           sys_ok ? primary : muted, active, false);
                break;
            case UI_SYSTEM_AUTOSTART:
                system_row(y, "Auto start",
                           sys_ok ? (snapshot->system_settings.autostart ? "On" : "Off") : "Unavailable",
                           sys_ok ? primary : muted, active, false);
                break;
            case UI_SYSTEM_FORCE_VGA: {
                char vga_label[40];
                snprintf(vga_label, sizeof(vga_label), "%s (%s)",
                         snapshot->force_vga ? "On" : "Off",
                         snapshot->vga_cable ? "VGA cable" : "Non-VGA");
                system_row(y, "Force VGA", vga_label,
                           snapshot->force_vga ? (snapshot->vga_cable ? green : amber) : muted,
                           active, false);
                break;
            }
            case UI_SYSTEM_FAST_BOOT:
                system_row(y, "Fast boot",
                           snapshot->fast_boot ? "On (skip intro)" : "Off (retail BIOS)",
                           snapshot->fast_boot ? green : muted,
                           active, false);
                break;
            case UI_SYSTEM_GAMES_VIEW:
                system_row(y, "Default games view",
                           receiver_ui_layout_name(snapshot->default_games_layout),
                           accent, active, false);
                break;
            case UI_SYSTEM_EXIT_BIOS:
                system_row(y, "Exit to Dreamcast BIOS", NULL, amber, active, true);
                break;
        }
    }
    scrollbar(RIGHT - 11, CONTENT_TOP + 39, 276, scroll, UI_SYSTEM_ITEM_COUNT,
              RECEIVER_UI_SYSTEM_ROWS);
}

static void draw_text_editor(const struct receiver_ui *ui,
                             const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;
    const size_t max_len = ui->text_edit_hostname ? RECEIVER_HOSTNAME_MAX : RECEIVER_NAME_MAX;
    card(LEFT, 114, w, 278, false);
    text_at(LEFT + 14, 120, 260, UI_FONT_BODY, primary,
            ui->text_edit_hostname ? "System / Hostname" : "System / Console name");
    char meta[48];
    if(snapshot->keyboard_connected)
        snprintf(meta, sizeof(meta), "Keyboard ready  ·  %u/%u",
                 (unsigned)ui->text_edit_len, (unsigned)max_len);
    else
        snprintf(meta, sizeof(meta), "%u / %u",
                 (unsigned)ui->text_edit_len, (unsigned)max_len);
    text_right(LEFT + 280, 123, w - 294, UI_FONT_SMALL,
               snapshot->keyboard_connected ? green : muted, meta);
    box(LEFT + 8, 147, w - 16, 1, border);

    /* Text input field with cursor caret */
    const int input_x = LEFT + 14, input_y = 154, input_w = w - 28, input_h = 34;
    rounded_box(input_x, input_y, input_w, input_h, accent);
    rounded_box(input_x + 1, input_y + 1, input_w - 2, input_h - 2, background);
    if(ui->text_edit_len > 0)
        text_at(input_x + 10, input_y + 5, input_w - 20, UI_FONT_BODY, primary, ui->text_edit);
    else
        text_at(input_x + 10, input_y + 5, input_w - 20, UI_FONT_BODY, muted,
                "(empty clears saved value)");
    char prefix[RECEIVER_NAME_MAX + 1];
    size_t cursor = ui->text_edit_cursor <= ui->text_edit_len ? ui->text_edit_cursor : ui->text_edit_len;
    memcpy(prefix, ui->text_edit, cursor);
    prefix[cursor] = '\0';
    int caret_x = input_x + 10 + receiver_font_width(UI_FONT_BODY, prefix);
    if(caret_x > input_x + input_w - 8)
        caret_x = input_x + input_w - 8;
    box(caret_x, input_y + 6, 2, 22, accent);

    if(ui->text_edit_error[0])
        text_at(input_x, 191, input_w, UI_FONT_SMALL, amber, ui->text_edit_error);
    else
        text_at(input_x, 191, input_w, UI_FONT_SMALL, muted,
                ui->text_edit_hostname ? "Stored in ISP flash 0xE0 (letters, digits, - . _)" :
                                         "Stored in game settings flash (partition 3)");

    /* On-screen keyboard (rows 0..3 character keys, row 4 action bar) */
    const int grid_x = LEFT + 14;
    const int grid_w = w - 28;
    for(unsigned row = 0; row < 5; ++row) {
        unsigned cols = receiver_ui_osk_row_len(ui->text_edit_hostname, row);
        if(!cols)
            continue;
        int y = 214 + (int)row * 34;
        int gap = 4;
        int cell_w = (grid_w - (int)(cols - 1) * gap) / (int)cols;
        int total_w = (int)cols * cell_w + (int)(cols - 1) * gap;
        int start_x = grid_x + (grid_w - total_w) / 2;
        for(unsigned col = 0; col < cols; ++col) {
            int x = start_x + (int)col * (cell_w + gap);
            bool active = ui->osk_row == row && ui->osk_col == col;
            bool is_save = row == 4 && col + 1 == cols;
            uint16_t edge = active ? accent : is_save ? green : border;
            uint16_t fill = active ? selection : background;
            rounded_box(x, y, cell_w, 30, edge);
            rounded_box(x + (active ? 2 : 1), y + (active ? 2 : 1),
                        cell_w - (active ? 4 : 2), 30 - (active ? 4 : 2), fill);
            char scratch[8];
            const char *label = receiver_ui_osk_label(ui->text_edit_hostname, ui->osk_page,
                                                      row, col, scratch);
            uint16_t color = is_save && !active ? green : primary;
            text_center(x, y + 3, cell_w, row == 4 ? UI_FONT_SMALL : UI_FONT_BODY, color, label);
        }
    }
}

static void clock_field_box(int x, int w, const char *label, const char *value, bool active) {
    text_center(x, 172, w, UI_FONT_SMALL, active ? accent : muted, label);
    rounded_box(x, 196, w, 58, active ? accent : border);
    rounded_box(x + (active ? 2 : 1), 196 + (active ? 2 : 1),
                w - (active ? 4 : 2), 58 - (active ? 4 : 2), active ? selection : background);
    text_center(x, 211, w, UI_FONT_TITLE, primary, value);
}

static void draw_clock_editor(const struct receiver_ui *ui,
                              const struct receiver_ui_snapshot *snapshot) {
    const int w = RIGHT - LEFT;
    card(LEFT, 114, w, 278, false);
    text_at(LEFT + 14, 120, w - 28, UI_FONT_BODY, primary, "System / Set date & time");
    box(LEFT + 8, 147, w - 16, 1, border);

    char year[8], month[4], day[4], hour[4], minute[4];
    snprintf(year, sizeof(year), "%04u", (unsigned)ui->clock_edit.year);
    snprintf(month, sizeof(month), "%02u", (unsigned)ui->clock_edit.month);
    snprintf(day, sizeof(day), "%02u", (unsigned)ui->clock_edit.day);
    snprintf(hour, sizeof(hour), "%02u", (unsigned)ui->clock_edit.hour);
    snprintf(minute, sizeof(minute), "%02u", (unsigned)ui->clock_edit.minute);

    clock_field_box(92, 96, "Year", year, ui->clock_field == 0);
    text_center(188, 211, 20, UI_FONT_TITLE, muted, "-");
    clock_field_box(208, 64, "Month", month, ui->clock_field == 1);
    text_center(272, 211, 20, UI_FONT_TITLE, muted, "-");
    clock_field_box(292, 64, "Day", day, ui->clock_field == 2);
    clock_field_box(396, 64, "Hour", hour, ui->clock_field == 3);
    text_center(460, 211, 20, UI_FONT_TITLE, muted, ":");
    clock_field_box(480, 64, "Min", minute, ui->clock_field == 4);

    text_center(LEFT + 14, 280, w - 28, UI_FONT_BODY, muted, "Left / right   Choose field");
    text_center(LEFT + 14, 304, w - 28, UI_FONT_BODY, muted, "Up / down   Adjust value");
    const char *note = snapshot->ntp_enabled ?
        "Applying switches clock sync to Manual." :
        snapshot->checkpoint ?
        "Updates the Dreamcast clock and BIOS checkpoint." :
        "Updates the Dreamcast clock (seconds set to :00).";
    text_center(LEFT + 14, 353, w - 28, UI_FONT_SMALL,
                snapshot->ntp_enabled ? amber : muted, note);
}

static void draw_language_picker(const struct receiver_ui *ui,
                                 const struct receiver_ui_snapshot *snapshot) {
    const int x = LEFT, w = RIGHT - LEFT;
    card(x, 114, w, 278, false);
    text_at(x + 14, 120, w - 28, UI_FONT_BODY, primary, "System / Language");
    box(x + 8, 147, w - 16, 1, border);
    for(unsigned i = 0; i < RECEIVER_LANG_COUNT; ++i) {
        int y = 156 + (int)i * 36;
        bool active = i == ui->language_selected;
        if(active) {
            rounded_box(x + 6, y, w - 12, 32, selection);
            box(x + 6, y + 5, 3, 22, accent);
        }
        text_at(x + 16, y + 4, w - 134, UI_FONT_BODY, active ? primary : muted,
                receiver_ui_language_name(i));
        if(snapshot->system_settings_available && snapshot->system_settings.language == i)
            text_right(RIGHT - 104, y + 6, 86, UI_FONT_SMALL, accent, "Current");
    }
}

static void draw_bios_confirm(void) {
    const int x = 92, w = WIDTH - 184;
    card(x, 127, w, 255, true);
    text_center(x + 16, 152, w - 32, UI_FONT_TITLE, primary, "Exit to Dreamcast BIOS?");
    text_center(x + 16, 198, w - 32, UI_FONT_BODY, muted,
                "Opens the console's built-in menu.");
    box(x + 16, 234, w - 32, 1, border);
    text_wrap(x + 24, 260, w - 48, 2, UI_FONT_BODY, amber,
              "Remote transfers and the GDEMU menu will stop until DreamPilot is started again.");
}

static void draw_system(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    switch(ui->system_view) {
        case UI_SYSTEM_OVERVIEW: draw_system_overview(ui, snapshot); break;
        case UI_SYSTEM_TEXT_EDIT: draw_text_editor(ui, snapshot); break;
        case UI_SYSTEM_CLOCK_EDIT: draw_clock_editor(ui, snapshot); break;
        case UI_SYSTEM_ZONE_REGIONS:
        case UI_SYSTEM_ZONE_CITIES: draw_zone_picker(ui, snapshot); break;
        case UI_SYSTEM_ZONE_OFFSET: draw_offset_editor(ui); break;
        case UI_SYSTEM_LANGUAGE: draw_language_picker(ui, snapshot); break;
        case UI_SYSTEM_BIOS_CONFIRM: draw_bios_confirm(); break;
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
    else if(ui->vmu_pending == UI_ACTION_VMU_FORMAT)
        message = "Formatting VMU…";
    else if(ui->vmu_pending == UI_ACTION_VMU_APPEARANCE)
        message = "Saving VMU appearance…";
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
    for(size_t i = 0; i < count; ++i) {
        size_t dc = gdemu_game_disc_count(&games[i]);
        for(size_t d = 0; d < dc; ++d) {
            if(gdemu_game_disc_slot(&games[i], d) == snapshot->launch_slot && games[i].title[0]) {
                char label[GDEMU_TITLE_SIZE + GDEMU_DISC_LABEL_SIZE + 8];
                if(dc > 1) {
                    const char *dl = gdemu_game_disc_label(&games[i], d);
                    if(dl)
                        snprintf(label, sizeof(label), "%s (%s)", games[i].title, dl);
                    else
                        snprintf(label, sizeof(label), "%s (Disc %u)", games[i].title,
                                 (unsigned)gdemu_game_disc_number(&games[i], d));
                }
                else
                    snprintf(label, sizeof(label), "%s", games[i].title);
                text_center(x + 16, y + 126, w - 32, UI_FONT_BODY, muted, label);
                i = count;
                break;
            }
        }
    }
}

static int control(int x, const char *key, const char *label) {
    int key_width = receiver_font_width(UI_FONT_SMALL, key) + 10;
    rounded_box(x, HINT_TOP, key_width, 21, border);
    text_center(x, HINT_TOP + 1, key_width, UI_FONT_SMALL, primary, key);
    x += key_width + 5;
    int label_width = receiver_font_width(UI_FONT_SMALL, label);
    text_at(x, HINT_TOP + 1, label_width + 1, UI_FONT_SMALL, muted, label);
    return x + label_width + 14;
}

static void footer(const struct receiver_ui *ui, const struct receiver_ui_snapshot *snapshot) {
    if(!snapshot->launch_slot && ui->vmu_pending == UI_ACTION_NONE) {
        int x = LEFT;
        if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_OPTIONS) {
            x = control(x, "A", ui->games_options_row == 0 ? "Jump" :
                                ui->games_options_row == 3 ? "List" : "Change");
            x = control(x, "D-pad", "Choose");
            control(x, "B / Start", "Close");
        } else if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_DISC_PICKER) {
            x = control(x, "A", "Launch");
            x = control(x, "B", "Back");
            control(x, "D-pad", "Choose disc");
        } else if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_COLLECTIONS) {
            x = control(x, "A", "Select");
            x = control(x, "B", "Back");
            x = control(x, "X", "Favorites");
            control(x, "D-pad", "Browse / page");
        } else if(ui->tab == UI_TAB_GAMES) {
            const char *a_label = "Launch";
            size_t count;
            const struct gdemu_game *games = gdemu_games(&count);
            if(ui->visible_count && ui->selected < ui->visible_count &&
               ui->visible[ui->selected] < count &&
               gdemu_game_disc_count(&games[ui->visible[ui->selected]]) > 1)
                a_label = "Discs";
            x = control(x, "A", a_label);
            if(ui->filter != UI_FILTER_ALL)
                x = control(x, "B", "Back");
            x = control(x, "X", ui->filter == UI_FILTER_FAVORITES ? "All" : "Favorites");
            x = control(x, "Y", "Filter");
            control(x, "Start", "View / Sort / Jump");
        } else if(ui->tab == UI_TAB_VMUS) {
            switch(ui->vmu_view) {
                case UI_VMU_GRID: {
                    const struct receiver_ui_slot *selected =
                        &snapshot->slots[ui->vmu_selected / 2][ui->vmu_selected % 2];
                    bool readable = selected->scanned &&
                                    selected->info.presence == TARGET_READY &&
                                    selected->info.readable;
                    if(!selected->scanned || selected->info.presence != TARGET_READY || readable)
                        x = control(x, "A", "Open");
                    if(readable)
                        x = control(x, "Y", "Customize");
                    if(selected->scanned && selected->info.presence == TARGET_READY)
                        x = control(x, "X", "Format");
                    control(x, "D-pad", "Select slot");
                    break;
                }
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
                case UI_VMU_FORMAT_CONFIRM:
                    x = control(x, "A", "Confirm");
                    control(x, "B", "Cancel");
                    break;
                case UI_VMU_CUSTOMIZE:
                    x = control(x, "A", "Apply");
                    x = control(x, "B", "Cancel");
                    if(ui->vmu_customize_row == 0)
                        x = control(x, "X/Y", "±10");
                    control(x, "D-pad", "Choose / adjust");
                    break;
            }
        } else if(ui->tab == UI_TAB_CONNECTION) {
            if(snapshot->waiting_to_dial)
                control(x, "A", "Dial");
        } else if(ui->tab == UI_TAB_SYSTEM) {
            switch(ui->system_view) {
                case UI_SYSTEM_OVERVIEW: {
                    bool bios_row = ui->system_selected == UI_SYSTEM_LANGUAGE_ITEM ||
                                    ui->system_selected == UI_SYSTEM_AUDIO ||
                                    ui->system_selected == UI_SYSTEM_AUTOSTART;
                    if(!bios_row || snapshot->system_settings_available) {
                        bool is_toggle = ui->system_selected == UI_SYSTEM_CLOCK_MODE ||
                                         ui->system_selected == UI_SYSTEM_CHECKPOINT ||
                                         ui->system_selected == UI_SYSTEM_AUDIO ||
                                         ui->system_selected == UI_SYSTEM_AUTOSTART ||
                                         ui->system_selected == UI_SYSTEM_FORCE_VGA ||
                                         ui->system_selected == UI_SYSTEM_FAST_BOOT;
                        const char *act = ui->system_selected == UI_SYSTEM_GAMES_VIEW ? "Cycle" :
                                          is_toggle ? "Toggle" : "Select";
                        x = control(x, "A", act);
                    }
                    control(x, "D-pad", "Browse");
                    break;
                }
                case UI_SYSTEM_TEXT_EDIT:
                    x = control(x, "A", "Type");
                    x = control(x, "X", "Bksp");
                    x = control(x, "Y", ui->text_edit_hostname ? "Case" : "Space");
                    x = control(x, "L/R", "Cursor");
                    x = control(x, "Start", "Save");
                    control(x, "B", "Cancel");
                    break;
                case UI_SYSTEM_CLOCK_EDIT:
                    x = control(x, "A", "Apply");
                    x = control(x, "B", "Cancel");
                    control(x, "D-pad", "Choose / adjust");
                    break;
                case UI_SYSTEM_LANGUAGE:
                    x = control(x, "A", "Select");
                    x = control(x, "B", "Back");
                    control(x, "D-pad", "Browse");
                    break;
                case UI_SYSTEM_BIOS_CONFIRM:
                    x = control(x, "A", "Confirm");
                    control(x, "B", "Cancel");
                    break;
                case UI_SYSTEM_ZONE_REGIONS:
                case UI_SYSTEM_ZONE_CITIES:
                case UI_SYSTEM_ZONE_OFFSET: {
                    bool editing_offset = ui->system_view == UI_SYSTEM_ZONE_OFFSET;
                    x = control(x, "A", editing_offset ? "Apply" : "Select");
                    x = control(x, "B", "Back");
                    x = control(x, "X", "Close");
                    control(x, "D-pad", editing_offset ? "Adjust offset" : "Browse / page");
                    break;
                }
            }
        }
    }

    box(LEFT, STATUS_TOP, RIGHT - LEFT, 1, border);
    rounded_box(LEFT, STATUS_TOP + 9, 8, 8, snapshot->busy ? amber : muted);
    const char *status = snapshot->status[0] ? snapshot->status : "Ready";
    if(ui->tab == UI_TAB_VMUS && !snapshot->busy && ui->vmu_notice[0])
        status = ui->vmu_notice;
    text_at(LEFT + 16, STATUS_TOP + 3, RIGHT - LEFT - 16, UI_FONT_SMALL,
            snapshot->busy ? amber : muted, status);
}

static bool same_vmu_catalog(const struct target_catalog *a, const struct target_catalog *b) {
    if(a->generation != b->generation || a->total_blocks != b->total_blocks ||
       a->free_blocks != b->free_blocks || a->count != b->count)
        return false;
    if(!a->count)
        return true;
    return !memcmp(a->files, b->files, a->count * sizeof(a->files[0])) &&
           !memcmp(a->icons, b->icons, a->count * sizeof(a->icons[0]));
}

static bool same_view(const struct receiver_ui *ui) {
    if(last_ui.tab != ui->tab || last_ui.has_games != ui->has_games)
        return false;
    if(ui->tab == UI_TAB_VMUS) {
        if(last_ui.vmu_selected != ui->vmu_selected || last_ui.vmu_view != ui->vmu_view ||
           last_ui.vmu_pending != ui->vmu_pending || strcmp(last_ui.vmu_notice, ui->vmu_notice))
            return false;
        if(ui->vmu_view == UI_VMU_GRID)
            return !memcmp(last_ui.vmu_grid_frames, ui->vmu_grid_frames, sizeof(ui->vmu_grid_frames));
        if(ui->vmu_view == UI_VMU_FORMAT_CONFIRM)
            return true;
        if(ui->vmu_view == UI_VMU_CUSTOMIZE)
            return last_ui.vmu_customize_row == ui->vmu_customize_row &&
                   last_ui.vmu_customize_has_icondata == ui->vmu_customize_has_icondata &&
                   last_ui.vmu_customize_clear_icondata == ui->vmu_customize_clear_icondata &&
                   !memcmp(&last_ui.vmu_customize_appearance, &ui->vmu_customize_appearance,
                           sizeof(ui->vmu_customize_appearance));
        if(ui->vmu_view == UI_VMU_DESTINATION &&
           memcmp(last_ui.vmu_grid_frames, ui->vmu_grid_frames, sizeof(ui->vmu_grid_frames)))
            return false;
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
               same_vmu_catalog(&last_ui.vmu_catalog, &ui->vmu_catalog) &&
               !memcmp(&last_ui.vmu_details, &ui->vmu_details, sizeof(ui->vmu_details)) &&
               !memcmp(last_ui.vmu_marked, ui->vmu_marked, sizeof(ui->vmu_marked));
    }
    if(ui->tab == UI_TAB_CONNECTION)
        return true;
    if(ui->tab == UI_TAB_SYSTEM)
        return last_ui.system_view == ui->system_view &&
               last_ui.system_selected == ui->system_selected &&
               last_ui.system_scroll == ui->system_scroll &&
               last_ui.zone_region == ui->zone_region && last_ui.zone_region_scroll == ui->zone_region_scroll &&
               last_ui.zone_selected == ui->zone_selected && last_ui.zone_scroll == ui->zone_scroll &&
               last_ui.zone_offset_minutes == ui->zone_offset_minutes &&
               last_ui.clock_field == ui->clock_field &&
               !memcmp(&last_ui.clock_edit, &ui->clock_edit, sizeof(ui->clock_edit)) &&
               last_ui.language_selected == ui->language_selected &&
               last_ui.text_edit_hostname == ui->text_edit_hostname &&
               last_ui.text_edit_len == ui->text_edit_len &&
               last_ui.text_edit_cursor == ui->text_edit_cursor &&
               last_ui.osk_row == ui->osk_row && last_ui.osk_col == ui->osk_col &&
               last_ui.osk_page == ui->osk_page &&
               !strcmp(last_ui.text_edit, ui->text_edit) &&
               !strcmp(last_ui.text_edit_error, ui->text_edit_error);
    if(last_ui.games_view != ui->games_view || last_ui.filter != ui->filter ||
       last_ui.games_layout != ui->games_layout || last_ui.game_sort != ui->game_sort ||
       last_ui.launch_vga_override != ui->launch_vga_override ||
       last_ui.launch_fast_boot_override != ui->launch_fast_boot_override)
        return false;
    if(ui->games_view == UI_GAMES_COLLECTIONS)
        return last_ui.filter_selected == ui->filter_selected &&
               last_ui.filter_scroll == ui->filter_scroll;
    if(ui->games_view == UI_GAMES_OPTIONS &&
       (last_ui.games_options_row != ui->games_options_row ||
        last_ui.jump_selected != ui->jump_selected))
        return false;
    if(ui->games_view == UI_GAMES_DISC_PICKER &&
       (last_ui.disc_selected != ui->disc_selected || last_ui.disc_scroll != ui->disc_scroll))
        return false;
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
        case UI_TAB_GAMES: draw_games(ui, snapshot); break;
        case UI_TAB_VMUS: draw_vmus(ui, snapshot); break;
        case UI_TAB_CONNECTION: draw_connection(snapshot); break;
        case UI_TAB_SYSTEM: draw_system(ui, snapshot); break;
    }
    footer(ui, snapshot);
    if(snapshot->launch_slot)
        launch_modal(snapshot);
    else if(ui->vmu_pending != UI_ACTION_NONE)
        vmu_modal(ui, snapshot);
    else if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_OPTIONS)
        draw_games_options(ui, snapshot);
    else if(ui->tab == UI_TAB_GAMES && ui->games_view == UI_GAMES_DISC_PICKER)
        draw_disc_picker(ui);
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
