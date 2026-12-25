use crate::vmu_icon::VmuAppearance;
use crate::vmu_ops::{PixelImage, VmuIconArt};
use iced::advanced::layout::{self, Layout};
use iced::advanced::renderer::{self, Quad};
use iced::advanced::widget::Tree;
use iced::advanced::Widget;
use iced::{mouse, Border, Color, Element, Length, Rectangle, Shadow, Size};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};

pub(super) const VMU_SHELL_W: u32 = 48;
pub(super) const VMU_SHELL_H: u32 = 74;
const CHECKER_PAD: usize = 4;

/// Row-by-row symmetric horizontal inset shaping the Dreamcast VMU (HKT-7000) silhouette:
/// gently arched protective cap with beveled shoulders, horizontal cap seam with side grip
/// notches, clean straight sides around the landscape LCD, and matching chamfered-rounded bottom.
const VMU_SHELL_INSET: [usize; VMU_SHELL_H as usize] = [
    // Arched cap crown + beveled shoulders (rows 0..11)
    10, 6, 4, 3, 2, 1, 1, 0, 0, 0, 0, 0,
    // Horizontal cap seam with subtle side grip notch (row 12)
    1,
    // Body sides (rows 13..63)
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // Chamfered/rounded lower corners & arched bottom (rows 64..73)
    1, 1, 2, 2, 3, 4, 5, 6, 8, 11,
];

struct VmuShellPalette {
    body: [u8; 4],
    outline: [u8; 4],
    hi: [u8; 4],
    mid_hi: [u8; 4],
    shadow: [u8; 4],
    seam: [u8; 4],
    groove: [u8; 4],
    bezel: [u8; 4],
    bezel_mid: [u8; 4],
    ctrl: [u8; 4],
    ctrl_hi: [u8; 4],
    well: [u8; 4],
}

fn clamp_u8(v: u32) -> u8 {
    v.min(255) as u8
}

fn vmu_shell_palette(app: &VmuAppearance) -> VmuShellPalette {
    let (r, g, b, a) = if app.use_custom_color {
        (
            app.red as u32,
            app.green as u32,
            app.blue as u32,
            app.alpha as u32,
        )
    } else {
        (216, 222, 232, 255)
    };
    let luma = (r * 299 + g * 587 + b * 114) / 1000;
    let outline_a = a.max(204) as u8;
    let control_a = a.max(228) as u8;
    let seam_a = a.max(200) as u8;
    if luma < 55 {
        VmuShellPalette {
            body: [r as u8, g as u8, b as u8, a as u8],
            outline: [
                clamp_u8(r + 58),
                clamp_u8(g + 64),
                clamp_u8(b + 74),
                outline_a,
            ],
            hi: [
                clamp_u8(r + 74),
                clamp_u8(g + 80),
                clamp_u8(b + 92),
                a.max(184) as u8,
            ],
            mid_hi: [
                clamp_u8(r + 34),
                clamp_u8(g + 38),
                clamp_u8(b + 46),
                a.max(165) as u8,
            ],
            shadow: [
                (r * 55 / 100) as u8,
                (g * 55 / 100) as u8,
                (b * 55 / 100) as u8,
                outline_a,
            ],
            seam: [
                clamp_u8(r + 44),
                clamp_u8(g + 50),
                clamp_u8(b + 60),
                seam_a,
            ],
            groove: [
                clamp_u8(r + 28),
                clamp_u8(g + 32),
                clamp_u8(b + 40),
                a.max(175) as u8,
            ],
            bezel: [20, 26, 36, 255],
            bezel_mid: [38, 46, 60, 255],
            ctrl: [
                clamp_u8(r + 52),
                clamp_u8(g + 58),
                clamp_u8(b + 68),
                control_a,
            ],
            ctrl_hi: [
                clamp_u8(r + 92),
                clamp_u8(g + 98),
                clamp_u8(b + 112),
                control_a,
            ],
            well: [
                (r * 50 / 100) as u8,
                (g * 50 / 100) as u8,
                (b * 50 / 100) as u8,
                a.max(180) as u8,
            ],
        }
    } else {
        VmuShellPalette {
            body: [r as u8, g as u8, b as u8, a as u8],
            outline: [
                (r * 38 / 100) as u8,
                (g * 38 / 100) as u8,
                (b * 38 / 100) as u8,
                outline_a,
            ],
            hi: [
                clamp_u8(r + (255 - r) * 46 / 100),
                clamp_u8(g + (255 - g) * 46 / 100),
                clamp_u8(b + (255 - b) * 46 / 100),
                a as u8,
            ],
            mid_hi: [
                clamp_u8(r + (255 - r) * 20 / 100),
                clamp_u8(g + (255 - g) * 20 / 100),
                clamp_u8(b + (255 - b) * 20 / 100),
                a as u8,
            ],
            shadow: [
                (r * 68 / 100) as u8,
                (g * 68 / 100) as u8,
                (b * 68 / 100) as u8,
                a as u8,
            ],
            seam: [
                (r * 50 / 100) as u8,
                (g * 50 / 100) as u8,
                (b * 50 / 100) as u8,
                seam_a,
            ],
            groove: [
                (r * 78 / 100) as u8,
                (g * 78 / 100) as u8,
                (b * 78 / 100) as u8,
                a as u8,
            ],
            bezel: [26, 34, 46, 255],
            bezel_mid: [46, 56, 72, 255],
            ctrl: [
                (r * 35 / 100) as u8,
                (g * 35 / 100) as u8,
                (b * 35 / 100) as u8,
                control_a,
            ],
            ctrl_hi: [
                (r * 64 / 100) as u8,
                (g * 64 / 100) as u8,
                (b * 64 / 100) as u8,
                control_a,
            ],
            well: [
                (r * 80 / 100) as u8,
                (g * 80 / 100) as u8,
                (b * 80 / 100) as u8,
                a as u8,
            ],
        }
    }
}

