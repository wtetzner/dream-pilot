use crate::vmu_ops::PixelImage;
use image::imageops::FilterType;
use image::{ImageFormat, Rgba, RgbaImage};
use std::collections::{BTreeMap, HashMap};
use std::io::Cursor;
use std::path::Path;

pub(super) const COVER_SIZE: u32 = 256;
pub(super) const COVER_VQ_CODEBOOK_BYTES: usize = 256 * 4 * 2;
pub(super) const COVER_VQ_INDICES_BYTES: usize =
    ((COVER_SIZE / 2) * (COVER_SIZE / 2)) as usize;
pub(super) const COVER_VQ_BYTES: usize = COVER_VQ_CODEBOOK_BYTES + COVER_VQ_INDICES_BYTES;
pub(super) const LEGACY_COVER_SIZE: u32 = 160;
pub(super) const LEGACY_COVER_VQ_BYTES: usize =
    COVER_VQ_CODEBOOK_BYTES + ((LEGACY_COVER_SIZE / 2) * (LEGACY_COVER_SIZE / 2)) as usize;
pub(super) const ARTWORK_MAGIC: &[u8; 8] = b"DPART002";
const BACKDROP_RGB: [u8; 3] = [31, 40, 55];

pub(super) fn normalize_product_id(raw: &str) -> String {
    raw.chars()
        .filter(|c| c.is_ascii_alphanumeric())
        .map(|c| c.to_ascii_uppercase())
        .collect()
}

pub(super) fn normalize_title_key(raw: &str) -> String {
    raw.chars()
        .filter(|c| c.is_ascii_alphanumeric())
        .map(|c| c.to_ascii_lowercase())
        .collect()
}

fn spread_bits(mut v: usize) -> usize {
    v &= 0x3ff;
    v = (v | (v << 8)) & 0x00ff_00ff;
    v = (v | (v << 4)) & 0x0f0f_0f0f;
    v = (v | (v << 2)) & 0x3333_3333;
    v = (v | (v << 1)) & 0x5555_5555;
    v
}

/// PowerVR2 Morton/twiddle order: LSB is Y0, bit 1 is X0.
fn twiddle_square(x: usize, y: usize) -> usize {
    spread_bits(y) | (spread_bits(x) << 1)
}

fn twiddle_rect(x: usize, y: usize, w: usize, h: usize) -> usize {
    let min = w.min(h);
    let tile_x = x / min;
    let tile_y = y / min;
    let tiles_per_row = (w / min).max(1);
    (tile_y * tiles_per_row + tile_x) * (min * min) + twiddle_square(x % min, y % min)
}

fn decode_pvr_pixel(pixel_fmt: u8, word: u16) -> [u8; 4] {
    match pixel_fmt {
        // ARGB1555 (and Headhunter's 0x06 quirk)
        0x00 | 0x06 => {
            let a = if (word & 0x8000) != 0 { 255 } else { 0 };
            let r = ((((word >> 10) & 31) as u32 * 255 + 15) / 31) as u8;
            let g = ((((word >> 5) & 31) as u32 * 255 + 15) / 31) as u8;
            let b = (((word & 31) as u32 * 255 + 15) / 31) as u8;
            [r, g, b, a]
        }
        // RGB565
        0x01 => {
            let r = ((((word >> 11) & 31) as u32 * 255 + 15) / 31) as u8;
            let g = ((((word >> 5) & 63) as u32 * 255 + 31) / 63) as u8;
            let b = (((word & 31) as u32 * 255 + 15) / 31) as u8;
            [r, g, b, 255]
        }
        // ARGB4444
        0x02 => {
            let a = (((word >> 12) & 15) * 17) as u8;
            let r = (((word >> 8) & 15) * 17) as u8;
            let g = (((word >> 4) & 15) * 17) as u8;
            let b = ((word & 15) * 17) as u8;
            [r, g, b, a]
        }
        _ => [0, 0, 0, 255],
    }
}

fn yuv_to_rgba(y: i32, u: i32, v: i32) -> [u8; 4] {
    let r = (y + ((1_402 * v) / 1_000)).clamp(0, 255) as u8;
    let g = (y - ((344 * u + 714 * v) / 1_000)).clamp(0, 255) as u8;
    let b = (y + ((1_772 * u) / 1_000)).clamp(0, 255) as u8;
    [r, g, b, 255]
}

fn small_vq_codebook_entries(width: usize, mip: bool) -> usize {
    if width <= 16 {
        16
    } else if width <= 32 {
        if mip { 64 } else { 32 }
    } else if width <= 64 {
        if mip { 256 } else { 128 }
    } else {
        256
    }
}

