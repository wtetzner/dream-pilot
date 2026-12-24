use crate::connection::Endpoint;
use crate::{files, read_reply, send_file, Slot, BLOCK_SIZE, HEADER_SIZE, PROTOCOL_VERSION};
use std::fs;
use std::io::{BufRead, Cursor};
use std::path::Path;

pub(super) const ICON_SHAPES: usize = 124;
pub(super) const ICONDATA_FILENAME: &str = "ICONDATA_VMS";
pub(super) const DEFAULT_ALPHA: u8 = 220;

const MAX_IMAGE_DIM: u32 = 16_384;
const MAX_IMAGE_PIXELS: usize = 64 * 1024 * 1024;
const ICONDATA_MONO_OFFSET: u32 = 24;
const ICONDATA_COLOR_OFFSET: u32 = 152;
const ICONDATA_MONO_BYTES: usize = 128;
const ICONDATA_COLOR_BYTES: usize = 32 + 512;

pub(super) const BIOS_ICON_NAMES: [&str; ICON_SHAPES] = [
    "VMU",
    "Earth",
    "Saturn",
    "Quarter moon",
    "Laughing face",
    "Smiling face",
    "Casual face",
    "Angry face",
    "Cow",
    "Horse",
    "Rabbit",
    "Cat",
    "Chick",
    "Lion",
    "Monkey",
    "Panda",
    "Bear",
    "Pig",
    "Dog",
    "Fish",
    "Octopus",
    "Squid",
    "Whale",
    "Crab",
    "Butterfly",
    "Ladybug",
    "Angler fish",
    "Penguin",
    "Cherries",
    "Tulip",
    "Leaf",
    "Sakura",
    "Apple",
    "Ice cream",
    "Cactus",
    "Piano",
    "Guitar",
    "Eighth note",
    "Treble clef",
    "Boat",
    "Car",
    "Helmet",
    "Motorcycle",
    "Van",
    "Truck",
    "Clock",
    "Telephone",
    "Pencil",
    "Cup",
    "Silverware",
    "House",
    "Bell",
    "Crown",
    "Sock",
    "Cake",
    "Key",
    "Book",
    "Baseball",
    "Soccer",
    "Bulb",
    "Teddy bear",
    "Bow tie",
    "Bow & arrow",
    "Snowman",
    "Lightning",
    "Sun",
    "Cloud",
    "Umbrella",
    "One star",
    "Two stars",
    "Three stars",
    "Four stars",
    "Heart",
    "Diamond",
    "Spade",
    "Club",
    "Jack",
    "Queen",
    "King",
    "Joker",
    "Island",
    "0",
    "1",
    "2",
    "3",
    "4",
    "5",
    "6",
    "7",
    "8",
    "9",
    "A",
    "B",
    "C",
    "D",
    "E",
    "F",
    "G",
    "H",
    "I",
    "J",
    "K",
    "L",
    "M",
    "N",
    "O",
    "P",
    "Q",
    "R",
    "S",
    "T",
    "U",
    "V",
    "W",
    "X",
    "Y",
    "Z",
    "Checker board",
    "Grid",
    "Light gray",
    "Diagonal grid",
    "Pacman grid",
    "Dark gray",
    "Embroidery",
];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct ColorPreset {
    pub name: &'static str,
    pub use_custom_color: bool,
    pub red: u8,
    pub green: u8,
    pub blue: u8,
    pub alpha: u8,
}

pub(super) const COLOR_PRESETS: [ColorPreset; 13] = [
    ColorPreset { name: "Default", use_custom_color: false, red: 0, green: 0, blue: 0, alpha: 0 },
    ColorPreset { name: "Dreamcast Blue", use_custom_color: true, red: 30, green: 120, blue: 220, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Ocean", use_custom_color: true, red: 0, green: 160, blue: 210, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Teal", use_custom_color: true, red: 20, green: 175, blue: 145, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Emerald", use_custom_color: true, red: 40, green: 175, blue: 85, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Lime", use_custom_color: true, red: 135, green: 195, blue: 50, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Gold", use_custom_color: true, red: 235, green: 185, blue: 35, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Dreamcast Orange", use_custom_color: true, red: 240, green: 110, blue: 25, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Coral", use_custom_color: true, red: 235, green: 80, blue: 95, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Crimson", use_custom_color: true, red: 205, green: 40, blue: 55, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Magenta", use_custom_color: true, red: 195, green: 55, blue: 165, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Violet", use_custom_color: true, red: 125, green: 75, blue: 215, alpha: DEFAULT_ALPHA },
    ColorPreset { name: "Silver", use_custom_color: true, red: 175, green: 185, blue: 200, alpha: DEFAULT_ALPHA },
];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct VmuAppearance {
    pub use_custom_color: bool,
    pub red: u8,
    pub green: u8,
    pub blue: u8,
    pub alpha: u8,
    pub icon_shape: u8,
    pub has_icondata: bool,
}

impl VmuAppearance {
    pub(super) fn shape_name(&self) -> &'static str {
        BIOS_ICON_NAMES
            .get(self.icon_shape as usize)
            .copied()
            .unwrap_or("Unknown")
    }

    pub(super) fn color_summary(&self) -> String {
        if !self.use_custom_color {
            return "Default".into();
        }
        for preset in &COLOR_PRESETS[1..] {
            if preset.red == self.red
                && preset.green == self.green
                && preset.blue == self.blue
                && preset.alpha == self.alpha
            {
                return format!(
                    "{} (#{:02X}{:02X}{:02X}, alpha {})",
                    preset.name, self.red, self.green, self.blue, self.alpha
                );
            }
        }
        format!(
            "#{:02X}{:02X}{:02X} (alpha {})",
            self.red, self.green, self.blue, self.alpha
        )
    }
}