fn blend_over(dst: [u8; 4], src: [u8; 4]) -> [u8; 4] {
    let a = src[3] as u32;
    if a == 255 {
        return src;
    }
    if a == 0 {
        return dst;
    }
    let inv = 255 - a;
    [
        ((src[0] as u32 * a + dst[0] as u32 * inv + 127) / 255) as u8,
        ((src[1] as u32 * a + dst[1] as u32 * inv + 127) / 255) as u8,
        ((src[2] as u32 * a + dst[2] as u32 * inv + 127) / 255) as u8,
        255,
    ]
}

struct ShellCanvas {
    width: usize,
    height: usize,
    rgba: Vec<u8>,
}

impl ShellCanvas {
    fn new(width: usize, height: usize) -> Self {
        Self {
            width,
            height,
            rgba: vec![0u8; width * height * 4],
        }
    }

    fn set(&mut self, x: usize, y: usize, color: [u8; 4]) {
        if x < self.width && y < self.height {
            let off = (y * self.width + x) * 4;
            self.rgba[off..off + 4].copy_from_slice(&color);
        }
    }

    fn blend(&mut self, x: usize, y: usize, color: [u8; 4]) {
        if x < self.width && y < self.height {
            let off = (y * self.width + x) * 4;
            let dst = [
                self.rgba[off],
                self.rgba[off + 1],
                self.rgba[off + 2],
                self.rgba[off + 3],
            ];
            let out = blend_over(dst, color);
            self.rgba[off..off + 4].copy_from_slice(&out);
        }
    }

    fn fill_rect(&mut self, x: usize, y: usize, w: usize, h: usize, color: [u8; 4]) {
        for py in y..y + h {
            for px in x..x + w {
                self.set(px, py, color);
            }
        }
    }

    fn draw_shell_frame(&mut self, pal: &VmuShellPalette) {
        let w = VMU_SHELL_W as usize;
        let h = VMU_SHELL_H as usize;

        // 1. Contoured Dreamcast VMU outer silhouette, outline, and 3D bevel.
        for y in 0..h {
            let ins = VMU_SHELL_INSET[y];
            let left = ins;
            let right = w - 1 - ins;
            let prev_l = if y > 0 { VMU_SHELL_INSET[y - 1] } else { w };
            let prev_r = if y > 0 { Some(w - 1 - prev_l) } else { None };
            let next_l = if y + 1 < h {
                VMU_SHELL_INSET[y + 1]
            } else {
                w
            };
            let next_r = if y + 1 < h {
                Some(w - 1 - next_l)
            } else {
                None
            };
            for x in left..=right {
                let is_edge = y == 0
                    || y == h - 1
                    || x == left
                    || x == right
                    || x < prev_l
                    || prev_r.is_none_or(|pr| x > pr)
                    || x < next_l
                    || next_r.is_none_or(|nr| x > nr);
                let c = if is_edge {
                    pal.outline
                } else if y == 1 || (y <= 5 && x <= left + 1) || x == left + 1 {
                    pal.hi
                } else if y == h - 2 || x == right - 1 || (y >= h - 6 && x >= right - 1) {
                    pal.shadow
                } else if y == 2 || y == 3 {
                    pal.mid_hi
                } else {
                    pal.body
                };
                self.set(x, y, c);
            }
        }

        // 2. Horizontal cap seam (row 12), ridge highlight (row 13), and cap side grips.
        self.fill_rect(2, 12, w - 4, 1, pal.seam);
        self.fill_rect(2, 13, w - 4, 1, pal.hi);
        self.set(1, 7, pal.seam);
        self.set(w - 2, 7, pal.seam);
        self.set(1, 9, pal.seam);
        self.set(w - 2, 9, pal.seam);

        // 3. Vertical front faceplate contour rails along body sides.
        self.fill_rect(2, 15, 1, 49, pal.groove);
        self.fill_rect(w - 3, 15, 1, 49, pal.groove);

        // 4. Recessed landscape LCD screen bezel (42x35 outer surrounding 38x32 LCD at 5,17).
        self.fill_rect(4, 15, 40, 1, pal.bezel);
        self.fill_rect(4, 49, 40, 1, pal.bezel);
        self.fill_rect(3, 16, 1, 33, pal.bezel);
        self.fill_rect(44, 16, 1, 33, pal.bezel);
        self.fill_rect(4, 16, 40, 1, pal.bezel_mid);
        self.fill_rect(4, 17, 1, 32, pal.bezel_mid);
        self.fill_rect(43, 17, 1, 32, pal.bezel_mid);

        // 5. Subtle recessed emblem groove below LCD.
        self.fill_rect(21, 51, 6, 1, pal.groove);

        // 6. Lower control deck: circular recessed well + 11x11 '+' D-pad on lower left.
        for dy in -5isize..=5 {
            for dx in -5isize..=5 {
                if dx * dx + dy * dy <= 30 {
                    self.set((14 + dx) as usize, (60 + dy) as usize, pal.well);
                }
            }
        }
        self.fill_rect(13, 55, 3, 11, pal.ctrl);
        self.fill_rect(9, 59, 11, 3, pal.ctrl);
        self.set(13, 55, pal.ctrl_hi);
        self.set(9, 59, pal.ctrl_hi);
        self.set(14, 60, pal.ctrl_hi);

        // SLEEP (left) & MODE (right) horizontal pill buttons upper-right.
        self.fill_rect(26, 54, 4, 2, pal.ctrl);
        self.set(26, 54, pal.ctrl_hi);
        self.fill_rect(34, 54, 4, 2, pal.ctrl);
        self.set(34, 54, pal.ctrl_hi);

        // B (left) & A (right) horizontally aligned round buttons below SLEEP & MODE.
        for bx in [26usize, 34usize] {
            self.fill_rect(bx + 1, 59, 3, 1, pal.ctrl);
            self.fill_rect(bx, 60, 5, 3, pal.ctrl);
            self.fill_rect(bx + 1, 63, 3, 1, pal.ctrl);
            self.set(bx + 1, 60, pal.ctrl_hi);
        }

        // 7. Centered bottom lanyard notch.
        self.fill_rect(22, 70, 4, 1, pal.seam);
    }