/// Decode a Dreamcast PowerVR (.PVR / 0GDTEX.PVR / BOX.DAT entry) texture.
pub(super) fn decode_pvr(bytes: &[u8]) -> Result<RgbaImage, String> {
    let mut pos = 0usize;
    if bytes.get(pos..pos + 4) == Some(b"GBIX") {
        if bytes.len() < pos + 8 {
            return Err("PVR GBIX header is truncated".into());
        }
        let len = u32::from_le_bytes(bytes[pos + 4..pos + 8].try_into().unwrap()) as usize;
        pos = pos
            .checked_add(8)
            .and_then(|v| v.checked_add(len))
            .ok_or("PVR GBIX chunk length overflow")?;
    }
    if bytes.get(pos..pos + 4) != Some(b"PVRT") || bytes.len() < pos + 16 {
        return Err("Missing or truncated PVRT header".into());
    }
    let chunk_len = u32::from_le_bytes(bytes[pos + 4..pos + 8].try_into().unwrap()) as usize;
    let pixel_fmt = bytes[pos + 8];
    let data_fmt = bytes[pos + 9];
    let width = u16::from_le_bytes(bytes[pos + 12..pos + 14].try_into().unwrap()) as usize;
    let height = u16::from_le_bytes(bytes[pos + 14..pos + 16].try_into().unwrap()) as usize;
    if width == 0 || height == 0 || width > 1024 || height > 1024 {
        return Err(format!("Unsupported PVR dimensions {width}x{height}"));
    }
    if !matches!(pixel_fmt, 0x00 | 0x01 | 0x02 | 0x03 | 0x06) {
        return Err(format!("Unsupported PVR pixel format 0x{pixel_fmt:02x}"));
    }

    let payload_start = pos + 16;
    let payload_end = pos
        .checked_add(8)
        .and_then(|v| v.checked_add(chunk_len))
        .unwrap_or(bytes.len())
        .min(bytes.len());
    if payload_end < payload_start {
        return Err("PVR payload is truncated".into());
    }
    let payload = &bytes[payload_start..payload_end];

    let mut out = RgbaImage::new(width as u32, height as u32);
    match data_fmt {
        // VQ / VQ Mipmaps / Small VQ / Small VQ Mipmaps
        0x03 | 0x04 | 0x10 | 0x11 => {
            if width != height || !width.is_power_of_two() || width < 2 {
                return Err("VQ PVR textures must have power-of-two square dimensions".into());
            }
            let mip = matches!(data_fmt, 0x04 | 0x11);
            let cb_entries = if matches!(data_fmt, 0x10 | 0x11) {
                small_vq_codebook_entries(width, mip)
            } else {
                256
            };
            let cb_bytes = cb_entries * 8;
            let idx_count = (width / 2) * (height / 2);
            if payload.len() < cb_bytes + idx_count {
                return Err("VQ PVR payload is truncated".into());
            }
            let cb_raw = &payload[..cb_bytes];
            let indices = if mip {
                &payload[payload.len() - idx_count..]
            } else {
                &payload[cb_bytes..cb_bytes + idx_count]
            };

            let mut codebook = vec![[[0u8; 4]; 4]; cb_entries];
            for (i, entry) in codebook.iter_mut().enumerate() {
                let off = i * 8;
                let w0 = u16::from_le_bytes([cb_raw[off], cb_raw[off + 1]]);
                let w1 = u16::from_le_bytes([cb_raw[off + 2], cb_raw[off + 3]]);
                let w2 = u16::from_le_bytes([cb_raw[off + 4], cb_raw[off + 5]]);
                let w3 = u16::from_le_bytes([cb_raw[off + 6], cb_raw[off + 7]]);
                if pixel_fmt == 0x03 {
                    // PowerVR2 VQ 2x2 order: [p00, p01, p10, p11] -> horizontal pairs (p00,p10) & (p01,p11)
                    let u_top = (w0 & 0xff) as i32 - 128;
                    let v_top = (w2 & 0xff) as i32 - 128;
                    entry[0] = yuv_to_rgba((w0 >> 8) as i32, u_top, v_top);
                    entry[2] = yuv_to_rgba((w2 >> 8) as i32, u_top, v_top);
                    let u_bot = (w1 & 0xff) as i32 - 128;
                    let v_bot = (w3 & 0xff) as i32 - 128;
                    entry[1] = yuv_to_rgba((w1 >> 8) as i32, u_bot, v_bot);
                    entry[3] = yuv_to_rgba((w3 >> 8) as i32, u_bot, v_bot);
                } else {
                    entry[0] = decode_pvr_pixel(pixel_fmt, w0);
                    entry[1] = decode_pvr_pixel(pixel_fmt, w1);
                    entry[2] = decode_pvr_pixel(pixel_fmt, w2);
                    entry[3] = decode_pvr_pixel(pixel_fmt, w3);
                }
            }

            let half = width / 2;
            for by in 0..half {
                for bx in 0..half {
                    let code = indices[twiddle_square(bx, by)] as usize;
                    let block = codebook.get(code).copied().unwrap_or([[0, 0, 0, 255]; 4]);
                    let x = (bx * 2) as u32;
                    let y = (by * 2) as u32;
                    out.put_pixel(x, y, Rgba(block[0]));
                    out.put_pixel(x, y + 1, Rgba(block[1]));
                    out.put_pixel(x + 1, y, Rgba(block[2]));
                    out.put_pixel(x + 1, y + 1, Rgba(block[3]));
                }
            }
        }
        // Square Twiddled / Square Twiddled Mipmaps / Rectangle / Rectangle Twiddled
        0x01 | 0x02 | 0x09 | 0x0D | 0x12 => {
            let mip = matches!(data_fmt, 0x02 | 0x12);
            let linear = data_fmt == 0x09;
            let top_bytes = width * height * 2;
            if payload.len() < top_bytes {
                return Err("Uncompressed PVR payload is truncated".into());
            }
            let raw = if mip {
                &payload[payload.len() - top_bytes..]
            } else {
                &payload[..top_bytes]
            };
            let read_word = |index: usize| -> u16 {
                let off = index * 2;
                u16::from_le_bytes([raw[off], raw[off + 1]])
            };
            if pixel_fmt == 0x03 {
                for y in 0..height {
                    for x in (0..width).step_by(2) {
                        let i0 = if linear {
                            y * width + x
                        } else {
                            twiddle_rect(x, y, width, height)
                        };
                        let i1 = if linear {
                            y * width + x + 1
                        } else {
                            twiddle_rect(x + 1, y, width, height)
                        };
                        let w0 = read_word(i0);
                        let w1 = read_word(i1);
                        let u = (w0 & 0xff) as i32 - 128;
                        let v = (w1 & 0xff) as i32 - 128;
                        out.put_pixel(x as u32, y as u32, Rgba(yuv_to_rgba((w0 >> 8) as i32, u, v)));
                        if x + 1 < width {
                            out.put_pixel(
                                (x + 1) as u32,
                                y as u32,
                                Rgba(yuv_to_rgba((w1 >> 8) as i32, u, v)),
                            );
                        }
                    }
                }
            } else {
                for y in 0..height {
                    for x in 0..width {
                        let idx = if linear {
                            y * width + x
                        } else if width == height {
                            twiddle_square(x, y)
                        } else {
                            twiddle_rect(x, y, width, height)
                        };
                        out.put_pixel(x as u32, y as u32, Rgba(decode_pvr_pixel(pixel_fmt, read_word(idx))));
                    }
                }
            }
        }
        _ => return Err(format!("Unsupported PVR layout format 0x{data_fmt:02x}")),
    }

    Ok(out)
}