fn normalize_key(value: &str) -> String {
    value
        .chars()
        .filter(|ch| ch.is_ascii_alphanumeric())
        .map(|ch| ch.to_ascii_lowercase())
        .collect()
}

pub(super) fn parse_shape(value: &str) -> Result<u8, String> {
    let trimmed = value.trim();
    if let Ok(number) = trimmed.parse::<usize>() {
        if number < ICON_SHAPES {
            return Ok(number as u8);
        }
        return Err(format!(
            "icon shape must be between 0 and {} (or a built-in icon name)",
            ICON_SHAPES - 1
        ));
    }
    let key = normalize_key(trimmed);
    if !key.is_empty() {
        for (index, name) in BIOS_ICON_NAMES.iter().enumerate() {
            if normalize_key(name) == key {
                return Ok(index as u8);
            }
        }
        if key == "bowandarrow" {
            return Ok(62);
        }
    }
    Err(format!(
        "unknown VMU icon shape '{value}' (use 0–{} or run `dream-pilot icon --list-shapes`)",
        ICON_SHAPES - 1
    ))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum ColorSpec {
    Default,
    Rgba(u8, u8, u8, Option<u8>),
}

pub(super) fn parse_color(value: &str) -> Result<ColorSpec, String> {
    let trimmed = value.trim();
    let key = normalize_key(trimmed);
    if matches!(key.as_str(), "default" | "none" | "reset") {
        return Ok(ColorSpec::Default);
    }
    for preset in &COLOR_PRESETS[1..] {
        if normalize_key(preset.name) == key {
            return Ok(ColorSpec::Rgba(
                preset.red,
                preset.green,
                preset.blue,
                Some(preset.alpha),
            ));
        }
    }
    match key.as_str() {
        "blue" => return Ok(ColorSpec::Rgba(30, 120, 220, Some(DEFAULT_ALPHA))),
        "orange" => return Ok(ColorSpec::Rgba(240, 110, 25, Some(DEFAULT_ALPHA))),
        "green" => return Ok(ColorSpec::Rgba(40, 175, 85, Some(DEFAULT_ALPHA))),
        "red" => return Ok(ColorSpec::Rgba(205, 40, 55, Some(DEFAULT_ALPHA))),
        "purple" => return Ok(ColorSpec::Rgba(125, 75, 215, Some(DEFAULT_ALPHA))),
        "yellow" => return Ok(ColorSpec::Rgba(235, 185, 35, Some(DEFAULT_ALPHA))),
        "white" => return Ok(ColorSpec::Rgba(240, 240, 240, Some(DEFAULT_ALPHA))),
        "black" => return Ok(ColorSpec::Rgba(20, 20, 25, Some(DEFAULT_ALPHA))),
        _ => {}
    }

    let hex = trimmed
        .strip_prefix('#')
        .or_else(|| trimmed.strip_prefix("0x"))
        .or_else(|| trimmed.strip_prefix("0X"))
        .unwrap_or(trimmed);
    if hex.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        if hex.len() == 3 {
            let r = u8::from_str_radix(&hex[0..1], 16).unwrap() * 17;
            let g = u8::from_str_radix(&hex[1..2], 16).unwrap() * 17;
            let b = u8::from_str_radix(&hex[2..3], 16).unwrap() * 17;
            return Ok(ColorSpec::Rgba(r, g, b, None));
        }
        if hex.len() == 6 {
            let r = u8::from_str_radix(&hex[0..2], 16).unwrap();
            let g = u8::from_str_radix(&hex[2..4], 16).unwrap();
            let b = u8::from_str_radix(&hex[4..6], 16).unwrap();
            return Ok(ColorSpec::Rgba(r, g, b, None));
        }
        if hex.len() == 8 {
            let r = u8::from_str_radix(&hex[0..2], 16).unwrap();
            let g = u8::from_str_radix(&hex[2..4], 16).unwrap();
            let b = u8::from_str_radix(&hex[4..6], 16).unwrap();
            let a = u8::from_str_radix(&hex[6..8], 16).unwrap();
            return Ok(ColorSpec::Rgba(r, g, b, Some(a)));
        }
    }
    Err(format!(
        "expected a hex color (#RRGGBB or #RRGGBBAA), a preset name, or 'default', got '{value}'"
    ))
}

fn appearance_request(
    slot: Slot,
    set: bool,
    appearance: Option<&VmuAppearance>,
    clear_icondata: bool,
) -> [u8; HEADER_SIZE] {
    let mut header = [0u8; HEADER_SIZE];
    header[..4].copy_from_slice(b"VMUA");
    header[4] = PROTOCOL_VERSION;
    header[5] = slot.controller;
    header[6] = slot.number;
    header[7] = u8::from(set);
    if let Some(app) = appearance {
        header[8] = u8::from(app.use_custom_color);
        header[9] = app.red;
        header[10] = app.green;
        header[11] = app.blue;
        header[12] = app.alpha;
        header[13] = app.icon_shape;
    }
    header[14] = u8::from(clear_icondata);
    header
}

fn read_appearance_reply(mut input: impl BufRead) -> Result<VmuAppearance, String> {
    let reply = match read_reply(&mut input) {
        Ok(line) => line,
        Err(message) if message.starts_with("Unsupported upload protocol") => {
            return Err(
                "The receiver does not support VMU appearance settings. Boot the current DreamPilot receiver."
                    .into(),
            );
        }
        Err(message) => return Err(message),
    };
    let fields: Vec<&str> = reply.split_ascii_whitespace().collect();
    if fields.len() != 7 {
        return Err("Dreamcast returned an invalid VMU appearance reply".into());
    }
    let parse_u8 = |s: &str| {
        s.parse::<u8>()
            .map_err(|_| "Dreamcast returned an invalid VMU appearance field".to_string())
    };
    let use_custom = parse_u8(fields[0])?;
    let red = parse_u8(fields[1])?;
    let green = parse_u8(fields[2])?;
    let blue = parse_u8(fields[3])?;
    let alpha = parse_u8(fields[4])?;
    let icon_shape = parse_u8(fields[5])?;
    let has_icondata = parse_u8(fields[6])?;
    if use_custom > 1 || icon_shape as usize >= ICON_SHAPES || has_icondata > 1 {
        return Err("Dreamcast returned an out-of-range VMU appearance reply".into());
    }
    Ok(VmuAppearance {
        use_custom_color: use_custom == 1,
        red,
        green,
        blue,
        alpha,
        icon_shape,
        has_icondata: has_icondata == 1,
    })
}

