use crate::vmu_icon::VmuAppearance;
use crate::vmu_ops::{PixelImage, VmuIconArt};
use iced::advanced::image as adv_image;
use iced::advanced::layout::{self, Layout};
use iced::advanced::renderer;
use iced::advanced::widget::Tree;
use iced::advanced::Widget;
use iced::widget::{container, image};
use iced::{mouse, Border, Color, ContentFit, Element, Length, Rectangle, Size};
use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};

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

fn handle_from_pixel_image(img: &PixelImage) -> image::Handle {
    let expected = (img.width as usize).saturating_mul(img.height as usize).saturating_mul(4);
    if img.width == 0 || img.height == 0 || img.rgba.len() < expected {
        return image::Handle::from_rgba(1, 1, vec![0u8; 4]);
    }
    image::Handle::from_rgba(img.width, img.height, img.rgba[..expected].to_vec())
}

/// Cache Iced RGBA `Handle`s by content hash so `iced_tiny_skia` allocates each
/// premultiplied pixmap once and blits it in a single SIMD `draw_pixmap` call.
fn cached_handle(img: &PixelImage) -> image::Handle {
    static CACHE: OnceLock<Mutex<HashMap<(u32, u32, u64, u64), image::Handle>>> = OnceLock::new();
    let (h1, h2) = hash_bytes_128(&img.rgba);
    let key = (img.width, img.height, h1, h2);
    let cache = CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    if let Ok(guard) = cache.lock() {
        if let Some(handle) = guard.get(&key) {
            return handle.clone();
        }
    }
    let handle = handle_from_pixel_image(img);
    if let Ok(mut guard) = cache.lock() {
        if guard.len() >= 256 {
            guard.clear();
        }
        guard.insert(key, handle.clone());
    }
    handle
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
) -> (image::Handle, u32, u32) {
    static CACHE: OnceLock<Mutex<Vec<(ShellCacheKey, image::Handle, u32, u32)>>> = OnceLock::new();
    let cache = CACHE.get_or_init(|| Mutex::new(Vec::new()));
    if let Ok(guard) = cache.lock() {
        if let Some((_, handle, w, h)) = guard.iter().find(|(k, _, _, _)| {
            k.app == *app && k.checkerboard == checkerboard && k.icon.as_ref() == icon
        }) {
            return (handle.clone(), *w, *h);
        }
    }
    let img = render_vmu_shell(app, icon, checkerboard);
    let (w, h) = (img.width, img.height);
    let handle = handle_from_pixel_image(&img);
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
            handle.clone(),
            w,
            h,
        ));
    }
    (handle, w, h)
}

fn cached_vmu_shell_empty(warning: bool) -> (image::Handle, u32, u32) {
    static EMPTY: OnceLock<(image::Handle, u32, u32)> = OnceLock::new();
    static WARN: OnceLock<(image::Handle, u32, u32)> = OnceLock::new();
    let slot = if warning { &WARN } else { &EMPTY };
    let (handle, w, h) = slot.get_or_init(|| {
        let img = render_vmu_shell_empty(warning);
        let (w, h) = (img.width, img.height);
        (handle_from_pixel_image(&img), w, h)
    });
    (handle.clone(), *w, *h)
}

fn framed_image<'a, Message: 'a>(
    handle: image::Handle,
    width: f32,
    height: f32,
    filter: image::FilterMethod,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
) -> Element<'a, Message> {
    let widget = image(handle)
        .width(Length::Fixed(width))
        .height(Length::Fixed(height))
        .content_fit(ContentFit::Fill)
        .filter_method(filter);
    if padding > 0.0 || background.is_some() || border_color.is_some() {
        let border = match border_color {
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
        container(widget)
            .padding(padding)
            .style(move |_| container::Style {
                background: background.map(Into::into),
                border,
                ..container::Style::default()
            })
            .into()
    } else {
        widget.into()
    }
}