/// Parse an openMenu BOX.DAT / ICON.DAT archive into normalized product-ID -> RGBA cover entries.
pub(super) fn parse_box_dat(bytes: &[u8]) -> Result<BTreeMap<String, RgbaImage>, String> {
    if bytes.len() < 16 || &bytes[..4] != b"DAT\x01" {
        return Err("Not a valid openMenu BOX.DAT / ICON.DAT file (expected DAT\\x01 header).".into());
    }
    let chunk_size = u32::from_le_bytes(bytes[4..8].try_into().unwrap()) as usize;
    let chunk_count = u32::from_le_bytes(bytes[8..12].try_into().unwrap()) as usize;
    if chunk_size < 16 || chunk_size > 1024 * 1024 || chunk_count > 50_000 {
        return Err("Unsupported BOX.DAT chunk geometry.".into());
    }
    let index_end = 16usize
        .checked_add(chunk_count.checked_mul(16).ok_or("BOX.DAT index overflow")?)
        .ok_or("BOX.DAT index overflow")?;
    if index_end > bytes.len() {
        return Err("BOX.DAT index table is truncated.".into());
    }

    let mut out = BTreeMap::new();
    for i in 0..chunk_count {
        let entry = &bytes[16 + i * 16..32 + i * 16];
        let end = entry[..12].iter().position(|&b| b == 0).unwrap_or(12);
        let id = normalize_product_id(&String::from_utf8_lossy(&entry[..end]));
        if id.is_empty() {
            continue;
        }
        let raw_offset = u32::from_le_bytes(entry[12..16].try_into().unwrap()) as usize;
        let candidates = [
            raw_offset.checked_mul(chunk_size),
            Some(raw_offset),
        ];
        for start in candidates.into_iter().flatten() {
            if start >= bytes.len() || start + 16 > bytes.len() {
                continue;
            }
            let slice_end = start.saturating_add(chunk_size).min(bytes.len());
            let slice = &bytes[start..slice_end];
            if !(slice.starts_with(b"GBIX") || slice.starts_with(b"PVRT")) {
                continue;
            }
            if let Ok(img) = decode_pvr(slice) {
                out.insert(id, img);
                break;
            }
        }
    }
    Ok(out)
}

/// Load a cover image from disk (supports .pvr as well as PNG/JPEG/GIF/BMP/WebP/ICO/PNM).
pub(super) fn load_cover_file(path: &Path) -> Result<RgbaImage, String> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    load_cover_bytes(&bytes, path.extension().and_then(|e| e.to_str()))
        .map_err(|e| format!("{}: {e}", path.display()))
}

pub(super) fn load_cover_bytes(bytes: &[u8], ext: Option<&str>) -> Result<RgbaImage, String> {
    let looks_pvr = bytes.starts_with(b"GBIX")
        || bytes.starts_with(b"PVRT")
        || ext.is_some_and(|e| e.eq_ignore_ascii_case("pvr"));
    if looks_pvr {
        if let Ok(img) = decode_pvr(bytes) {
            return Ok(img);
        }
    }
    image::load_from_memory(bytes)
        .map(|img| img.to_rgba8())
        .map_err(|e| format!("could not decode cover image: {e}"))
}