    fn into_image(self) -> PixelImage {
        PixelImage {
            width: self.width as u32,
            height: self.height as u32,
            rgba: self.rgba,
        }
    }
}

/// Render a full-proportion 48x74 pixel-art Dreamcast VMU shell tinted with `app`'s
/// color/alpha and displaying `icon` centered inside its landscape 38x32 LCD screen.
///
/// When `checkerboard` is true, pads by a 4-pixel margin and composites the shell
/// over an alpha checkerboard so translucent shell colors are clearly visible.
pub(super) fn render_vmu_shell(
    app: &VmuAppearance,
    icon: Option<&VmuIconArt>,
    checkerboard: bool,
) -> PixelImage {
    let pal = vmu_shell_palette(app);
    let mut shell = ShellCanvas::new(VMU_SHELL_W as usize, VMU_SHELL_H as usize);
    shell.draw_shell_frame(&pal);

    // Draw the 32x32 icon centered horizontally inside the 38x32 landscape LCD (5..43, 17..49).
    match icon {
        Some(VmuIconArt::Color { palette, pixels }) => {
            shell.fill_rect(5, 17, 38, 32, [22, 30, 42, 255]);
            let decoded = PixelImage::from_4bpp_32x32(palette, pixels);
            for y in 0..32usize {
                for x in 0..32usize {
                    let off = (y * 32 + x) * 4;
                    let px = [
                        decoded.rgba[off],
                        decoded.rgba[off + 1],
                        decoded.rgba[off + 2],
                        decoded.rgba[off + 3],
                    ];
                    if px[3] > 0 {
                        shell.blend(8 + x, 17 + y, px);
                    }
                }
            }
        }
        Some(VmuIconArt::Mono(bits)) => {
            shell.fill_rect(5, 17, 38, 32, [158, 178, 150, 255]);
            shell.fill_rect(5, 17, 38, 1, [132, 152, 124, 255]);
            shell.fill_rect(5, 17, 1, 32, [132, 152, 124, 255]);
            for y in 0..32usize {
                for x in 0..32usize {
                    if (bits[y * 4 + (x >> 3)] & (0x80 >> (x & 7))) != 0 {
                        shell.set(8 + x, 17 + y, [24, 38, 30, 255]);
                    }
                }
            }
        }
        None => {
            shell.fill_rect(5, 17, 38, 32, [18, 24, 34, 255]);
        }
    }

    if !checkerboard {
        return shell.into_image();
    }

    let w = VMU_SHELL_W as usize + CHECKER_PAD * 2;
    let h = VMU_SHELL_H as usize + CHECKER_PAD * 2;
    let mut out = ShellCanvas::new(w, h);
    for y in 0..h {
        for x in 0..w {
            let bg = if ((x / 4) + (y / 4)) & 1 == 1 {
                [66, 76, 92, 255]
            } else {
                [38, 46, 60, 255]
            };
            out.set(x, y, bg);
        }
    }
    for y in 0..VMU_SHELL_H as usize {
        for x in 0..VMU_SHELL_W as usize {
            let off = (y * VMU_SHELL_W as usize + x) * 4;
            let px = [
                shell.rgba[off],
                shell.rgba[off + 1],
                shell.rgba[off + 2],
                shell.rgba[off + 3],
            ];
            if px[3] > 0 {
                out.blend(CHECKER_PAD + x, CHECKER_PAD + y, px);
            }
        }
    }
    out.into_image()
}