pub(super) fn view<'a, Message: 'a>(
    img: PixelImage,
    scale: f32,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
) -> Element<'a, Message> {
    let w = img.width as f32 * scale;
    let h = img.height as f32 * scale;
    framed_image(
        cached_handle(&img),
        w,
        h,
        image::FilterMethod::Nearest,
        padding,
        background,
        border_color,
    )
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
    let (handle, w, h) = cached_vmu_shell(app, icon, checkerboard);
    framed_image(
        handle,
        w as f32 * scale,
        h as f32 * scale,
        image::FilterMethod::Nearest,
        padding,
        background,
        border_color,
    )
}

pub(super) fn vmu_shell_empty_view<'a, Message: 'a>(
    warning: bool,
    scale: f32,
    padding: f32,
    background: Option<Color>,
    border_color: Option<Color>,
) -> Element<'a, Message> {
    let (handle, w, h) = cached_vmu_shell_empty(warning);
    framed_image(
        handle,
        w as f32 * scale,
        h as f32 * scale,
        image::FilterMethod::Nearest,
        padding,
        background,
        border_color,
    )
}

/// Display full-resolution game cover art via Iced's native bitmap image widget.
pub(super) fn cover_view<'a, Message: 'a>(
    img: &PixelImage,
    display_size: f32,
    padding: f32,
    border_color: Option<Color>,
    background: Option<Color>,
) -> Element<'a, Message> {
    framed_image(
        cached_handle(img),
        display_size,
        display_size,
        image::FilterMethod::Linear,
        padding,
        background,
        border_color,
    )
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

fn cached_refresh_handle(rgba8: [u8; 4]) -> image::Handle {
    static CACHE: OnceLock<Mutex<HashMap<[u8; 4], image::Handle>>> = OnceLock::new();
    let cache = CACHE.get_or_init(|| Mutex::new(HashMap::new()));
    if let Ok(guard) = cache.lock() {
        if let Some(handle) = guard.get(&rgba8) {
            return handle.clone();
        }
    }
    let mask = refresh_icon_mask();
    let mut pixels = vec![0u8; ICON_GRID * ICON_GRID * 4];
    for (i, &alpha) in mask.iter().enumerate() {
        let a = ((alpha as u32 * rgba8[3] as u32 + 127) / 255) as u8;
        let off = i * 4;
        pixels[off] = rgba8[0];
        pixels[off + 1] = rgba8[1];
        pixels[off + 2] = rgba8[2];
        pixels[off + 3] = a;
    }
    let handle = image::Handle::from_rgba(ICON_GRID as u32, ICON_GRID as u32, pixels);
    if let Ok(mut guard) = cache.lock() {
        if guard.len() >= 16 {
            guard.clear();
        }
        guard.insert(rgba8, handle.clone());
    }
    handle
}

struct RefreshIcon {
    size: f32,
}

impl<Message, Theme, Renderer> Widget<Message, Theme, Renderer> for RefreshIcon
where
    Renderer: adv_image::Renderer<Handle = image::Handle>,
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
        let c = style.text_color;
        let rgba8 = [
            (c.r * 255.0).round().clamp(0.0, 255.0) as u8,
            (c.g * 255.0).round().clamp(0.0, 255.0) as u8,
            (c.b * 255.0).round().clamp(0.0, 255.0) as u8,
            (c.a * 255.0).round().clamp(0.0, 255.0) as u8,
        ];
        let handle = cached_refresh_handle(rgba8);
        renderer.draw_image(
            adv_image::Image::new(handle).filter_method(image::FilterMethod::Linear),
            bounds,
            clip,
        );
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
    fn caches_rgba_image_handles_by_content_identity() {
        let img_a = render_vmu_shell_empty(false);
        let img_b = render_vmu_shell_empty(false);
        let img_c = render_vmu_shell_empty(true);
        let h_a = cached_handle(&img_a);
        let h_b = cached_handle(&img_b);
        let h_c = cached_handle(&img_c);
        assert_eq!(h_a.id(), h_b.id());
        assert_ne!(h_a.id(), h_c.id());

        let cover = PixelImage {
            width: 256,
            height: 256,
            rgba: vec![128; 256 * 256 * 4],
        };
        let handle = cached_handle(&cover);
        match handle {
            image::Handle::Rgba { width, height, .. } => {
                assert_eq!((width, height), (256, 256));
            }
            _ => panic!("expected RGBA handle"),
        }
    }
}