/// Normalize any image into a crisp opaque 256x256 square cover.
pub(super) fn prepare_cover_256(src: &RgbaImage) -> RgbaImage {
    let (w, h) = src.dimensions();
    if w == 0 || h == 0 {
        return RgbaImage::from_pixel(
            COVER_SIZE,
            COVER_SIZE,
            Rgba([BACKDROP_RGB[0], BACKDROP_RGB[1], BACKDROP_RGB[2], 255]),
        );
    }
    let ratio = w as f32 / h as f32;
    let mut canvas = RgbaImage::from_pixel(
        COVER_SIZE,
        COVER_SIZE,
        Rgba([BACKDROP_RGB[0], BACKDROP_RGB[1], BACKDROP_RGB[2], 255]),
    );
    let (resized, ox, oy) = if w == COVER_SIZE && h == COVER_SIZE {
        (src.clone(), 0u32, 0u32)
    } else if (0.85..=1.18).contains(&ratio) {
        (
            image::imageops::resize(src, COVER_SIZE, COVER_SIZE, FilterType::Lanczos3),
            0u32,
            0u32,
        )
    } else {
        let scale = (COVER_SIZE as f32 / w as f32).min(COVER_SIZE as f32 / h as f32);
        let nw = ((w as f32 * scale).round() as u32).clamp(1, COVER_SIZE);
        let nh = ((h as f32 * scale).round() as u32).clamp(1, COVER_SIZE);
        (
            image::imageops::resize(src, nw, nh, FilterType::Lanczos3),
            (COVER_SIZE - nw) / 2,
            (COVER_SIZE - nh) / 2,
        )
    };
    for y in 0..resized.height() {
        for x in 0..resized.width() {
            let [r, g, b, a] = resized.get_pixel(x, y).0;
            let inv = 255u32 - a as u32;
            let cr = ((r as u32 * a as u32 + BACKDROP_RGB[0] as u32 * inv + 127) / 255) as u8;
            let cg = ((g as u32 * a as u32 + BACKDROP_RGB[1] as u32 * inv + 127) / 255) as u8;
            let cb = ((b as u32 * a as u32 + BACKDROP_RGB[2] as u32 * inv + 127) / 255) as u8;
            canvas.put_pixel(ox + x, oy + y, Rgba([cr, cg, cb, 255]));
        }
    }
    canvas
}

pub(super) fn encode_cover_png(src: &RgbaImage) -> Result<Vec<u8>, String> {
    let cover = prepare_cover_256(src);
    let mut out = Cursor::new(Vec::new());
    cover
        .write_to(&mut out, ImageFormat::Png)
        .map_err(|e| format!("encoding cover PNG: {e}"))?;
    Ok(out.into_inner())
}

pub(super) fn rgba_to_pixel_image(img: &RgbaImage) -> PixelImage {
    PixelImage {
        width: img.width(),
        height: img.height(),
        rgba: img.as_raw().clone(),
    }
}

pub(super) fn make_cover_thumb(img: &RgbaImage, size: u32) -> PixelImage {
    let thumb = image::imageops::resize(img, size, size, FilterType::Triangle);
    rgba_to_pixel_image(&thumb)
}

fn rgb_to_565(r: u8, g: u8, b: u8) -> u16 {
    (((r as u16) >> 3) << 11) | (((g as u16) >> 2) << 5) | ((b as u16) >> 3)
}

fn rgb565_to_rgb(word: u16) -> [u8; 3] {
    let r = ((((word >> 11) & 31) as u32 * 255 + 15) / 31) as u8;
    let g = ((((word >> 5) & 63) as u32 * 255 + 31) / 63) as u8;
    let b = (((word & 31) as u32 * 255 + 15) / 31) as u8;
    [r, g, b]
}

// Perceptual sqrt RGB weights (w^2 = [2, 4, 1]) preserve luma and crisp text edges.
const WR: f32 = 1.4142135;
const WG: f32 = 2.0;
const WB: f32 = 1.0;

#[inline]
fn vec12_dist2_lt(a: &[f32; 12], b: &[f32; 12], limit: f32) -> Option<f32> {
    let d0 = a[0] - b[0];
    let d1 = a[1] - b[1];
    let d2 = a[2] - b[2];
    let d3 = a[3] - b[3];
    let d4 = a[4] - b[4];
    let d5 = a[5] - b[5];
    let s0 = d0 * d0 + d1 * d1 + d2 * d2 + d3 * d3 + d4 * d4 + d5 * d5;
    if s0 >= limit {
        return None;
    }
    let d6 = a[6] - b[6];
    let d7 = a[7] - b[7];
    let d8 = a[8] - b[8];
    let d9 = a[9] - b[9];
    let d10 = a[10] - b[10];
    let d11 = a[11] - b[11];
    let s = s0 + d6 * d6 + d7 * d7 + d8 * d8 + d9 * d9 + d10 * d10 + d11 * d11;
    (s < limit).then_some(s)
}