/// Muted pixel-art VMU silhouette for empty, disconnected, or unreadable slots.
pub(super) fn render_vmu_shell_empty(warning: bool) -> PixelImage {
    let accent = if warning {
        [232, 182, 74, 255]
    } else {
        [104, 118, 138, 255]
    };
    let pal = VmuShellPalette {
        body: [30, 38, 52, 224],
        outline: accent,
        hi: [44, 56, 74, 232],
        mid_hi: [36, 46, 62, 224],
        shadow: [20, 26, 38, 232],
        seam: accent,
        groove: [42, 52, 68, 224],
        bezel: accent,
        bezel_mid: [24, 32, 44, 255],
        ctrl: accent,
        ctrl_hi: [56, 70, 90, 240],
        well: [22, 29, 40, 232],
    };
    let mut shell = ShellCanvas::new(VMU_SHELL_W as usize, VMU_SHELL_H as usize);
    shell.draw_shell_frame(&pal);
    shell.fill_rect(5, 17, 38, 32, [18, 24, 34, 255]);
    if warning {
        // Crisp 2x pixel '?' centered in the LCD for unreadable/unformatted cards.
        const Q: [u8; 7] = [0x0E, 0x11, 0x01, 0x06, 0x04, 0x00, 0x04];
        for (r, &row) in Q.iter().enumerate() {
            for c in 0..5usize {
                if (row & (0x10 >> c)) != 0 {
                    shell.fill_rect(8 + 11 + c * 2, 17 + 9 + r * 2, 2, 2, [237, 192, 114, 255]);
                }
            }
        }
    }
    shell.into_image()
}

#[derive(Clone, Copy)]
struct PixelRect {
    x: u16,
    y: u16,
    w: u16,
    h: u16,
    color: Color,
}

struct PixelSprite {
    width: u32,
    height: u32,
    rects: Vec<PixelRect>,
}

impl PixelSprite {
    /// Merge adjacent identical-color opaque/translucent pixels into maximal 2D rectangles.
    /// Produces bit-for-bit identical output while reducing tiny-skia fill_quad calls by 3–10x.
    fn from_image(image: &PixelImage) -> Self {
        let w = image.width as usize;
        let h = image.height as usize;
        if w == 0 || h == 0 || image.rgba.len() < w * h * 4 {
            return Self {
                width: image.width,
                height: image.height,
                rects: Vec::new(),
            };
        }
        let mut visited = vec![false; w * h];
        let mut rects = Vec::new();
        for y in 0..h {
            let row_off = y * w;
            let mut x = 0usize;
            while x < w {
                if visited[row_off + x] {
                    x += 1;
                    continue;
                }
                let off = (row_off + x) * 4;
                let px = [
                    image.rgba[off],
                    image.rgba[off + 1],
                    image.rgba[off + 2],
                    image.rgba[off + 3],
                ];
                if px[3] == 0 {
                    x += 1;
                    continue;
                }
                let mut end_x = x + 1;
                while end_x < w && !visited[row_off + end_x] {
                    let next = (row_off + end_x) * 4;
                    if image.rgba[next..next + 4] == px {
                        end_x += 1;
                    } else {
                        break;
                    }
                }
                let mut end_y = y + 1;
                'rows: while end_y < h {
                    let r_off = end_y * w;
                    for cx in x..end_x {
                        if visited[r_off + cx] {
                            break 'rows;
                        }
                        let next = (r_off + cx) * 4;
                        if image.rgba[next..next + 4] != px {
                            break 'rows;
                        }
                    }
                    end_y += 1;
                }
                for py in y..end_y {
                    let r_off = py * w;
                    visited[r_off + x..r_off + end_x].fill(true);
                }
                rects.push(PixelRect {
                    x: x as u16,
                    y: y as u16,
                    w: (end_x - x) as u16,
                    h: (end_y - y) as u16,
                    color: Color::from_rgba8(px[0], px[1], px[2], px[3] as f32 / 255.0),
                });
                x = end_x;
            }
        }
        Self {
            width: image.width,
            height: image.height,
            rects,
        }
    }
}

fn hash_bytes_128(bytes: &[u8]) -> (u64, u64) {
    let mut h1: u64 = 0xcbf2_9ce4_8422_2325;
    let mut h2: u64 = 0x8422_2325_cbf2_9ce4;
    for &b in bytes {
        h1 ^= u64::from(b);
        h1 = h1.wrapping_mul(0x0000_0100_0000_01b3);
        h2 = h2.wrapping_mul(0x9e37_79b9_7f4a_7c15).wrapping_add(u64::from(b) ^ 0xa5);
    }
    (h1, h2)
}