pub(super) fn query_appearance(
    receiver: &mut Endpoint,
    slot: Slot,
) -> Result<VmuAppearance, String> {
    let input = files::send_request(
        receiver.connect()?,
        &appearance_request(slot, false, None, false),
    )?;
    read_appearance_reply(input)
}

pub(super) fn set_appearance(
    receiver: &mut Endpoint,
    slot: Slot,
    appearance: &VmuAppearance,
    clear_icondata: bool,
) -> Result<VmuAppearance, String> {
    let input = files::send_request(
        receiver.connect()?,
        &appearance_request(slot, true, Some(appearance), clear_icondata),
    )?;
    read_appearance_reply(input)
}

pub(super) fn push_custom_icon(
    receiver: &mut Endpoint,
    slot: Slot,
    icondata: &[u8],
) -> Result<String, String> {
    send_file(
        receiver.connect()?,
        slot,
        ICONDATA_FILENAME,
        true,
        true,
        icondata,
    )
}

#[derive(Clone, Debug, Default)]
pub(super) struct IconOptions {
    pub description: Option<String>,
    pub mono_only: bool,
    pub invert_lcd: bool,
    pub lcd_image: Option<Vec<u8>>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct RgbaImage {
    width: u32,
    height: u32,
    pixels: Vec<[u8; 4]>,
}

fn validate_dimensions(width: u32, height: u32) -> Result<usize, String> {
    if width == 0 || height == 0 || width > MAX_IMAGE_DIM || height > MAX_IMAGE_DIM {
        return Err(format!("unsupported image dimensions {width}x{height}"));
    }
    let count = (width as usize)
        .checked_mul(height as usize)
        .filter(|&n| n <= MAX_IMAGE_PIXELS)
        .ok_or_else(|| format!("image {width}x{height} is too large"))?;
    Ok(count)
}

fn looks_like_raw_icondata(bytes: &[u8]) -> bool {
    if bytes.is_empty()
        || bytes.len() % BLOCK_SIZE != 0
        || bytes.len() > 8 * BLOCK_SIZE
        || bytes.len() < 24
    {
        return false;
    }
    if image::guess_format(bytes).is_ok() {
        return false;
    }
    let mono_offset = u32::from_le_bytes(bytes[16..20].try_into().unwrap()) as usize;
    let color_offset = u32::from_le_bytes(bytes[20..24].try_into().unwrap()) as usize;
    let mono_ok = mono_offset >= 24 && mono_offset + ICONDATA_MONO_BYTES <= bytes.len();
    let color_ok = color_offset >= 24 && color_offset + ICONDATA_COLOR_BYTES <= bytes.len();
    (mono_ok || color_ok)
        && (mono_offset == 0 || mono_ok)
        && (color_offset == 0 || color_ok)
}

pub(super) fn load_icon_file(path: &Path, options: &IconOptions) -> Result<Vec<u8>, String> {
    let bytes = fs::read(path).map_err(|error| format!("{}: {error}", path.display()))?;
    let is_vms_ext = path
        .extension()
        .and_then(|ext| ext.to_str())
        .is_some_and(|ext| ext.eq_ignore_ascii_case("vms"));
    if is_vms_ext || looks_like_raw_icondata(&bytes) {
        if !looks_like_raw_icondata(&bytes) {
            return Err(format!(
                "{}: not a valid ICONDATA_VMS file (expected 512-byte blocks with valid icon offsets)",
                path.display()
            ));
        }
        return Ok(bytes);
    }
    convert_image_to_icondata(&bytes, options)
        .map_err(|error| format!("{}: {error}", path.display()))
}

pub(super) fn convert_image_to_icondata(
    bytes: &[u8],
    options: &IconOptions,
) -> Result<Vec<u8>, String> {
    let source = decode_image(bytes)?;
    let color_32 = resize_to_32x32(&source);
    let lcd_32 = match &options.lcd_image {
        Some(lcd_bytes) => resize_to_32x32(&decode_image(lcd_bytes)?),
        None => color_32.clone(),
    };
    let mono = to_monochrome_lcd(&lcd_32, options.invert_lcd);
    let description = options
        .description
        .as_deref()
        .unwrap_or("DreamPilot icon");
    if options.mono_only {
        Ok(encode_icondata(description, &mono, None))
    } else {
        let (palette, pixels) = quantize_argb4444(&color_32);
        Ok(encode_icondata(description, &mono, Some((&palette, &pixels))))
    }
}

fn encode_icondata(
    description: &str,
    mono: &[u8; ICONDATA_MONO_BYTES],
    color: Option<(&[u16; 16], &[u8; 512])>,
) -> Vec<u8> {
    let total_size = if color.is_some() { 2 * BLOCK_SIZE } else { BLOCK_SIZE };
    let mut out = vec![0u8; total_size];
    let mut desc_bytes = [b' '; 16];
    for (slot, byte) in desc_bytes.iter_mut().zip(description.bytes()) {
        *slot = if (0x20..=0x7e).contains(&byte) {
            byte
        } else {
            b' '
        };
    }
    out[..16].copy_from_slice(&desc_bytes);
    out[16..20].copy_from_slice(&ICONDATA_MONO_OFFSET.to_le_bytes());
    let color_offset = if color.is_some() {
        ICONDATA_COLOR_OFFSET
    } else {
        0
    };
    out[20..24].copy_from_slice(&color_offset.to_le_bytes());
    let mono_start = ICONDATA_MONO_OFFSET as usize;
    out[mono_start..mono_start + ICONDATA_MONO_BYTES].copy_from_slice(mono);
    if let Some((palette, pixels)) = color {
        let color_start = ICONDATA_COLOR_OFFSET as usize;
        for (i, &entry) in palette.iter().enumerate() {
            out[color_start + i * 2..color_start + i * 2 + 2]
                .copy_from_slice(&entry.to_le_bytes());
        }
        out[color_start + 32..color_start + 32 + 512].copy_from_slice(pixels);
    }
    out
}

fn resize_to_32x32(image: &RgbaImage) -> [[u8; 4]; 32 * 32] {
    if image.width == 32 && image.height == 32 {
        let mut out = [[0u8; 4]; 32 * 32];
        out.copy_from_slice(&image.pixels);
        return out;
    }

    let sw = image.width as f64;
    let sh = image.height as f64;
    let scale = (32.0 / sw).min(32.0 / sh);
    let tw = ((sw * scale).round() as usize).clamp(1, 32);
    let th = ((sh * scale).round() as usize).clamp(1, 32);
    let ox = (32 - tw) / 2;
    let oy = (32 - th) / 2;
    let mut out = [[0u8; 4]; 32 * 32];

    let exact_upscale =
        tw >= image.width as usize && th >= image.height as usize
        && tw % image.width as usize == 0 && th % image.height as usize == 0;

    for dy in 0..th {
        for dx in 0..tw {
            let pixel = if exact_upscale {
                let sx = dx * image.width as usize / tw;
                let sy = dy * image.height as usize / th;
                image.pixels[sy * image.width as usize + sx]
            } else if image.width as usize >= tw && image.height as usize >= th {
                // Premultiplied-alpha area averaging avoids dark fringes around transparency.
                let x0 = dx as f64 * sw / tw as f64;
                let x1 = (dx + 1) as f64 * sw / tw as f64;
                let y0 = dy as f64 * sh / th as f64;
                let y1 = (dy + 1) as f64 * sh / th as f64;
                let ix0 = x0.floor() as usize;
                let ix1 = (x1.ceil() as usize).min(image.width as usize);
                let iy0 = y0.floor() as usize;
                let iy1 = (y1.ceil() as usize).min(image.height as usize);
                let (mut pr, mut pg, mut pb, mut pa, mut area) = (0.0, 0.0, 0.0, 0.0, 0.0);
                for sy in iy0..iy1 {
                    let wy = (y1.min((sy + 1) as f64) - y0.max(sy as f64)).max(0.0);
                    for sx in ix0..ix1 {
                        let wx = (x1.min((sx + 1) as f64) - x0.max(sx as f64)).max(0.0);
                        let w = wx * wy;
                        let p = image.pixels[sy * image.width as usize + sx];
                        let a = p[3] as f64 / 255.0;
                        pr += p[0] as f64 * a * w;
                        pg += p[1] as f64 * a * w;
                        pb += p[2] as f64 * a * w;
                        pa += a * w;
                        area += w;
                    }
                }
                if area <= 0.0 || pa <= 1e-6 {
                    [0, 0, 0, 0]
                } else {
                    [
                        (pr / pa).round().clamp(0.0, 255.0) as u8,
                        (pg / pa).round().clamp(0.0, 255.0) as u8,
                        (pb / pa).round().clamp(0.0, 255.0) as u8,
                        (pa / area * 255.0).round().clamp(0.0, 255.0) as u8,
                    ]
                }
            } else {
                // Premultiplied bilinear sampling for non-integer upscaling / mixed aspect.
                let fx = ((dx as f64 + 0.5) * sw / tw as f64 - 0.5).clamp(0.0, sw - 1.0);
                let fy = ((dy as f64 + 0.5) * sh / th as f64 - 0.5).clamp(0.0, sh - 1.0);
                let x0 = fx.floor() as usize;
                let y0 = fy.floor() as usize;
                let x1 = (x0 + 1).min(image.width as usize - 1);
                let y1 = (y0 + 1).min(image.height as usize - 1);
                let tx = fx - x0 as f64;
                let ty = fy - y0 as f64;
                let samples = [
                    (image.pixels[y0 * image.width as usize + x0], (1.0 - tx) * (1.0 - ty)),
                    (image.pixels[y0 * image.width as usize + x1], tx * (1.0 - ty)),
                    (image.pixels[y1 * image.width as usize + x0], (1.0 - tx) * ty),
                    (image.pixels[y1 * image.width as usize + x1], tx * ty),
                ];
                let (mut pr, mut pg, mut pb, mut pa) = (0.0, 0.0, 0.0, 0.0);
                for (p, w) in samples {
                    let a = p[3] as f64 / 255.0;
                    pr += p[0] as f64 * a * w;
                    pg += p[1] as f64 * a * w;
                    pb += p[2] as f64 * a * w;
                    pa += a * w;
                }
                if pa <= 1e-6 {
                    [0, 0, 0, 0]
                } else {
                    [
                        (pr / pa).round().clamp(0.0, 255.0) as u8,
                        (pg / pa).round().clamp(0.0, 255.0) as u8,
                        (pb / pa).round().clamp(0.0, 255.0) as u8,
                        (pa * 255.0).round().clamp(0.0, 255.0) as u8,
                    ]
                }
            };
            out[(oy + dy) * 32 + (ox + dx)] = pixel;
        }
    }
    out
}

fn to_nibble(channel: u8) -> u16 {
    ((channel as u16) * 15 + 127) / 255
}

fn rgba_to_argb4444(p: [u8; 4]) -> u16 {
    let a = to_nibble(p[3]);
    if a == 0 {
        return 0;
    }
    (a << 12) | (to_nibble(p[0]) << 8) | (to_nibble(p[1]) << 4) | to_nibble(p[2])
}

fn argb4444_to_rgba(c: u16) -> [u8; 4] {
    [
        (((c >> 8) & 15) * 17) as u8,
        (((c >> 4) & 15) * 17) as u8,
        ((c & 15) * 17) as u8,
        (((c >> 12) & 15) * 17) as u8,
    ]
}

fn quantize_argb4444(pixels: &[[u8; 4]; 32 * 32]) -> ([u16; 16], [u8; 512]) {
    let mut has_transparent = false;
    let mut counts: Vec<(u16, u32)> = Vec::new();
    for &p in pixels {
        let q = rgba_to_argb4444(p);
        if (q >> 12) == 0 {
            has_transparent = true;
            continue;
        }
        if let Some((_, count)) = counts.iter_mut().find(|(color, _)| *color == q) {
            *count += 1;
        } else {
            counts.push((q, 1));
        }
    }

    let mut palette = [0u16; 16];
    let start_slot = usize::from(has_transparent);
    let max_opaque = 16 - start_slot;

    let chosen: Vec<u16> = if counts.len() <= max_opaque {
        counts.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
        counts.into_iter().map(|(c, _)| c).collect()
    } else {
        // Weighted median-cut quantization in RGBA space.
        let mut buckets: Vec<Vec<([u8; 4], u32)>> = vec![counts
            .into_iter()
            .map(|(c, n)| (argb4444_to_rgba(c), n))
            .collect()];

        while buckets.len() < max_opaque {
            let mut best_bucket = None;
            let mut best_score = 0u64;
            let mut best_axis = 0usize;
            for (bi, bucket) in buckets.iter().enumerate() {
                if bucket.len() <= 1 {
                    continue;
                }
                let mut mins = [255u8; 4];
                let mut maxs = [0u8; 4];
                let mut total = 0u64;
                for &(rgba, n) in bucket {
                    total += n as u64;
                    for ch in 0..4 {
                        mins[ch] = mins[ch].min(rgba[ch]);
                        maxs[ch] = maxs[ch].max(rgba[ch]);
                    }
                }
                let mut axis = 0;
                let mut span = 0u64;
                for ch in 0..4 {
                    let weight = if ch == 3 { 2 } else { 1 };
                    let s = (maxs[ch] - mins[ch]) as u64 * weight;
                    if s > span {
                        span = s;
                        axis = ch;
                    }
                }
                let score = span * total;
                if score > best_score {
                    best_score = score;
                    best_bucket = Some(bi);
                    best_axis = axis;
                }
            }
            let Some(bi) = best_bucket else {
                break;
            };
            let mut bucket = buckets.swap_remove(bi);
            bucket.sort_by_key(|&(rgba, _)| rgba[best_axis]);
            let total: u32 = bucket.iter().map(|&(_, n)| n).sum();
            let half = total / 2;
            let mut acc = 0u32;
            let mut split = 1usize;
            for (idx, &(_, n)) in bucket.iter().enumerate() {
                acc += n;
                if acc >= half && idx + 1 < bucket.len() {
                    split = idx + 1;
                    break;
                }
            }
            let right = bucket.split_off(split);
            buckets.push(bucket);
            buckets.push(right);
        }

        let mut colors: Vec<u16> = Vec::with_capacity(buckets.len());
        for bucket in buckets {
            let (mut sr, mut sg, mut sb, mut sa, mut sw) = (0u64, 0u64, 0u64, 0u64, 0u64);
            for (rgba, n) in bucket {
                let w = n as u64;
                sr += rgba[0] as u64 * w;
                sg += rgba[1] as u64 * w;
                sb += rgba[2] as u64 * w;
                sa += rgba[3] as u64 * w;
                sw += w;
            }
            if sw > 0 {
                let avg = [
                    (sr / sw) as u8,
                    (sg / sw) as u8,
                    (sb / sw) as u8,
                    ((sa / sw) as u8).max(17),
                ];
                colors.push(rgba_to_argb4444(avg));
            }
        }
        colors
    };

    let used = start_slot + chosen.len();
    for (i, color) in chosen.into_iter().enumerate() {
        palette[start_slot + i] = color;
    }
    let palette_rgba: Vec<[u8; 4]> = palette[..used]
        .iter()
        .map(|&c| argb4444_to_rgba(c))
        .collect();

    let mut packed = [0u8; 512];
    for row in 0..32 {
        for col in (0..32).step_by(2) {
            let left = nearest_palette_index(pixels[row * 32 + col], &palette_rgba, has_transparent);
            let right =
                nearest_palette_index(pixels[row * 32 + col + 1], &palette_rgba, has_transparent);
            packed[row * 16 + col / 2] = (left << 4) | right;
        }
    }
    (palette, packed)
}

fn nearest_palette_index(pixel: [u8; 4], palette: &[[u8; 4]], has_transparent: bool) -> u8 {
    if has_transparent && to_nibble(pixel[3]) == 0 {
        return 0;
    }
    let start = usize::from(has_transparent);
    let mut best = start;
    let mut best_dist = u32::MAX;
    for (i, &cand) in palette.iter().enumerate().skip(start) {
        let dr = pixel[0] as i32 - cand[0] as i32;
        let dg = pixel[1] as i32 - cand[1] as i32;
        let db = pixel[2] as i32 - cand[2] as i32;
        let da = pixel[3] as i32 - cand[3] as i32;
        let dist = (dr * dr + dg * dg + db * db + 4 * da * da) as u32;
        if dist < best_dist {
            best_dist = dist;
            best = i;
        }
    }
    best as u8
}

fn to_monochrome_lcd(pixels: &[[u8; 4]; 32 * 32], invert: bool) -> [u8; ICONDATA_MONO_BYTES] {
    let mut hist = [0u32; 256];
    let mut opaque_count = 0u32;
    let mut luma_min = 255u8;
    let mut luma_max = 0u8;
    let mut lumas = [0u8; 32 * 32];
    let mut opaque = [false; 32 * 32];

    for (i, &p) in pixels.iter().enumerate() {
        if p[3] >= 128 {
            let luma = ((299u32 * p[0] as u32 + 587u32 * p[1] as u32 + 114u32 * p[2] as u32)
                / 1000) as u8;
            lumas[i] = luma;
            opaque[i] = true;
            hist[luma as usize] += 1;
            opaque_count += 1;
            luma_min = luma_min.min(luma);
            luma_max = luma_max.max(luma);
        }
    }

    let mut bits = [false; 32 * 32];
    let transparent_count = (32 * 32) as u32 - opaque_count;
    if opaque_count > 0 {
        let solid_silhouette =
            transparent_count >= 128 && (luma_max.saturating_sub(luma_min) < 72);
        if solid_silhouette {
            bits = opaque;
        } else {
            // Otsu's threshold across opaque pixels.
            let total = opaque_count as f64;
            let sum_all: f64 = hist
                .iter()
                .enumerate()
                .map(|(v, &c)| v as f64 * c as f64)
                .sum();
            let mut sum_b = 0.0;
            let mut w_b = 0.0;
            let mut best_var = -1.0;
            let mut threshold = 128u8;
            for (t, &c) in hist.iter().enumerate() {
                w_b += c as f64;
                if w_b <= 0.0 {
                    continue;
                }
                let w_f = total - w_b;
                if w_f <= 0.0 {
                    break;
                }
                sum_b += t as f64 * c as f64;
                let m_b = sum_b / w_b;
                let m_f = (sum_all - sum_b) / w_f;
                let var = w_b * w_f * (m_b - m_f) * (m_b - m_f);
                if var > best_var {
                    best_var = var;
                    threshold = t as u8;
                }
            }
            let mut lit = 0u32;
            for i in 0..32 * 32 {
                if opaque[i] && lumas[i] <= threshold {
                    bits[i] = true;
                    lit += 1;
                }
            }
            // For bright transparent logos, avoid leaving the LCD nearly blank.
            if transparent_count >= 128 && lit * 4 < opaque_count {
                for i in 0..32 * 32 {
                    if opaque[i] {
                        bits[i] = !bits[i];
                    }
                }
            }
        }
    }

    let mut out = [0u8; ICONDATA_MONO_BYTES];
    for y in 0..32 {
        for x in 0..32 {
            let on = bits[y * 32 + x] ^ invert;
            if on {
                out[y * 4 + (x >> 3)] |= 0x80u8 >> (x & 7);
            }
        }
    }
    out
}

fn decode_image(bytes: &[u8]) -> Result<RgbaImage, String> {
    let mut reader = image::ImageReader::new(Cursor::new(bytes))
        .with_guessed_format()
        .map_err(|error| format!("could not inspect image: {error}"))?;
    let mut limits = image::Limits::default();
    limits.max_image_width = Some(MAX_IMAGE_DIM);
    limits.max_image_height = Some(MAX_IMAGE_DIM);
    limits.max_alloc = Some((MAX_IMAGE_PIXELS as u64) * 4);
    reader.limits(limits);
    let decoded = reader
        .decode()
        .map_err(|error| {
            format!(
                "could not decode image ({error}; supported: PNG, JPEG, GIF, BMP, WebP, ICO, PPM/PGM, or raw ICONDATA_VMS)"
            )
        })?
        .to_rgba8();
    let (width, height) = decoded.dimensions();
    validate_dimensions(width, height)?;
    let pixels = decoded
        .chunks_exact(4)
        .map(|chunk| [chunk[0], chunk[1], chunk[2], chunk[3]])
        .collect();
    Ok(RgbaImage {
        width,
        height,
        pixels,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::crc32;

    fn make_png(width: u32, height: u32, color_type: u8, raw_scanlines: &[u8]) -> Vec<u8> {
        let mut out = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
        let push_chunk = |out: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]| {
            out.extend_from_slice(&(data.len() as u32).to_be_bytes());
            let crc_start = out.len();
            out.extend_from_slice(kind);
            out.extend_from_slice(data);
            let c = crc32(&out[crc_start..]);
            out.extend_from_slice(&c.to_be_bytes());
        };
        let mut ihdr = Vec::with_capacity(13);
        ihdr.extend_from_slice(&width.to_be_bytes());
        ihdr.extend_from_slice(&height.to_be_bytes());
        ihdr.extend_from_slice(&[8, color_type, 0, 0, 0]);
        push_chunk(&mut out, b"IHDR", &ihdr);

        // Wrap raw scanlines in valid zlib with uncompressed DEFLATE blocks.
        let mut zlib = vec![0x78, 0x01];
        let mut offset = 0;
        while offset < raw_scanlines.len() || offset == 0 {
            let end = (offset + 65535).min(raw_scanlines.len());
            let bfinal = u8::from(end == raw_scanlines.len());
            let chunk = &raw_scanlines[offset..end];
            zlib.push(bfinal);
            let len = chunk.len() as u16;
            zlib.extend_from_slice(&len.to_le_bytes());
            zlib.extend_from_slice(&(!len).to_le_bytes());
            zlib.extend_from_slice(chunk);
            offset = end;
            if raw_scanlines.is_empty() {
                break;
            }
        }
        let (mut s1, mut s2) = (1u32, 0u32);
        for &b in raw_scanlines {
            s1 = (s1 + b as u32) % 65521;
            s2 = (s2 + s1) % 65521;
        }
        zlib.extend_from_slice(&((s2 << 16) | s1).to_be_bytes());
        push_chunk(&mut out, b"IDAT", &zlib);
        push_chunk(&mut out, b"IEND", &[]);
        out
    }

    #[test]
    fn shape_and_color_parsers_accept_names_numbers_and_hex() {
        assert_eq!(parse_shape("0").unwrap(), 0);
        assert_eq!(parse_shape("123").unwrap(), 123);
        assert_eq!(parse_shape("cat").unwrap(), 11);
        assert_eq!(parse_shape("Quarter Moon").unwrap(), 3);
        assert_eq!(parse_shape("bow-and-arrow").unwrap(), 62);
        assert!(parse_shape("124").is_err());

        assert_eq!(parse_color("default").unwrap(), ColorSpec::Default);
        assert_eq!(parse_color("#1e90ff").unwrap(), ColorSpec::Rgba(0x1e, 0x90, 0xff, None));
        assert_eq!(
            parse_color("1e90ffc8").unwrap(),
            ColorSpec::Rgba(0x1e, 0x90, 0xff, Some(0xc8))
        );
        assert_eq!(parse_color("#f0a").unwrap(), ColorSpec::Rgba(0xff, 0x00, 0xaa, None));
        assert_eq!(
            parse_color("dreamcast-orange").unwrap(),
            ColorSpec::Rgba(240, 110, 25, Some(DEFAULT_ALPHA))
        );
        assert!(parse_color("not-a-color").is_err());
    }

    #[test]
    fn appearance_wire_requests_and_replies() {
        let slot = Slot { controller: 1, number: 2 };
        let app = VmuAppearance {
            use_custom_color: true,
            red: 30,
            green: 120,
            blue: 220,
            alpha: 200,
            icon_shape: 11,
            has_icondata: false,
        };
        let req = appearance_request(slot, true, Some(&app), true);
        assert_eq!(req.len(), HEADER_SIZE);
        assert_eq!(
            &req[..15],
            &[b'V', b'M', b'U', b'A', PROTOCOL_VERSION, 1, 2, 1, 1, 30, 120, 220, 200, 11, 1]
        );
        assert!(req[15..].iter().all(|&b| b == 0));

        let parsed = read_appearance_reply(&b"OK 1 30 120 220 200 11 1\n"[..]).unwrap();
        assert!(parsed.use_custom_color && parsed.red == 30 && parsed.icon_shape == 11 && parsed.has_icondata);
        assert!(read_appearance_reply(&b"OK 1 0 0 0 0 124 0\n"[..]).is_err());
        let legacy = read_appearance_reply(
            &b"ERR Unsupported upload protocol. Update the receiver and uploader together.\n"[..],
        )
        .unwrap_err();
        assert!(legacy.contains("does not support VMU appearance"));
    }

    #[test]
    fn converts_png_with_transparency_losslessly_into_icondata() {
        // 32x32 RGBA PNG: transparent border with two exact opaque squares.
        let mut scanlines = Vec::new();
        for y in 0..32 {
            scanlines.push(0); // None filter
            for x in 0..32 {
                let px = if (4..16).contains(&x) && (4..28).contains(&y) {
                    [0xFF, 0x00, 0x00, 0xFF]
                } else if (16..28).contains(&x) && (4..28).contains(&y) {
                    [0x00, 0x88, 0xFF, 0xFF]
                } else {
                    [0, 0, 0, 0]
                };
                scanlines.extend_from_slice(&px);
            }
        }
        let png = make_png(32, 32, 6, &scanlines);
        let vms = convert_image_to_icondata(
            &png,
            &IconOptions {
                description: Some("My Dreamcast".into()),
                ..IconOptions::default()
            },
        )
        .unwrap();
        assert_eq!(vms.len(), 2 * BLOCK_SIZE);
        assert!(looks_like_raw_icondata(&vms));
        assert_eq!(&vms[..16], b"My Dreamcast    ");
        assert_eq!(u32::from_le_bytes(vms[16..20].try_into().unwrap()), 24);
        assert_eq!(u32::from_le_bytes(vms[20..24].try_into().unwrap()), 152);
        // Palette slot 0 is transparent, and red + blue are preserved losslessly.
        let pal0 = u16::from_le_bytes([vms[152], vms[153]]);
        assert_eq!(pal0, 0);
        let mut pal = Vec::new();
        for i in 0..16 {
            pal.push(u16::from_le_bytes([vms[152 + i * 2], vms[153 + i * 2]]));
        }
        assert!(pal.contains(&0xFF00));
        assert!(pal.contains(&0xF08F));
        // Transparent top-left pixel (0,0) maps to index 0; monochrome LCD bit is off there and on inside logo.
        assert_eq!(vms[152 + 32] >> 4, 0);
        assert_eq!(vms[24] & 0x80, 0);
        assert_ne!(vms[24 + 10 * 4 + 1], 0);
    }

    #[test]
    fn converts_bmp_and_ppm_and_quantizes_more_than_16_colors() {
        // 64x64 24-bit BMP gradient with >16 distinct colors -> downscaled and quantized cleanly.
        let (w, h) = (64usize, 64usize);
        let stride = w * 3;
        let mut bmp = vec![0u8; 54 + stride * h];
        bmp[0..2].copy_from_slice(b"BM");
        bmp[10..14].copy_from_slice(&54u32.to_le_bytes());
        bmp[14..18].copy_from_slice(&40u32.to_le_bytes());
        bmp[18..22].copy_from_slice(&(w as i32).to_le_bytes());
        bmp[22..26].copy_from_slice(&(h as i32).to_le_bytes());
        bmp[26..28].copy_from_slice(&1u16.to_le_bytes());
        bmp[28..30].copy_from_slice(&24u16.to_le_bytes());
        for y in 0..h {
            for x in 0..w {
                let off = 54 + y * stride + x * 3;
                bmp[off] = (x * 4) as u8;
                bmp[off + 1] = (y * 4) as u8;
                bmp[off + 2] = ((x + y) * 2) as u8;
            }
        }
        let vms = convert_image_to_icondata(&bmp, &IconOptions::default()).unwrap();
        assert_eq!(vms.len(), 2 * BLOCK_SIZE);

        // PPM P6 4x4 image -> upscaled cleanly to 32x32, mono-only produces 1 block.
        let mut ppm = b"P6\n4 4\n255\n".to_vec();
        for i in 0..16 {
            let v = if i % 2 == 0 { 0 } else { 255 };
            ppm.extend_from_slice(&[v, v, v]);
        }
        let mono_vms = convert_image_to_icondata(
            &ppm,
            &IconOptions { mono_only: true, ..IconOptions::default() },
        )
        .unwrap();
        assert_eq!(mono_vms.len(), BLOCK_SIZE);
        assert_eq!(u32::from_le_bytes(mono_vms[20..24].try_into().unwrap()), 0);
    }

    #[test]
    fn decodes_gif_with_transparency() {
        // Minimal 2x2 GIF89a with transparent index 0 and solid red index 1.
        // LZW codes (min_code_size=2): clear(4, 3b), 0(3b), 1(3b), 1(3b -> dict=8, width->4b),
        // 0(4b), eoi(5, 4b). LSB-first packed bytes: 0x44, 0x02, 0x05.
        let gif: Vec<u8> = vec![
            b'G', b'I', b'F', b'8', b'9', b'a',
            2, 0, 2, 0, 0x80, 0, 0, // 2x2, 2-color GCT
            0, 0, 0, 255, 0, 0, // color 0=black, color 1=red
            0x21, 0xF9, 4, 0x01, 0, 0, 0, 0, // GCE: transparent index 0
            0x2C, 0, 0, 0, 0, 2, 0, 2, 0, 0, // image descriptor 2x2
            2, // LZW min code size = 2
            3, 0x44, 0x02, 0x05, 0,
            0x3B,
        ];
        let img = decode_image(&gif).unwrap();
        assert_eq!(img.width, 2);
        assert_eq!(img.height, 2);
        assert_eq!(img.pixels[0], [0, 0, 0, 0]);
        assert_eq!(img.pixels[1], [255, 0, 0, 255]);
        assert_eq!(img.pixels[2], [255, 0, 0, 255]);
        assert_eq!(img.pixels[3], [0, 0, 0, 0]);
    }

    #[test]
    fn decodes_baseline_jpeg() {
        // Minimal 1x1 baseline grayscale JPEG (solid white: Y=255 -> DC=+127, quant=1).
        // DC Huffman table 0: 1-bit code '0' -> category 7 (diff = +127 = 0b1111111).
        // AC Huffman table 0: 1-bit code '0' -> EOB (0x00).
        // Scan bits: 0 (cat 7) + 1111111 (+127) + 0 (EOB) + 1111111 (pad) = 0x7F, 0x7F.
        let mut jpeg = vec![0xFF, 0xD8];
        // DQT table 0: all 1s.
        jpeg.extend_from_slice(&[0xFF, 0xDB, 0x00, 67, 0x00]);
        jpeg.extend_from_slice(&[1u8; 64]);
        // SOF0: 8-bit, 1x1, 1 component (id=1, 1x1, qt=0).
        jpeg.extend_from_slice(&[0xFF, 0xC0, 0x00, 11, 8, 0, 1, 0, 1, 1, 1, 0x11, 0]);
        // DHT DC table 0: 1 code of len 1 -> sym 7.
        jpeg.extend_from_slice(&[0xFF, 0xC4, 0x00, 20, 0x00, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 7]);
        // DHT AC table 0: 1 code of len 1 -> sym 0 (EOB).
        jpeg.extend_from_slice(&[0xFF, 0xC4, 0x00, 20, 0x10, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        // SOS: 1 component (id=1, dc=0, ac=0), Ss=0, Se=63, Ah/Al=0.
        jpeg.extend_from_slice(&[0xFF, 0xDA, 0x00, 8, 1, 1, 0x00, 0, 63, 0]);
        // Scan data: DC=+127, EOB.
        jpeg.extend_from_slice(&[0x7F, 0x7F]);
        // EOI.
        jpeg.extend_from_slice(&[0xFF, 0xD9]);

        let img = decode_image(&jpeg).unwrap();
        assert_eq!(img.width, 1);
        assert_eq!(img.height, 1);
        // DC = +127 -> spatial value = round(127/8 + 128) = 144.
        assert_eq!(img.pixels[0], [144, 144, 144, 255]);
    }

    #[test]
    fn decodes_real_repo_png_asset() {
        let png = include_bytes!("../assets/dream-pilot.png");
        let img = decode_image(png).unwrap();
        assert!(img.width >= 64 && img.height >= 64);
        assert_eq!(img.pixels.len(), (img.width * img.height) as usize);
        let vms = convert_image_to_icondata(png, &IconOptions::default()).unwrap();
        assert_eq!(vms.len(), 2 * BLOCK_SIZE);
        assert!(looks_like_raw_icondata(&vms));
        // Both monochrome LCD and 16-color icon must contain non-zero pixel data.
        assert!(vms[24..152].iter().any(|&b| b != 0));
        assert!(vms[152 + 32..152 + 32 + 512].iter().any(|&b| b != 0));
    }
}