/// Encode a 256x256 image into DreamPilot's 18,432-byte 2x2 RGB565 VQ format:
/// - 256 codebook entries of 4 row-major RGB565 u16 LE pixels (2,048 bytes)
/// - 128x128 row-major byte indices (16,384 bytes)
///
/// Images with <= 256 distinct 2x2 RGB565 blocks (such as openMenu BOX.DAT VQ PVRs)
/// take an exact lossless fast path with zero re-quantization loss.
pub(super) fn encode_vq_256(src: &RgbaImage) -> Vec<u8> {
    let img = if src.dimensions() == (COVER_SIZE, COVER_SIZE) {
        src.clone()
    } else {
        prepare_cover_256(src)
    };
    let bw = (COVER_SIZE / 2) as usize;
    let bh = (COVER_SIZE / 2) as usize;
    let nblocks = bw * bh;

    // Fast lossless check: if the image has <= 256 distinct 2x2 RGB565 blocks
    // (always true for decoded VQ BOX.DAT covers), emit them verbatim.
    let mut unique_map: HashMap<[u16; 4], u8> = HashMap::with_capacity(257);
    let mut unique_cb: Vec<[u16; 4]> = Vec::with_capacity(256);
    let mut direct_indices: Vec<u8> = Vec::with_capacity(nblocks);
    let mut lossless = true;
    'scan: for by in 0..bh {
        for bx in 0..bw {
            let x = (bx * 2) as u32;
            let y = (by * 2) as u32;
            let p00 = img.get_pixel(x, y).0;
            let p10 = img.get_pixel(x + 1, y).0;
            let p01 = img.get_pixel(x, y + 1).0;
            let p11 = img.get_pixel(x + 1, y + 1).0;
            let key = [
                rgb_to_565(p00[0], p00[1], p00[2]),
                rgb_to_565(p10[0], p10[1], p10[2]),
                rgb_to_565(p01[0], p01[1], p01[2]),
                rgb_to_565(p11[0], p11[1], p11[2]),
            ];
            let idx = if let Some(&existing) = unique_map.get(&key) {
                existing
            } else if unique_cb.len() < 256 {
                let id = unique_cb.len() as u8;
                unique_cb.push(key);
                unique_map.insert(key, id);
                id
            } else {
                lossless = false;
                break 'scan;
            };
            direct_indices.push(idx);
        }
    }
    if lossless {
        let mut out = Vec::with_capacity(COVER_VQ_BYTES);
        let pad = unique_cb.first().copied().unwrap_or([0; 4]);
        for i in 0..256 {
            let entry = unique_cb.get(i).copied().unwrap_or(pad);
            for &word in &entry {
                out.extend_from_slice(&word.to_le_bytes());
            }
        }
        out.extend_from_slice(&direct_indices);
        debug_assert_eq!(out.len(), COVER_VQ_BYTES);
        return out;
    }

    // Perceptually-weighted 12D block vectors for binary-splitting LBG quantization.
    let mut blocks = Vec::with_capacity(nblocks);
    for by in 0..bh {
        for bx in 0..bw {
            let x = (bx * 2) as u32;
            let y = (by * 2) as u32;
            let p00 = img.get_pixel(x, y).0;
            let p10 = img.get_pixel(x + 1, y).0;
            let p01 = img.get_pixel(x, y + 1).0;
            let p11 = img.get_pixel(x + 1, y + 1).0;
            blocks.push([
                p00[0] as f32 * WR,
                p00[1] as f32 * WG,
                p00[2] as f32 * WB,
                p10[0] as f32 * WR,
                p10[1] as f32 * WG,
                p10[2] as f32 * WB,
                p01[0] as f32 * WR,
                p01[1] as f32 * WG,
                p01[2] as f32 * WB,
                p11[0] as f32 * WR,
                p11[1] as f32 * WG,
                p11[2] as f32 * WB,
            ]);
        }
    }

    let mut mean = [0.0f32; 12];
    for b in &blocks {
        for i in 0..12 {
            mean[i] += b[i];
        }
    }
    let inv_n = 1.0 / blocks.len() as f32;
    for m in &mut mean {
        *m *= inv_n;
    }

    let mut centroids: Vec<[f32; 12]> = vec![mean];
    let mut assign = vec![0usize; blocks.len()];
    let mut errs = vec![0.0f32; blocks.len()];

    // Binary-splitting LBG up to 256 codebook entries.
    for _round in 0..8 {
        let old_k = centroids.len();
        let mut var = vec![[0.0f32; 12]; old_k];
        let mut counts = vec![0u32; old_k];
        for (idx, b) in blocks.iter().enumerate() {
            let c = assign[idx];
            counts[c] += 1;
            let cen = &centroids[c];
            for d in 0..12 {
                let diff = b[d] - cen[d];
                var[c][d] += diff * diff;
            }
        }
        let mut next_centroids = Vec::with_capacity(old_k * 2);
        for c in 0..old_k {
            let cen = centroids[c];
            let mut best_dim = 0;
            let mut best_var = -1.0f32;
            for d in 0..12 {
                if var[c][d] > best_var {
                    best_var = var[c][d];
                    best_dim = d;
                }
            }
            let max_val = match best_dim % 3 {
                0 => 255.0 * WR,
                1 => 255.0 * WG,
                _ => 255.0 * WB,
            };
            let step = if counts[c] > 1 {
                (best_var / counts[c] as f32).sqrt().clamp(1.0, 40.0) * 0.5
            } else {
                2.0
            };
            let mut left = cen;
            let mut right = cen;
            left[best_dim] = (left[best_dim] - step).clamp(0.0, max_val);
            right[best_dim] = (right[best_dim] + step).clamp(0.0, max_val);
            next_centroids.push(left);
            next_centroids.push(right);
        }
        centroids = next_centroids;

        let passes = if centroids.len() == 256 { 5 } else { 2 };
        for _ in 0..passes {
            let k = centroids.len();
            let mut sums = vec![[0.0f32; 12]; k];
            let mut cnts = vec![0u32; k];
            for (idx, b) in blocks.iter().enumerate() {
                let mut best_c = 0;
                let mut best_d = f32::INFINITY;
                for (c, cen) in centroids.iter().enumerate() {
                    if let Some(dist) = vec12_dist2_lt(b, cen, best_d) {
                        best_d = dist;
                        best_c = c;
                    }
                }
                assign[idx] = best_c;
                errs[idx] = best_d;
                cnts[best_c] += 1;
                for d in 0..12 {
                    sums[best_c][d] += b[d];
                }
            }
            for c in 0..k {
                if cnts[c] > 0 {
                    let inv = 1.0 / cnts[c] as f32;
                    for d in 0..12 {
                        centroids[c][d] = sums[c][d] * inv;
                    }
                } else {
                    // Re-seed empty cluster at the worst-quantized block so no entry is wasted.
                    if let Some((worst_idx, _)) = errs
                        .iter()
                        .enumerate()
                        .max_by(|a, b| a.1.total_cmp(b.1))
                    {
                        centroids[c] = blocks[worst_idx];
                        errs[worst_idx] = 0.0;
                    }
                }
            }
        }
    }

    // Quantize codebook to exact RGB565 and perform final nearest assignment.
    let mut codebook_565 = [[0u16; 4]; 256];
    let mut codebook_f32 = [[0.0f32; 12]; 256];
    for c in 0..256 {
        let cen = centroids.get(c).copied().unwrap_or(mean);
        for p in 0..4 {
            let r = (cen[p * 3] / WR).round().clamp(0.0, 255.0) as u8;
            let g = (cen[p * 3 + 1] / WG).round().clamp(0.0, 255.0) as u8;
            let b = (cen[p * 3 + 2] / WB).round().clamp(0.0, 255.0) as u8;
            let word = rgb_to_565(r, g, b);
            codebook_565[c][p] = word;
            let q = rgb565_to_rgb(word);
            codebook_f32[c][p * 3] = q[0] as f32 * WR;
            codebook_f32[c][p * 3 + 1] = q[1] as f32 * WG;
            codebook_f32[c][p * 3 + 2] = q[2] as f32 * WB;
        }
    }

    let mut out = Vec::with_capacity(COVER_VQ_BYTES);
    for entry in &codebook_565 {
        for &word in entry {
            out.extend_from_slice(&word.to_le_bytes());
        }
    }
    for b in &blocks {
        let mut best_c = 0u8;
        let mut best_d = f32::INFINITY;
        for (c, cen) in codebook_f32.iter().enumerate() {
            if let Some(dist) = vec12_dist2_lt(b, cen, best_d) {
                best_d = dist;
                best_c = c as u8;
            }
        }
        out.push(best_c);
    }
    debug_assert_eq!(out.len(), COVER_VQ_BYTES);
    out
}