fn cached_sprite(image: &PixelImage) -> Arc<PixelSprite> {
    static CACHE: OnceLock<Mutex<HashMap<(u32, u32, u64, u64), Arc<PixelSprite>>>> =
        OnceLock::new();
    let (h1, h2) = hash_bytes_128(&image.rgba);
    let key = (image.width, image.height, h1, h2);
    let cache = CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    if let Ok(guard) = cache.lock() {
        if let Some(sprite) = guard.get(&key) {
            return Arc::clone(sprite);
        }
    }
    let sprite = Arc::new(PixelSprite::from_image(image));
    if let Ok(mut guard) = cache.lock() {
        if guard.len() >= 256 {
            guard.clear();
        }
        guard.insert(key, Arc::clone(&sprite));
    }
    sprite
}

/// Downsample a 160x160 cover into a compact 80x80 RGB555 display sprite (rendered at 2x = 160x160)
/// so software tiny-skia rendering stays fast even for detailed photographic cover art.
fn cached_cover_sprite(image: &PixelImage) -> Arc<PixelSprite> {
    static CACHE: OnceLock<Mutex<HashMap<(u32, u32, u64, u64), Arc<PixelSprite>>>> =
        OnceLock::new();
    let (h1, h2) = hash_bytes_128(&image.rgba);
    let key = (image.width, image.height, h1, h2);
    let cache = CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    if let Ok(guard) = cache.lock() {
        if let Some(sprite) = guard.get(&key) {
            return Arc::clone(sprite);
        }
    }
    let w = image.width as usize;
    let h = image.height as usize;
    let dw = (w / 2).max(1);
    let dh = (h / 2).max(1);
    let mut rgba = vec![0u8; dw * dh * 4];
    if w >= 2 && h >= 2 && image.rgba.len() >= w * h * 4 {
        for by in 0..dh {
            for bx in 0..dw {
                let mut r = 0u32;
                let mut g = 0u32;
                let mut b = 0u32;
                for dy in 0..2 {
                    for dx in 0..2 {
                        let off = ((by * 2 + dy) * w + (bx * 2 + dx)) * 4;
                        r += image.rgba[off] as u32;
                        g += image.rgba[off + 1] as u32;
                        b += image.rgba[off + 2] as u32;
                    }
                }
                // Quantize gently to 5-bit/channel to encourage 2D rectangle merging.
                let qr = (((r / 4) >> 3) << 3) as u8;
                let qg = (((g / 4) >> 3) << 3) as u8;
                let qb = (((b / 4) >> 3) << 3) as u8;
                let dst = (by * dw + bx) * 4;
                rgba[dst..dst + 4].copy_from_slice(&[qr, qg, qb, 255]);
            }
        }
    }
    let small = PixelImage {
        width: dw as u32,
        height: dh as u32,
        rgba,
    };
    let sprite = Arc::new(PixelSprite::from_image(&small));
    if let Ok(mut guard) = cache.lock() {
        if guard.len() >= 128 {
            guard.clear();
        }
        guard.insert(key, Arc::clone(&sprite));
    }
    sprite
}

#[derive(Clone, PartialEq, Eq)]
struct ShellCacheKey {
    app: VmuAppearance,
    icon: Option<VmuIconArt>,
    checkerboard: bool,
}

fn cached_vmu_shell(
    app: &VmuAppearance,
    icon: Option<&VmuIconArt>,
    checkerboard: bool,
) -> Arc<PixelSprite> {
    static CACHE: OnceLock<Mutex<Vec<(ShellCacheKey, Arc<PixelSprite>)>>> = OnceLock::new();
    let cache = CACHE.get_or_init(|| Mutex::new(Vec::new()));
    if let Ok(guard) = cache.lock() {
        if let Some((_, sprite)) = guard.iter().find(|(k, _)| {
            k.app == *app
                && k.checkerboard == checkerboard
                && k.icon.as_ref() == icon
        }) {
            return Arc::clone(sprite);
        }
    }
    let img = render_vmu_shell(app, icon, checkerboard);
    let sprite = Arc::new(PixelSprite::from_image(&img));
    if let Ok(mut guard) = cache.lock() {
        if guard.len() >= 64 {
            guard.remove(0);
        }
        guard.push((
            ShellCacheKey {
                app: app.clone(),
                icon: icon.cloned(),
                checkerboard,
            },
            Arc::clone(&sprite),
        ));
    }
    sprite
}

fn cached_vmu_shell_empty(warning: bool) -> Arc<PixelSprite> {
    static EMPTY: OnceLock<Arc<PixelSprite>> = OnceLock::new();
    static WARN: OnceLock<Arc<PixelSprite>> = OnceLock::new();
    let slot = if warning { &WARN } else { &EMPTY };
    Arc::clone(slot.get_or_init(|| Arc::new(PixelSprite::from_image(&render_vmu_shell_empty(warning)))))
}

pub(super) struct PixelArt {
    sprite: Arc<PixelSprite>,
    scale: f32,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
}

pub(super) fn view<'a, Message: 'a>(
    image: PixelImage,
    scale: f32,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
) -> Element<'a, Message> {
    Element::new(PixelArt {
        sprite: cached_sprite(&image),
        scale,
        padding,
        background,
        border_color,
    })
}