/// Encode multiple covers in parallel across CPU cores and pack into `ARTWORK.BIN`.
pub(super) fn encode_artwork_bin_parallel(items: &[(u32, &RgbaImage)]) -> Vec<u8> {
    if items.len() <= 2 {
        let encoded: Vec<(u32, Vec<u8>)> = items
            .iter()
            .map(|&(idx, img)| (idx, encode_vq_256(img)))
            .collect();
        return build_artwork_bin(&encoded);
    }
    let threads = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(4)
        .min(items.len());
    let chunk_size = items.len().div_ceil(threads);
    let mut encoded: Vec<(u32, Vec<u8>)> = Vec::with_capacity(items.len());
    std::thread::scope(|s| {
        let mut handles = Vec::with_capacity(threads);
        for chunk in items.chunks(chunk_size) {
            handles.push(s.spawn(move || {
                chunk
                    .iter()
                    .map(|&(idx, img)| (idx, encode_vq_256(img)))
                    .collect::<Vec<_>>()
            }));
        }
        for h in handles {
            if let Ok(part) = h.join() {
                encoded.extend(part);
            }
        }
    });
    build_artwork_bin(&encoded)
}

/// Decode a DreamPilot VQ cover (supports both 256x256 DPART002 and legacy 160x160 DPART001).
pub(super) fn decode_vq_cover(bytes: &[u8]) -> Option<PixelImage> {
    let dim = if bytes.len() == COVER_VQ_BYTES {
        COVER_SIZE
    } else if bytes.len() == LEGACY_COVER_VQ_BYTES {
        LEGACY_COVER_SIZE
    } else {
        return None;
    };
    let mut codebook = [[[0u8; 4]; 4]; 256];
    for (i, entry) in codebook.iter_mut().enumerate() {
        for (p, px) in entry.iter_mut().enumerate() {
            let off = i * 8 + p * 2;
            let word = u16::from_le_bytes([bytes[off], bytes[off + 1]]);
            let [r, g, b] = rgb565_to_rgb(word);
            *px = [r, g, b, 255];
        }
    }
    let indices = &bytes[COVER_VQ_CODEBOOK_BYTES..];
    let bw = (dim / 2) as usize;
    let bh = (dim / 2) as usize;
    let w = dim as usize;
    let mut rgba = vec![0u8; w * w * 4];
    for by in 0..bh {
        for bx in 0..bw {
            let block = codebook[indices[by * bw + bx] as usize];
            let x = bx * 2;
            let y = by * 2;
            let o00 = (y * w + x) * 4;
            let o10 = (y * w + x + 1) * 4;
            let o01 = ((y + 1) * w + x) * 4;
            let o11 = ((y + 1) * w + x + 1) * 4;
            rgba[o00..o00 + 4].copy_from_slice(&block[0]);
            rgba[o10..o10 + 4].copy_from_slice(&block[1]);
            rgba[o01..o01 + 4].copy_from_slice(&block[2]);
            rgba[o11..o11 + 4].copy_from_slice(&block[3]);
        }
    }
    Some(PixelImage {
        width: dim,
        height: dim,
        rgba,
    })
}