pub(super) fn vmu_shell_view<'a, Message: 'a>(
    app: &VmuAppearance,
    icon: Option<&VmuIconArt>,
    checkerboard: bool,
    scale: f32,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
) -> Element<'a, Message> {
    Element::new(PixelArt {
        sprite: cached_vmu_shell(app, icon, checkerboard),
        scale,
        padding,
        background,
        border_color,
    })
}

pub(super) fn vmu_shell_empty_view<'a, Message: 'a>(
    warning: bool,
    scale: f32,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
) -> Element<'a, Message> {
    Element::new(PixelArt {
        sprite: cached_vmu_shell_empty(warning),
        scale,
        padding,
        background,
        border_color,
    })
}

pub(super) fn cover_view<'a, Message: 'a>(
    image: &PixelImage,
    padding: f32,
    border_color: Option<Color>,
    background: Option<Color>,
) -> Element<'a, Message> {
    Element::new(PixelArt {
        sprite: cached_cover_sprite(image),
        scale: 2.0,
        padding,
        background,
        border_color,
    })
}

impl<Message, Theme, Renderer> Widget<Message, Theme, Renderer> for PixelArt
where
    Renderer: iced::advanced::Renderer,
{
    fn size(&self) -> Size<Length> {
        let w = self.sprite.width as f32 * self.scale + self.padding * 2.0;
        let h = self.sprite.height as f32 * self.scale + self.padding * 2.0;
        Size::new(Length::Fixed(w), Length::Fixed(h))
    }

    fn layout(
        &mut self,
        _tree: &mut Tree,
        _renderer: &Renderer,
        limits: &layout::Limits,
    ) -> layout::Node {
        let w = self.sprite.width as f32 * self.scale + self.padding * 2.0;
        let h = self.sprite.height as f32 * self.scale + self.padding * 2.0;
        layout::Node::new(limits.resolve(Length::Fixed(w), Length::Fixed(h), Size::new(w, h)))
    }

    fn draw(
        &self,
        _tree: &Tree,
        renderer: &mut Renderer,
        _theme: &Theme,
        _style: &renderer::Style,
        layout: Layout<'_>,
        _cursor: mouse::Cursor,
        viewport: &Rectangle,
    ) {
        let bounds = layout.bounds();
        let Some(clip) = bounds.intersection(viewport) else {
            return;
        };
        let origin_x = bounds.x + self.padding;
        let origin_y = bounds.y + self.padding;
        let scale = self.scale;

        // Isolate each sprite into its own bounded layer so damage diffing skips
        // untouched sprites in O(1) and animations cannot shift subsequent quad indices.
        renderer.with_layer(clip, |renderer| {
            if self.background.is_some() || self.border_color.is_some() {
                let border = match self.border_color {
                    Some(color) => Border {
                        color,
                        width: 1.0,
                        radius: 5.0.into(),
                    },
                    None => Border {
                        radius: 5.0.into(),
                        ..Border::default()
                    },
                };
                renderer.fill_quad(
                    Quad {
                        bounds,
                        border,
                        shadow: Shadow::default(),
                        snap: true,
                    },
                    self.background.unwrap_or(Color::TRANSPARENT),
                );
            }
            for rect in &self.sprite.rects {
                renderer.fill_quad(
                    Quad {
                        bounds: Rectangle {
                            x: origin_x + rect.x as f32 * scale,
                            y: origin_y + rect.y as f32 * scale,
                            width: rect.w as f32 * scale,
                            height: rect.h as f32 * scale,
                        },
                        border: Border::default(),
                        shadow: Shadow::default(),
                        snap: true,
                    },
                    rect.color,
                );
            }
        });
    }
}

const ICON_GRID: usize = 32;

fn point_in_triangle(px: f32, py: f32, a: (f32, f32), b: (f32, f32), c: (f32, f32)) -> bool {
    let cross = |u: (f32, f32), v: (f32, f32)| (px - v.0) * (u.1 - v.1) - (u.0 - v.0) * (py - v.1);
    let d1 = cross(a, b);
    let d2 = cross(b, c);
    let d3 = cross(c, a);
    let has_neg = d1 < 0.0 || d2 < 0.0 || d3 < 0.0;
    let has_pos = d1 > 0.0 || d2 > 0.0 || d3 > 0.0;
    !(has_neg && has_pos)
}

fn refresh_icon_mask() -> &'static [u8; ICON_GRID * ICON_GRID] {
    static MASK: OnceLock<[u8; ICON_GRID * ICON_GRID]> = OnceLock::new();
    MASK.get_or_init(|| {
        let mut out = [0u8; ICON_GRID * ICON_GRID];
        let cx = 15.5f32;
        let cy = 15.5f32;
        let r_mid = 10.2f32;
        let half_w = 1.9f32;
        // Clockwise arc from +28° around bottom/left/top to -42° (screen +y down).
        let gap_start = -42.0f32.to_radians();
        let gap_end = 28.0f32.to_radians();

        // Rounded start cap at +28°.
        let cap_x = cx + r_mid * gap_end.cos();
        let cap_y = cy + r_mid * gap_end.sin();

        // Arrowhead at the -42° end pointing clockwise.
        let end_x = cx + r_mid * gap_start.cos();
        let end_y = cy + r_mid * gap_start.sin();
        let tx = -gap_start.sin();
        let ty = gap_start.cos();
        let nx = gap_start.cos();
        let ny = gap_start.sin();
        let tip = (end_x + 4.4 * tx, end_y + 4.4 * ty);
        let wing_out = (end_x - 1.6 * tx + 4.5 * nx, end_y - 1.6 * ty + 4.5 * ny);
        let wing_in = (end_x - 1.6 * tx - 4.5 * nx, end_y - 1.6 * ty - 4.5 * ny);

        for y in 0..ICON_GRID {
            for x in 0..ICON_GRID {
                let mut hits = 0u32;
                for sy in 0..4 {
                    for sx in 0..4 {
                        let px = x as f32 + (sx as f32 + 0.5) * 0.25;
                        let py = y as f32 + (sy as f32 + 0.5) * 0.25;
                        let dx = px - cx;
                        let dy = py - cy;
                        let r = dx.hypot(dy);
                        let angle = dy.atan2(dx);
                        let on_arc =
                            (r - r_mid).abs() <= half_w && !(angle > gap_start && angle < gap_end);
                        let on_cap = (px - cap_x).hypot(py - cap_y) <= half_w;
                        let on_arrow = point_in_triangle(px, py, tip, wing_out, wing_in);
                        if on_arc || on_cap || on_arrow {
                            hits += 1;
                        }
                    }
                }
                out[y * ICON_GRID + x] = ((hits * 255 + 8) / 16) as u8;
            }
        }
        out
    })
}

struct RefreshIcon {
    size: f32,
}

impl<Message, Theme, Renderer> Widget<Message, Theme, Renderer> for RefreshIcon
where
    Renderer: renderer::Renderer,
{
    fn size(&self) -> Size<Length> {
        Size::new(Length::Fixed(self.size), Length::Fixed(self.size))
    }

    fn layout(
        &mut self,
        _tree: &mut Tree,
        _renderer: &Renderer,
        limits: &layout::Limits,
    ) -> layout::Node {
        layout::Node::new(limits.resolve(
            Length::Fixed(self.size),
            Length::Fixed(self.size),
            Size::new(self.size, self.size),
        ))
    }

    fn draw(
        &self,
        _tree: &Tree,
        renderer: &mut Renderer,
        _theme: &Theme,
        style: &renderer::Style,
        layout: Layout<'_>,
        _cursor: mouse::Cursor,
        viewport: &Rectangle,
    ) {
        let bounds = layout.bounds();
        let Some(clip) = bounds.intersection(viewport) else {
            return;
        };
        let mask = refresh_icon_mask();
        let cell = self.size / ICON_GRID as f32;
        let base = style.text_color;

        renderer.with_layer(clip, |renderer| {
            for y in 0..ICON_GRID {
                let mut x = 0usize;
                while x < ICON_GRID {
                    let alpha = mask[y * ICON_GRID + x];
                    if alpha == 0 {
                        x += 1;
                        continue;
                    }
                    let mut end = x + 1;
                    while end < ICON_GRID && mask[y * ICON_GRID + end] == alpha {
                        end += 1;
                    }
                    renderer.fill_quad(
                        Quad {
                            bounds: Rectangle {
                                x: bounds.x + x as f32 * cell,
                                y: bounds.y + y as f32 * cell,
                                width: (end - x) as f32 * cell,
                                height: cell,
                            },
                            border: Border::default(),
                            shadow: Shadow::default(),
                            snap: false,
                        },
                        Color {
                            a: base.a * (alpha as f32 / 255.0),
                            ..base
                        },
                    );
                    x = end;
                }
            }
        });
    }
}