/// Pack `(game_index, vq_bytes)` entries into DreamPilot's `ARTWORK.BIN` binary format.
pub(super) fn build_artwork_bin(entries: &[(u32, Vec<u8>)]) -> Vec<u8> {
    let mut sorted: Vec<&(u32, Vec<u8>)> = entries
        .iter()
        .filter(|(_, data)| data.len() == COVER_VQ_BYTES)
        .collect();
    sorted.sort_by_key(|(idx, _)| *idx);

    let count = sorted.len() as u32;
    let header_and_index = 16usize + sorted.len() * 8;
    let mut out = Vec::with_capacity(header_and_index + sorted.len() * COVER_VQ_BYTES);
    out.extend_from_slice(ARTWORK_MAGIC);
    out.extend_from_slice(&count.to_le_bytes());
    out.extend_from_slice(&(COVER_VQ_BYTES as u32).to_le_bytes());

    let mut offset = header_and_index as u32;
    for (game_index, _) in &sorted {
        out.extend_from_slice(&game_index.to_le_bytes());
        out.extend_from_slice(&offset.to_le_bytes());
        offset += COVER_VQ_BYTES as u32;
    }
    for (_, data) in &sorted {
        out.extend_from_slice(data);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_pvr_rgb565_rect(w: u16, h: u16, word: u16) -> Vec<u8> {
        let payload_len = (w as usize) * (h as usize) * 2;
        let mut out = Vec::new();
        out.extend_from_slice(b"GBIX");
        out.extend_from_slice(&8u32.to_le_bytes());
        out.extend_from_slice(&[0u8; 8]);
        out.extend_from_slice(b"PVRT");
        out.extend_from_slice(&((8 + payload_len) as u32).to_le_bytes());
        out.push(0x01); // RGB565
        out.push(0x09); // Rectangle
        out.extend_from_slice(&[0u8; 2]); // reserved
        out.extend_from_slice(&w.to_le_bytes());
        out.extend_from_slice(&h.to_le_bytes());
        for _ in 0..(w as usize * h as usize) {
            out.extend_from_slice(&word.to_le_bytes());
        }
        out
    }

    #[test]
    fn decodes_pvr_rect_twiddled_vq_and_real_kos_pvr() {
        let pvr = make_pvr_rgb565_rect(4, 4, rgb_to_565(248, 0, 0));
        let img = decode_pvr(&pvr).unwrap();
        assert_eq!(img.dimensions(), (4, 4));
        assert_eq!(img.get_pixel(2, 2).0, [255, 0, 0, 255]);

        // Synthetic 4x4 VQ PVR with 256 codebook entries.
        let mut vq = Vec::new();
        let cb_bytes = 256 * 8;
        let idx_bytes = 4; // (4/2)*(4/2)
        vq.extend_from_slice(b"PVRT");
        vq.extend_from_slice(&((8 + cb_bytes + idx_bytes) as u32).to_le_bytes());
        vq.push(0x01); // RGB565
        vq.push(0x03); // VQ
        vq.extend_from_slice(&[0u8; 2]); // reserved
        vq.extend_from_slice(&4u16.to_le_bytes());
        vq.extend_from_slice(&4u16.to_le_bytes());
        let mut cb = vec![0u8; cb_bytes];
        // Entry 7: p00=red, p01=green, p10=blue, p11=white (PowerVR twiddle order)
        let entry = [
            rgb_to_565(255, 0, 0),
            rgb_to_565(0, 255, 0),
            rgb_to_565(0, 0, 255),
            rgb_to_565(255, 255, 255),
        ];
        for (i, w) in entry.iter().enumerate() {
            cb[7 * 8 + i * 2..7 * 8 + i * 2 + 2].copy_from_slice(&w.to_le_bytes());
        }
        vq.extend_from_slice(&cb);
        vq.extend_from_slice(&[7, 7, 7, 7]);
        let decoded = decode_pvr(&vq).unwrap();
        assert_eq!(decoded.get_pixel(0, 0).0, [255, 0, 0, 255]);
        assert_eq!(decoded.get_pixel(0, 1).0, [0, 255, 0, 255]);
        assert_eq!(decoded.get_pixel(1, 0).0, [0, 0, 255, 255]);
        assert_eq!(decoded.get_pixel(1, 1).0, [255, 255, 255, 255]);

        // Decode a real PVR texture shipped inside the KOS submodule if present.
        let kos_pvr = Path::new("../kos/examples/dreamcast/gldc/basic/gl/romdisk/glass.pvr");
        if kos_pvr.is_file() {
            let raw = std::fs::read(kos_pvr).unwrap();
            let decoded = decode_pvr(&raw).unwrap();
            assert!(decoded.width() > 0 && decoded.height() > 0);
        }
    }

    #[test]
    fn parses_openmenu_box_dat_and_matches_normalized_serials() {
        let pvr = make_pvr_rgb565_rect(4, 4, rgb_to_565(0, 255, 0));
        let chunk_size = 512usize;
        let mut dat = vec![0u8; chunk_size * 2];
        dat[..4].copy_from_slice(b"DAT\x01");
        dat[4..8].copy_from_slice(&(chunk_size as u32).to_le_bytes());
        dat[8..12].copy_from_slice(&1u32.to_le_bytes());
        dat[16..23].copy_from_slice(b"MK51059");
        dat[28..32].copy_from_slice(&1u32.to_le_bytes()); // chunk 1
        dat[chunk_size..chunk_size + pvr.len()].copy_from_slice(&pvr);

        let parsed = parse_box_dat(&dat).unwrap();
        let key = normalize_product_id("MK-51059");
        assert_eq!(parsed.len(), 1);
        assert_eq!(parsed[&key].get_pixel(1, 1).0, [0, 255, 0, 255]);
    }

    #[test]
    fn encodes_and_decodes_256x256_vq_and_builds_artwork_bin() {
        // Test lossless fast-path (4 quadrant colors -> <= 256 unique 2x2 blocks)
        let mut img = RgbaImage::new(COVER_SIZE, COVER_SIZE);
        for y in 0..COVER_SIZE {
            for x in 0..COVER_SIZE {
                let color = if x < 128 && y < 128 {
                    [240, 40, 40, 255]
                } else if x >= 128 && y < 128 {
                    [40, 220, 40, 255]
                } else if x < 128 && y >= 128 {
                    [40, 80, 240, 255]
                } else {
                    [235, 220, 50, 255]
                };
                img.put_pixel(x, y, Rgba(color));
            }
        }
        let encoded = encode_vq_256(&img);
        assert_eq!(encoded.len(), COVER_VQ_BYTES);
        let decoded = decode_vq_cover(&encoded).unwrap();
        assert_eq!((decoded.width, decoded.height), (COVER_SIZE, COVER_SIZE));
        let px = |x: u32, y: u32| -> [u8; 4] {
            let off = ((y * COVER_SIZE + x) * 4) as usize;
            decoded.rgba[off..off + 4].try_into().unwrap()
        };
        assert!(px(10, 10)[0] > 200 && px(10, 10)[1] < 80);
        assert!(px(200, 10)[1] > 180 && px(200, 10)[0] < 80);
        assert!(px(10, 200)[2] > 200 && px(10, 200)[0] < 80);
        assert!(px(200, 200)[0] > 200 && px(200, 200)[1] > 180);

        // Test general LBG VQ path (> 256 unique 2x2 blocks via smooth gradient)
        let mut grad = RgbaImage::new(COVER_SIZE, COVER_SIZE);
        for y in 0..COVER_SIZE {
            for x in 0..COVER_SIZE {
                grad.put_pixel(x, y, Rgba([x as u8, y as u8, ((x + y) / 2) as u8, 255]));
            }
        }
        let grad_vq = encode_vq_256(&grad);
        assert_eq!(grad_vq.len(), COVER_VQ_BYTES);
        let grad_dec = decode_vq_cover(&grad_vq).unwrap();
        assert_eq!((grad_dec.width, grad_dec.height), (COVER_SIZE, COVER_SIZE));

        // Legacy 160x160 DPART001 payload still decodes cleanly
        let legacy = vec![0u8; LEGACY_COVER_VQ_BYTES];
        let leg_dec = decode_vq_cover(&legacy).unwrap();
        assert_eq!((leg_dec.width, leg_dec.height), (LEGACY_COVER_SIZE, LEGACY_COVER_SIZE));

        let bin = build_artwork_bin(&[(4, encoded.clone()), (1, encoded)]);
        assert_eq!(&bin[..8], ARTWORK_MAGIC);
        assert_eq!(u32::from_le_bytes(bin[8..12].try_into().unwrap()), 2);
        assert_eq!(u32::from_le_bytes(bin[12..16].try_into().unwrap()), COVER_VQ_BYTES as u32);
        // Sorted by game_index: 1 then 4.
        assert_eq!(u32::from_le_bytes(bin[16..20].try_into().unwrap()), 1);
        assert_eq!(u32::from_le_bytes(bin[20..24].try_into().unwrap()), 32);
        assert_eq!(u32::from_le_bytes(bin[24..28].try_into().unwrap()), 4);
        assert_eq!(
            u32::from_le_bytes(bin[28..32].try_into().unwrap()),
            32 + COVER_VQ_BYTES as u32
        );
        assert_eq!(bin.len(), 32 + 2 * COVER_VQ_BYTES);
    }
}