pub(super) fn refresh_icon<'a, Message: 'a>(size: f32) -> Element<'a, Message> {
    Element::new(RefreshIcon { size })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn px(img: &PixelImage, x: u32, y: u32) -> [u8; 4] {
        let off = ((y * img.width + x) * 4) as usize;
        img.rgba[off..off + 4].try_into().unwrap()
    }

    #[test]
    fn renders_vmu_shell_with_mono_color_and_checkerboard() {
        let default_app = VmuAppearance {
            use_custom_color: false,
            red: 0,
            green: 0,
            blue: 0,
            alpha: 0,
            icon_shape: 0,
            has_icondata: false,
        };
        let mut mono = [0u8; 128];
        mono[0] = 0x80; // pixel (0, 0) set -> centered at (8, 17) inside 38x32 landscape LCD
        let img = render_vmu_shell(&default_app, Some(&VmuIconArt::Mono(mono)), false);
        assert_eq!((img.width, img.height), (VMU_SHELL_W, VMU_SHELL_H));
        // Arched cap corners and side cap-seam notch are transparent.
        assert_eq!(px(&img, 0, 0)[3], 0);
        assert_eq!(px(&img, 0, 12)[3], 0);
        // Cap interior uses classic off-white.
        assert_eq!(px(&img, 24, 6), [216, 222, 232, 255]);
        // LCD icon pixel (0, 0) is ink; (1, 1) is sage LCD background.
        assert_eq!(px(&img, 8, 17), [24, 38, 30, 255]);
        assert_eq!(px(&img, 9, 18), [158, 178, 150, 255]);

        // Translucent custom color keeps alpha in grid view and composites over checkerboard in preview.
        let translucent = VmuAppearance {
            use_custom_color: true,
            red: 30,
            green: 140,
            blue: 240,
            alpha: 128,
            icon_shape: 0,
            has_icondata: true,
        };
        let mut palette = [0u16; 16];
        palette[1] = 0xFF00; // opaque red
        let mut pixels = [0u8; 512];
        pixels[0] = 0x10; // pixel (0,0) = 1, pixel (1,0) = 0 (transparent)
        let color_icon = VmuIconArt::Color { palette, pixels };

        let plain = render_vmu_shell(&translucent, Some(&color_icon), false);
        assert_eq!(px(&plain, 24, 6), [30, 140, 240, 128]);
        assert_eq!(px(&plain, 8, 17), [255, 0, 0, 255]);
        assert_eq!(px(&plain, 9, 17), [22, 30, 42, 255]);

        let preview = render_vmu_shell(&translucent, Some(&color_icon), true);
        assert_eq!(
            (preview.width, preview.height),
            (
                VMU_SHELL_W + (CHECKER_PAD * 2) as u32,
                VMU_SHELL_H + (CHECKER_PAD * 2) as u32
            )
        );
        // Checkerboard corners are opaque and differ across 4px cells.
        assert_eq!(px(&preview, 0, 0)[3], 255);
        assert_ne!(px(&preview, 0, 0), px(&preview, 4, 0));
        // Translucent body is blended into an opaque preview pixel.
        assert_eq!(px(&preview, CHECKER_PAD as u32 + 24, CHECKER_PAD as u32 + 6)[3], 255);
        assert_ne!(
            px(&preview, CHECKER_PAD as u32 + 24, CHECKER_PAD as u32 + 6),
            [30, 140, 240, 255]
        );
    }

    #[test]
    fn renders_empty_and_warning_vmu_shells() {
        let empty = render_vmu_shell_empty(false);
        let warn = render_vmu_shell_empty(true);
        assert_eq!((empty.width, empty.height), (VMU_SHELL_W, VMU_SHELL_H));
        assert_eq!((warn.width, warn.height), (VMU_SHELL_W, VMU_SHELL_H));
        assert_eq!(px(&empty, 0, 0)[3], 0);
        // Warning shell draws amber '?' inside the LCD while empty shell leaves LCD dark.
        assert_eq!(px(&empty, 8 + 11 + 2, 17 + 9), [18, 24, 34, 255]);
        assert_eq!(px(&warn, 8 + 11 + 2, 17 + 9), [237, 192, 114, 255]);
    }

    #[test]
    fn renders_circular_refresh_icon_with_gap_and_arrowhead() {
        let mask = refresh_icon_mask();
        // Center is hollow.
        assert_eq!(mask[15 * ICON_GRID + 15], 0);
        // Left side of circle is solid.
        assert_eq!(mask[15 * ICON_GRID + 5], 255);
        // Right gap (3 o'clock) is open.
        assert_eq!(mask[15 * ICON_GRID + 26], 0);
        // Upper-right arrowhead region is filled.
        assert!(mask[9 * ICON_GRID + 24] > 0);
    }

    #[test]
    fn merges_vmu_shell_into_compact_2d_rectangles() {
        let img = render_vmu_shell_empty(false);
        let sprite = PixelSprite::from_image(&img);
        assert!(
            sprite.rects.len() < 220,
            "expected compact 2D merge (<220 rects), got {}",
            sprite.rects.len()
        );
        // Reconstruct pixel grid from merged rects and verify exact pixel-for-pixel match.
        let mut rebuilt = vec![[0u8; 4]; (img.width * img.height) as usize];
        let mut covered = vec![0u32; (img.width * img.height) as usize];
        for r in &sprite.rects {
            let rgba = [
                (r.color.r * 255.0).round() as u8,
                (r.color.g * 255.0).round() as u8,
                (r.color.b * 255.0).round() as u8,
                (r.color.a * 255.0).round() as u8,
            ];
            for y in r.y..r.y + r.h {
                for x in r.x..r.x + r.w {
                    let idx = y as usize * img.width as usize + x as usize;
                    covered[idx] += 1;
                    rebuilt[idx] = rgba;
                }
            }
        }
        for y in 0..img.height {
            for x in 0..img.width {
                let idx = (y * img.width + x) as usize;
                let expected = px(&img, x, y);
                if expected[3] == 0 {
                    assert_eq!(covered[idx], 0, "transparent pixel ({x},{y}) covered");
                } else {
                    assert_eq!(covered[idx], 1, "pixel ({x},{y}) covered != 1 time");
                    assert_eq!(rebuilt[idx], expected, "pixel ({x},{y}) mismatch");
                }
            }
        }
    }
}
