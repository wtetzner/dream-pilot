use crate::connection::Endpoint;
use crate::vmu_icon::VmuAppearance;
use crate::{files, name_byte, read_reply, send_file, Slot, HEADER_SIZE, MAX_FILE_SIZE, MAX_VMUS};
use image::codecs::gif::{GifEncoder, Repeat};
use image::{Delay, Frame, ImageFormat, RgbImage, RgbaImage};
use std::fs::File;
use std::io::BufRead;
use std::path::Path;

const MAX_VMU_INFO_SIZE: usize = 32 * 1024;
const MAX_RICH_LIST_SIZE: usize = 254 * 512;
const MAX_DETAILS_SIZE: usize = 20 * 1024;
const ICON_PIXELS: usize = 32 * 32;
const ICON_BYTES: usize = 512;
const EYECATCH_W: u32 = 72;
const EYECATCH_H: u32 = 56;
const EYECATCH_PIXELS: usize = (EYECATCH_W * EYECATCH_H) as usize;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum SlotPresence {
    NoController,
    Empty,
    Ready,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct PixelImage {
    pub width: u32,
    pub height: u32,
    /// Packed RGBA8888 pixels (width * height * 4 bytes).
    pub rgba: Vec<u8>,
}

impl PixelImage {
    pub(super) fn from_mono_32x32(bits: &[u8; 128], fg: [u8; 4]) -> Self {
        let mut rgba = vec![0u8; ICON_PIXELS * 4];
        for y in 0..32usize {
            for x in 0..32usize {
                if (bits[y * 4 + (x >> 3)] & (0x80 >> (x & 7))) != 0 {
                    let off = (y * 32 + x) * 4;
                    rgba[off..off + 4].copy_from_slice(&fg);
                }
            }
        }
        Self {
            width: 32,
            height: 32,
            rgba,
        }
    }

    pub(super) fn from_4bpp_32x32(palette: &[u16; 16], pixels: &[u8; ICON_BYTES]) -> Self {
        let mut rgba = vec![0u8; ICON_PIXELS * 4];
        decode_4bpp(&mut rgba, pixels, palette);
        Self {
            width: 32,
            height: 32,
            rgba,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) enum VmuIconArt {
    Mono([u8; 128]),
    Color {
        palette: [u16; 16],
        pixels: [u8; ICON_BYTES],
    },
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct GameIconArt {
    pub frames: Vec<PixelImage>,
    pub anim_speed: u16,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct SlotInfo {
    pub slot: Slot,
    pub presence: SlotPresence,
    pub readable: bool,
    pub capacity_known: bool,
    pub total_blocks: u16,
    pub free_blocks: u16,
    pub appearance: VmuAppearance,
    pub game_name: String,
    pub game_title: String,
    pub vmu_icon: Option<VmuIconArt>,
    pub game_icon: Option<GameIconArt>,
}

impl SlotInfo {
    pub(super) fn empty(slot: Slot) -> Self {
        Self {
            slot,
            presence: SlotPresence::Empty,
            readable: false,
            capacity_known: false,
            total_blocks: 0,
            free_blocks: 0,
            appearance: VmuAppearance {
                use_custom_color: false,
                red: 0,
                green: 0,
                blue: 0,
                alpha: 0,
                icon_shape: 0,
                has_icondata: false,
            },
            game_name: String::new(),
            game_title: String::new(),
            vmu_icon: None,
            game_icon: None,
        }
    }

    pub(super) fn ready_legacy(slot: Slot) -> Self {
        let mut info = Self::empty(slot);
        info.presence = SlotPresence::Ready;
        info.readable = true;
        info
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct RichFile {
    pub raw_name: [u8; 12],
    pub display_name: String,
    pub file_type: u8,
    pub protected: bool,
    pub blocks: u16,
    pub directory_index: u16,
    pub modified: String,
    pub icon: Option<PixelImage>,
}

impl RichFile {
    pub(super) fn is_game(&self) -> bool {
        self.file_type == 0xcc
    }

    pub(super) fn is_data(&self) -> bool {
        self.file_type == 0x33
    }

    pub(super) fn kind_label(&self) -> &'static str {
        match self.file_type {
            0xcc => "GAME",
            0x33 => "DATA",
            _ => "OTHER",
        }
    }

    pub(super) fn name_hex(&self) -> String {
        self.raw_name.iter().map(|b| format!("{b:02x}")).collect()
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct RichCatalog {
    pub total_blocks: Option<u16>,
    pub free_blocks: Option<u16>,
    pub icons_supported: bool,
    pub files: Vec<RichFile>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum DetailsKind {
    None,
    Vms,
    IconData,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct FileDetails {
    pub file: RichFile,
    pub kind: DetailsKind,
    pub header_offset: u16,
    pub has_header: bool,
    pub short_description: String,
    pub long_description: String,
    pub application: String,
    pub icon_count: u16,
    pub icon_anim_speed: u16,
    pub eyecatch_type: u16,
    pub crc: u16,
    pub data_length: u32,
    pub reserved: [u8; 20],
    pub icon_palette: [u16; 16],
    pub artwork_truncated: bool,
    pub icons: Vec<PixelImage>,
    pub eyecatch: Option<PixelImage>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum ManageOp {
    Copy = 0,
    Move = 1,
    Delete = 2,
}

fn argb4444_to_rgba(word: u16) -> [u8; 4] {
    [
        (((word >> 8) & 15) * 17) as u8,
        (((word >> 4) & 15) * 17) as u8,
        ((word & 15) * 17) as u8,
        (((word >> 12) & 15) * 17) as u8,
    ]
}

fn decode_4bpp(out_rgba: &mut [u8], data: &[u8], palette: &[u16; 16]) {
    for (i, &byte) in data.iter().enumerate() {
        let hi = argb4444_to_rgba(palette[(byte >> 4) as usize]);
        let lo = argb4444_to_rgba(palette[(byte & 15) as usize]);
        let off = i * 8;
        if off + 8 <= out_rgba.len() {
            out_rgba[off..off + 4].copy_from_slice(&hi);
            out_rgba[off + 4..off + 8].copy_from_slice(&lo);
        }
    }
}

fn display_ascii(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    let mut text: String = bytes[..end]
        .iter()
        .map(|&b| if (0x20..=0x7e).contains(&b) { char::from(b) } else { ' ' })
        .collect();
    while text.ends_with(' ') {
        text.pop();
    }
    text
}

fn is_legacy_error(error: &str) -> bool {
    error == "Unsupported upload protocol. Update the receiver and uploader together."
        || error == "Upload header incomplete or timed out"
}

fn read_u16_be(bytes: &[u8], pos: &mut usize) -> Result<u16, String> {
    if *pos + 2 > bytes.len() {
        return Err("Dreamcast returned a truncated binary response".into());
    }
    let val = u16::from_be_bytes([bytes[*pos], bytes[*pos + 1]]);
    *pos += 2;
    Ok(val)
}

fn read_u32_be(bytes: &[u8], pos: &mut usize) -> Result<u32, String> {
    if *pos + 4 > bytes.len() {
        return Err("Dreamcast returned a truncated binary response".into());
    }
    let val = u32::from_be_bytes(bytes[*pos..*pos + 4].try_into().unwrap());
    *pos += 4;
    Ok(val)
}

fn read_palette_le(bytes: &[u8], pos: &mut usize) -> Result<[u16; 16], String> {
    if *pos + 32 > bytes.len() {
        return Err("Dreamcast returned a truncated palette".into());
    }
    let mut pal = [0u16; 16];
    for entry in &mut pal {
        *entry = u16::from_le_bytes([bytes[*pos], bytes[*pos + 1]]);
        *pos += 2;
    }
    Ok(pal)
}

fn read_slice<'a>(bytes: &'a [u8], pos: &mut usize, len: usize) -> Result<&'a [u8], String> {
    if *pos + len > bytes.len() {
        return Err("Dreamcast returned a truncated binary response".into());
    }
    let slice = &bytes[*pos..*pos + len];
    *pos += len;
    Ok(slice)
}

fn vmu_info_request(include_icons: bool) -> [u8; HEADER_SIZE] {
    let mut req = [0u8; HEADER_SIZE];
    req[..4].copy_from_slice(b"VMUI");
    req[4] = 0;
    req[5] = u8::from(include_icons);
    req
}

fn bios_icon_request(shape: u8) -> [u8; HEADER_SIZE] {
    let mut req = [0u8; HEADER_SIZE];
    req[..4].copy_from_slice(b"VMUI");
    req[4] = 1;
    req[5] = shape;
    req
}

fn parse_slots_info(payload: &[u8]) -> Result<[SlotInfo; MAX_VMUS], String> {
    let mut pos = 0usize;
    let header = read_slice(payload, &mut pos, 2)?;
    if header[0] != 1 || header[1] as usize != MAX_VMUS {
        return Err("Dreamcast returned an unsupported VMU overview format".into());
    }
    let mut slots = Vec::with_capacity(MAX_VMUS);
    for index in 0..MAX_VMUS {
        let slot = Slot {
            controller: (index / 2) as u8,
            number: (index % 2 + 1) as u8,
        };
        let meta = read_slice(payload, &mut pos, 2)?;
        let presence = match meta[0] {
            0 => SlotPresence::NoController,
            1 => SlotPresence::Empty,
            2 => SlotPresence::Ready,
            _ => return Err("Dreamcast returned an invalid VMU presence state".into()),
        };
        let flags = meta[1];
        let total_blocks = read_u16_be(payload, &mut pos)?;
        let free_blocks = read_u16_be(payload, &mut pos)?;
        let app_bytes = read_slice(payload, &mut pos, 5)?;
        let game_bytes = read_slice(payload, &mut pos, 12)?;
        let title_bytes = read_slice(payload, &mut pos, 16)?;

        let has_mono = (flags & 0x10) != 0;
        let has_color = (flags & 0x20) != 0;
        let has_game = (flags & 0x40) != 0;

        let vmu_icon = if has_color {
            let palette = read_palette_le(payload, &mut pos)?;
            let pixels: [u8; ICON_BYTES] = read_slice(payload, &mut pos, ICON_BYTES)?
                .try_into()
                .unwrap();
            Some(VmuIconArt::Color { palette, pixels })
        } else if has_mono {
            let mono: [u8; 128] = read_slice(payload, &mut pos, 128)?.try_into().unwrap();
            Some(VmuIconArt::Mono(mono))
        } else {
            None
        };

        let game_icon = if has_game {
            let frame_count = read_slice(payload, &mut pos, 1)?[0] as usize;
            if !(1..=3).contains(&frame_count) {
                return Err("Dreamcast returned an invalid game icon frame count".into());
            }
            let anim_speed = read_u16_be(payload, &mut pos)?;
            let palette = read_palette_le(payload, &mut pos)?;
            let mut frames = Vec::with_capacity(frame_count);
            for _ in 0..frame_count {
                let pixels: [u8; ICON_BYTES] = read_slice(payload, &mut pos, ICON_BYTES)?
                    .try_into()
                    .unwrap();
                frames.push(PixelImage::from_4bpp_32x32(&palette, &pixels));
            }
            Some(GameIconArt { frames, anim_speed })
        } else {
            None
        };

        slots.push(SlotInfo {
            slot,
            presence,
            readable: (flags & 0x01) != 0,
            capacity_known: (flags & 0x02) != 0,
            total_blocks,
            free_blocks,
            appearance: VmuAppearance {
                use_custom_color: (flags & 0x04) != 0,
                red: app_bytes[0],
                green: app_bytes[1],
                blue: app_bytes[2],
                alpha: app_bytes[3],
                icon_shape: app_bytes[4],
                has_icondata: (flags & 0x08) != 0,
            },
            game_name: display_ascii(game_bytes),
            game_title: display_ascii(title_bytes),
            vmu_icon,
            game_icon,
        });
    }
    if pos != payload.len() {
        return Err("Dreamcast returned trailing bytes in VMU overview".into());
    }
    slots
        .try_into()
        .map_err(|_| "Dreamcast returned wrong VMU slot count".to_owned())
}

pub(super) fn query_slots_info(
    receiver: &mut Endpoint,
    include_icons: bool,
) -> Result<[SlotInfo; MAX_VMUS], String> {
    let input = files::send_request(receiver.connect()?, &vmu_info_request(include_icons))?;
    match files::read_payload(input, MAX_VMU_INFO_SIZE, false) {
        Ok((payload, _)) => parse_slots_info(&payload),
        Err(error) if is_legacy_error(&error) => Err(
            "The receiver does not support VMU slot overviews. Boot the current DreamPilot receiver."
                .into(),
        ),
        Err(error) => Err(error),
    }
}

pub(super) fn fetch_bios_icon(receiver: &mut Endpoint, shape: u8) -> Result<[u8; 128], String> {
    let input = files::send_request(receiver.connect()?, &bios_icon_request(shape))?;
    let (payload, _) = files::read_payload(input, 128, false).map_err(|error| {
        if is_legacy_error(&error) {
            "The receiver does not support BIOS icon previews. Boot the current DreamPilot receiver."
                .into()
        } else {
            error
        }
    })?;
    payload
        .try_into()
        .map_err(|_| "Dreamcast returned an invalid BIOS icon size".to_owned())
}

fn list2_request(slot: Slot, include_icons: bool) -> [u8; HEADER_SIZE] {
    let mut req = [0u8; HEADER_SIZE];
    req[..4].copy_from_slice(b"VML2");
    req[4] = if include_icons { 2 } else { 1 };
    req[5] = slot.controller;
    req[6] = slot.number;
    req
}

fn parse_rich_list(payload: &[u8]) -> Result<RichCatalog, String> {
    let mut pos = 0usize;
    let ver = read_slice(payload, &mut pos, 1)?[0];
    if ver != 1 && ver != 2 {
        return Err("Dreamcast returned an unsupported VMU directory version".into());
    }
    let total_blocks = read_u16_be(payload, &mut pos)?;
    let free_blocks = read_u16_be(payload, &mut pos)?;
    let count = read_u16_be(payload, &mut pos)? as usize;
    let mut files_out = Vec::with_capacity(count);
    for _ in 0..count {
        let meta = read_slice(payload, &mut pos, 2)?;
        let blocks = read_u16_be(payload, &mut pos)?;
        let directory_index = read_u16_be(payload, &mut pos)?;
        let raw_name: [u8; 12] = read_slice(payload, &mut pos, 12)?.try_into().unwrap();
        let mod_bytes = read_slice(payload, &mut pos, 20)?;
        let icon = if ver == 2 {
            match read_slice(payload, &mut pos, 1)?[0] {
                0 => None,
                1 => {
                    let palette = read_palette_le(payload, &mut pos)?;
                    let pixels: [u8; ICON_BYTES] =
                        read_slice(payload, &mut pos, ICON_BYTES)?.try_into().unwrap();
                    Some(PixelImage::from_4bpp_32x32(&palette, &pixels))
                }
                _ => return Err("Dreamcast returned an invalid VMU file icon flag".into()),
            }
        } else {
            None
        };
        files_out.push(RichFile {
            display_name: files::list_name(&raw_name),
            raw_name,
            file_type: meta[0],
            protected: (meta[1] & 1) != 0,
            blocks,
            directory_index,
            modified: display_ascii(mod_bytes),
            icon,
        });
    }
    if pos != payload.len() {
        return Err("Dreamcast returned trailing bytes in VMU file list".into());
    }
    Ok(RichCatalog {
        total_blocks: Some(total_blocks),
        free_blocks: Some(free_blocks),
        icons_supported: ver == 2,
        files: files_out,
    })
}

fn list_legacy(receiver: &mut Endpoint, slot: Slot) -> Result<RichCatalog, String> {
    let legacy = files::list_entries(receiver.connect()?, slot)?;
    let files_out = legacy
        .into_iter()
        .enumerate()
        .map(|(i, f)| RichFile {
            raw_name: f.name,
            display_name: f.title,
            file_type: if f.kind == "GAME" { 0xcc } else { 0x33 },
            protected: false,
            blocks: f.blocks,
            directory_index: i as u16,
            modified: String::new(),
            icon: None,
        })
        .collect();
    Ok(RichCatalog {
        total_blocks: None,
        free_blocks: None,
        icons_supported: false,
        files: files_out,
    })
}

pub(super) fn list_rich_or_legacy(
    receiver: &mut Endpoint,
    slot: Slot,
) -> Result<RichCatalog, String> {
    let input = files::send_request(receiver.connect()?, &list2_request(slot, false))?;
    match files::read_payload(input, MAX_RICH_LIST_SIZE, false) {
        Ok((payload, _)) => parse_rich_list(&payload),
        Err(error) if is_legacy_error(&error) => list_legacy(receiver, slot),
        Err(error) => Err(error),
    }
}

pub(super) fn list_rich_with_icons(
    receiver: &mut Endpoint,
    slot: Slot,
) -> Result<RichCatalog, String> {
    let input = files::send_request(receiver.connect()?, &list2_request(slot, true))?;
    match files::read_payload(input, MAX_RICH_LIST_SIZE, false) {
        Ok((payload, _)) => parse_rich_list(&payload),
        Err(error) if error == "Invalid or incomplete VMU file list request." => {
            list_rich_or_legacy(receiver, slot)
        }
        Err(error) if is_legacy_error(&error) => list_legacy(receiver, slot),
        Err(error) => Err(error),
    }
}

fn details_request(slot: Slot, name: Option<[u8; 12]>) -> [u8; HEADER_SIZE] {
    let mut req = [0u8; HEADER_SIZE];
    req[..4].copy_from_slice(b"VMUD");
    req[4] = 1;
    req[5] = slot.controller;
    req[6] = slot.number;
    if let Some(raw) = name {
        req[7] = 1;
        req[8..20].copy_from_slice(&raw);
    }
    req
}

fn eyecatch_byte_len(eyecatch_type: u16) -> Option<usize> {
    match eyecatch_type {
        0 => Some(0),
        1 => Some(EYECATCH_PIXELS * 2),
        2 => Some(512 + EYECATCH_PIXELS),
        3 => Some(32 + EYECATCH_PIXELS / 2),
        _ => None,
    }
}

fn decode_eyecatch(eyecatch_type: u16, data: &[u8]) -> Option<PixelImage> {
    let mut rgba = vec![0u8; EYECATCH_PIXELS * 4];
    match eyecatch_type {
        1 => {
            for i in 0..EYECATCH_PIXELS {
                let word = u16::from_le_bytes([data[i * 2], data[i * 2 + 1]]);
                rgba[i * 4..i * 4 + 4].copy_from_slice(&argb4444_to_rgba(word));
            }
        }
        2 => {
            for i in 0..EYECATCH_PIXELS {
                let idx = data[512 + i] as usize;
                let word = u16::from_le_bytes([data[idx * 2], data[idx * 2 + 1]]);
                rgba[i * 4..i * 4 + 4].copy_from_slice(&argb4444_to_rgba(word));
            }
        }
        3 => {
            let mut pal = [0u16; 16];
            for (i, entry) in pal.iter_mut().enumerate() {
                *entry = u16::from_le_bytes([data[i * 2], data[i * 2 + 1]]);
            }
            decode_4bpp(&mut rgba, &data[32..32 + EYECATCH_PIXELS / 2], &pal);
        }
        _ => return None,
    }
    Some(PixelImage {
        width: EYECATCH_W,
        height: EYECATCH_H,
        rgba,
    })
}

fn parse_details(payload: &[u8]) -> Result<FileDetails, String> {
    let mut pos = 0usize;
    let meta = read_slice(payload, &mut pos, 4)?;
    if meta[0] != 1 {
        return Err("Dreamcast returned an unsupported VMU details version".into());
    }
    let kind = match meta[1] {
        0 => DetailsKind::None,
        1 => DetailsKind::Vms,
        2 => DetailsKind::IconData,
        _ => return Err("Dreamcast returned an invalid VMU details kind".into()),
    };
    let blocks = read_u16_be(payload, &mut pos)?;
    let header_offset = read_u16_be(payload, &mut pos)?;
    let raw_name: [u8; 12] = read_slice(payload, &mut pos, 12)?.try_into().unwrap();
    let mod_bytes = read_slice(payload, &mut pos, 20)?;
    let raw_size = read_u32_be(payload, &mut pos)? as usize;
    let raw = read_slice(payload, &mut pos, raw_size)?;
    if pos != payload.len() {
        return Err("Dreamcast returned trailing bytes in VMU details".into());
    }

    let file = RichFile {
        display_name: files::list_name(&raw_name),
        raw_name,
        file_type: meta[2],
        protected: (meta[3] & 1) != 0,
        blocks,
        directory_index: 0,
        modified: display_ascii(mod_bytes),
        icon: None,
    };

    let mut details = FileDetails {
        file,
        kind,
        header_offset,
        has_header: false,
        short_description: String::new(),
        long_description: String::new(),
        application: String::new(),
        icon_count: 0,
        icon_anim_speed: 0,
        eyecatch_type: 0,
        crc: 0,
        data_length: 0,
        reserved: [0u8; 20],
        icon_palette: [0u16; 16],
        artwork_truncated: false,
        icons: Vec::new(),
        eyecatch: None,
    };

    match kind {
        DetailsKind::None => {}
        DetailsKind::IconData => {
            if raw.len() >= 24 {
                let mono_off = u32::from_le_bytes(raw[16..20].try_into().unwrap()) as usize;
                let color_off = u32::from_le_bytes(raw[20..24].try_into().unwrap()) as usize;
                let has_color = color_off >= 24 && color_off + 32 + ICON_BYTES <= raw.len();
                let has_mono = mono_off >= 24 && mono_off + 128 <= raw.len();
                if has_color || has_mono {
                    details.short_description = display_ascii(&raw[..16]);
                    details.long_description = "Custom VMU icon (ICONDATA_VMS)".into();
                    details.application = "Dreamcast BIOS".into();
                    details.icon_count = 1;
                    if has_color {
                        for i in 0..16 {
                            details.icon_palette[i] = u16::from_le_bytes([
                                raw[color_off + i * 2],
                                raw[color_off + i * 2 + 1],
                            ]);
                        }
                        let pixels: [u8; ICON_BYTES] = raw
                            [color_off + 32..color_off + 32 + ICON_BYTES]
                            .try_into()
                            .unwrap();
                        details
                            .icons
                            .push(PixelImage::from_4bpp_32x32(&details.icon_palette, &pixels));
                    } else {
                        let mono: [u8; 128] = raw[mono_off..mono_off + 128].try_into().unwrap();
                        details.icon_palette[1] = 0xffff;
                        details
                            .icons
                            .push(PixelImage::from_mono_32x32(&mono, [232, 238, 245, 255]));
                    }
                }
            }
        }
        DetailsKind::Vms => {
            if raw.len() >= 128 {
                details.has_header = true;
                details.short_description = display_ascii(&raw[0..16]);
                details.long_description = display_ascii(&raw[16..48]);
                details.application = display_ascii(&raw[48..64]);
                details.icon_count = u16::from_le_bytes([raw[64], raw[65]]);
                details.icon_anim_speed = u16::from_le_bytes([raw[66], raw[67]]);
                details.eyecatch_type = u16::from_le_bytes([raw[68], raw[69]]);
                details.crc = u16::from_le_bytes([raw[70], raw[71]]);
                details.data_length = u32::from_le_bytes(raw[72..76].try_into().unwrap());
                details.reserved.copy_from_slice(&raw[76..96]);
                for i in 0..16 {
                    details.icon_palette[i] =
                        u16::from_le_bytes([raw[96 + i * 2], raw[96 + i * 2 + 1]]);
                }
                let icon_end = 128usize.saturating_add(details.icon_count as usize * ICON_BYTES);
                if details.icon_count > 3 || icon_end > raw.len() {
                    details.artwork_truncated = true;
                } else {
                    for f in 0..details.icon_count as usize {
                        let start = 128 + f * ICON_BYTES;
                        let pixels: [u8; ICON_BYTES] =
                            raw[start..start + ICON_BYTES].try_into().unwrap();
                        details
                            .icons
                            .push(PixelImage::from_4bpp_32x32(&details.icon_palette, &pixels));
                    }
                    match eyecatch_byte_len(details.eyecatch_type) {
                        Some(0) => {}
                        Some(eye_len) if icon_end + eye_len <= raw.len() => {
                            details.eyecatch = decode_eyecatch(
                                details.eyecatch_type,
                                &raw[icon_end..icon_end + eye_len],
                            );
                        }
                        _ => {
                            details.artwork_truncated = true;
                        }
                    }
                }
            }
        }
    }

    Ok(details)
}

pub(super) fn read_details(
    receiver: &mut Endpoint,
    slot: Slot,
    name: Option<[u8; 12]>,
) -> Result<FileDetails, String> {
    let input = files::send_request(receiver.connect()?, &details_request(slot, name))?;
    match files::read_payload(input, MAX_DETAILS_SIZE, false) {
        Ok((payload, _)) => parse_details(&payload),
        Err(error) if is_legacy_error(&error) => Err(
            "The receiver does not support VMU file details. Boot the current DreamPilot receiver."
                .into(),
        ),
        Err(error) => Err(error),
    }
}

fn manage_request(
    op: u8,
    src: Slot,
    dst: Option<Slot>,
    names: &[[u8; 12]],
    all_files: bool,
    replace: bool,
) -> Vec<u8> {
    let mut bytes = vec![0u8; HEADER_SIZE + names.len() * 12];
    bytes[..4].copy_from_slice(b"VMUM");
    bytes[4] = op;
    bytes[5] = src.controller;
    bytes[6] = src.number;
    if let Some(dst) = dst {
        bytes[7] = dst.controller;
        bytes[8] = dst.number;
    }
    bytes[9] = u8::from(replace) | (u8::from(all_files) << 1);
    let count = if all_files { 0u16 } else { names.len() as u16 };
    bytes[10..12].copy_from_slice(&count.to_be_bytes());
    if !all_files {
        for (i, name) in names.iter().enumerate() {
            bytes[HEADER_SIZE + i * 12..HEADER_SIZE + (i + 1) * 12].copy_from_slice(name);
        }
    }
    bytes
}

fn read_manage_reply(input: impl BufRead) -> Result<String, String> {
    match read_reply(input) {
        Ok(message) => Ok(message),
        Err(error) if is_legacy_error(&error) => Err(
            "The receiver does not support VMU file management or formatting. Boot the current DreamPilot receiver."
                .into(),
        ),
        Err(error) => Err(error),
    }
}

pub(super) fn manage_same_console(
    receiver: &mut Endpoint,
    src: Slot,
    dst: Option<Slot>,
    op: ManageOp,
    names: &[[u8; 12]],
    all_files: bool,
    replace: bool,
) -> Result<String, String> {
    if !all_files && names.is_empty() {
        return Err("Select at least one file.".into());
    }
    let req = manage_request(op as u8, src, dst, names, all_files, replace);
    let input = files::send_request(receiver.connect()?, &req)?;
    read_manage_reply(input)
}

pub(super) fn format_vmu(receiver: &mut Endpoint, slot: Slot) -> Result<String, String> {
    let req = manage_request(3, slot, None, &[], false, false);
    let input = files::send_request(receiver.connect()?, &req)?;
    read_manage_reply(input)
}

fn upload_name_from_raw(raw: &[u8; 12]) -> Result<String, String> {
    let end = raw.iter().position(|&b| b == 0).unwrap_or(12);
    let mut trimmed = &raw[..end];
    while let Some(&b' ') = trimmed.last() {
        trimmed = &trimmed[..trimmed.len() - 1];
    }
    if trimmed.is_empty() || trimmed == b"." || trimmed == b".." || !trimmed.iter().all(|&b| name_byte(b))
    {
        return Err(format!(
            "cannot transfer {:?} across consoles (filename contains unsupported bytes)",
            files::list_name(raw)
        ));
    }
    Ok(String::from_utf8_lossy(trimmed).into_owned())
}

pub(super) fn transfer_cross_console(
    src_ep: &mut Endpoint,
    src_slot: Slot,
    dst_ep: &mut Endpoint,
    dst_slot: Slot,
    selected: &[RichFile],
    move_files: bool,
    replace: bool,
) -> Result<String, String> {
    if selected.is_empty() {
        return Err("Select at least one file.".into());
    }
    // Validate files and order games first (games must occupy contiguous blocks from block 0).
    let mut games = Vec::new();
    let mut data_files = Vec::new();
    for file in selected {
        if !file.is_game() && !file.is_data() {
            return Err(format!(
                "{}: unsupported VMU file type for cross-console transfer",
                file.display_name
            ));
        }
        upload_name_from_raw(&file.raw_name)?;
        if file.is_game() {
            games.push(file);
        } else {
            data_files.push(file);
        }
    }
    if games.len() > 1 {
        return Err("Only one VMU game can be installed on the destination VMU.".into());
    }

    // Preflight destination: verify reachable, check conflicts and free space when known.
    let dst_catalog = list_rich_or_legacy(dst_ep, dst_slot)?;
    let mut reclaimed = 0u32;
    let mut needed = 0u32;
    for &file in games.iter().chain(data_files.iter()) {
        needed += file.blocks as u32;
        if file.is_game() {
            if let Some(existing) = dst_catalog.files.iter().find(|f| f.is_game()) {
                if !replace {
                    return Err(format!(
                        "{dst_slot} already has a game installed. Enable Replace to overwrite it."
                    ));
                }
                reclaimed += existing.blocks as u32;
            }
        } else {
            let name = upload_name_from_raw(&file.raw_name)?;
            if let Some(existing) = dst_catalog
                .files
                .iter()
                .find(|f| f.is_data() && f.display_name.eq_ignore_ascii_case(&name))
            {
                if !replace {
                    return Err(format!(
                        "{dst_slot} already has {name}. Enable Replace to overwrite it."
                    ));
                }
                reclaimed += existing.blocks as u32;
            }
        }
    }
    if let Some(free) = dst_catalog.free_blocks {
        if needed > free as u32 + reclaimed {
            return Err(format!(
                "Not enough free blocks on {dst_ep} {dst_slot} (need {needed}, available {}).",
                free as u32 + reclaimed
            ));
        }
    }

    let mut completed = 0usize;
    let ordered: Vec<&RichFile> = games.into_iter().chain(data_files).collect();
    for file in &ordered {
        let upload_name = upload_name_from_raw(&file.raw_name)?;
        let (bytes, _) = files::read_bytes(src_ep.connect()?, src_slot, Some(file.raw_name))
            .map_err(|error| {
                if completed > 0 {
                    format!("Stopped after {completed} file(s) reading {}: {error}", file.display_name)
                } else {
                    format!("reading {}: {error}", file.display_name)
                }
            })?;
        if bytes.len() > MAX_FILE_SIZE {
            return Err(format!("{}: file exceeds maximum VMS size", file.display_name));
        }
        send_file(
            dst_ep.connect()?,
            dst_slot,
            &upload_name,
            replace,
            file.is_data(),
            &bytes,
        )
        .map_err(|error| {
            if completed > 0 {
                format!("Stopped after {completed} file(s) writing {}: {error}", file.display_name)
            } else {
                format!("writing {}: {error}", file.display_name)
            }
        })?;
        if move_files {
            manage_same_console(
                src_ep,
                src_slot,
                None,
                ManageOp::Delete,
                &[file.raw_name],
                false,
                false,
            )
            .map_err(|error| {
                format!(
                    "Copied {} to {dst_ep} {dst_slot}, but failed to remove source from {src_slot}: {error}",
                    file.display_name
                )
            })?;
        }
        completed += 1;
    }

    let verb = if move_files { "Moved" } else { "Copied" };
    let noun = if completed == 1 { "file" } else { "files" };
    Ok(format!(
        "{verb} {completed} {noun} from {src_slot} to {dst_ep} {dst_slot}."
    ))
}

pub(super) fn default_art_filename(display_name: &str, suffix: &str, ext: &str) -> String {
    let mut stem: String = display_name
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, '_' | '-' | '.') {
                c
            } else {
                '_'
            }
        })
        .collect();
    while stem.starts_with('.') || stem.starts_with('_') {
        stem.remove(0);
    }
    while stem.ends_with('.') || stem.ends_with('_') {
        stem.pop();
    }
    if stem.is_empty() {
        stem.push_str("vmu");
    }
    format!("{stem}_{suffix}.{ext}")
}

fn to_rgba_image(img: &PixelImage) -> Result<RgbaImage, String> {
    RgbaImage::from_raw(img.width, img.height, img.rgba.clone())
        .ok_or_else(|| "Invalid VMS artwork dimensions.".to_owned())
}

pub(super) fn save_image(
    path: &Path,
    frames: &[PixelImage],
    frame_index: usize,
    anim_speed: u16,
) -> Result<(), String> {
    if frames.is_empty() {
        return Err("No image data available to save.".into());
    }
    let ext = path
        .extension()
        .and_then(|s| s.to_str())
        .map(|s| s.to_ascii_lowercase());

    if ext.as_deref() == Some("gif") && frames.len() > 1 {
        let file = File::create(path)
            .map_err(|error| format!("creating {}: {error}", path.display()))?;
        let mut encoder = GifEncoder::new(file);
        encoder
            .set_repeat(Repeat::Infinite)
            .map_err(|error| format!("configuring GIF animation: {error}"))?;
        let delay_ms = (u32::from(anim_speed.max(1)) * 1000 / 30).max(20);
        let delay = Delay::from_numer_denom_ms(delay_ms, 1);
        let mut encoded_frames = Vec::with_capacity(frames.len());
        for frame in frames {
            let rgba = to_rgba_image(frame)?;
            encoded_frames.push(Frame::from_parts(rgba, 0, 0, delay));
        }
        encoder
            .encode_frames(encoded_frames)
            .map_err(|error| format!("saving animated GIF {}: {error}", path.display()))?;
        return Ok(());
    }

    let img = frames.get(frame_index).unwrap_or(&frames[0]);
    let rgba = to_rgba_image(img)?;
    match ext.as_deref() {
        Some("jpg" | "jpeg") => {
            // JPEG has no alpha channel; composite transparent pixels onto a dark backdrop.
            let mut rgb = RgbImage::new(img.width, img.height);
            for (x, y, px) in rgba.enumerate_pixels() {
                let a = u32::from(px[3]);
                let inv = 255 - a;
                let r = ((u32::from(px[0]) * a + 26 * inv + 127) / 255) as u8;
                let g = ((u32::from(px[1]) * a + 34 * inv + 127) / 255) as u8;
                let b = ((u32::from(px[2]) * a + 48 * inv + 127) / 255) as u8;
                rgb.put_pixel(x, y, image::Rgb([r, g, b]));
            }
            rgb.save_with_format(path, ImageFormat::Jpeg)
                .map_err(|error| format!("saving {}: {error}", path.display()))
        }
        Some("bmp") => rgba
            .save_with_format(path, ImageFormat::Bmp)
            .map_err(|error| format!("saving {}: {error}", path.display())),
        Some("gif") => rgba
            .save_with_format(path, ImageFormat::Gif)
            .map_err(|error| format!("saving {}: {error}", path.display())),
        Some("webp") => rgba
            .save_with_format(path, ImageFormat::WebP)
            .map_err(|error| format!("saving {}: {error}", path.display())),
        _ => rgba
            .save_with_format(path, ImageFormat::Png)
            .map_err(|error| format!("saving {}: {error}", path.display())),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_and_decodes_vmu_info_payload() {
        let req = vmu_info_request(true);
        assert_eq!(req.len(), HEADER_SIZE);
        assert_eq!(&req[..6], &[b'V', b'M', b'U', b'I', 0, 1]);
        assert!(req[6..].iter().all(|&b| b == 0));

        let mut payload = vec![1, 8];
        // Slot 0 (A1): ready, readable, capacity, custom color, mono icon, 1-frame game icon
        payload.push(2); // Ready
        payload.push(0x01 | 0x02 | 0x04 | 0x10 | 0x40);
        payload.extend_from_slice(&200u16.to_be_bytes());
        payload.extend_from_slice(&145u16.to_be_bytes());
        payload.extend_from_slice(&[30, 120, 220, 220, 11]);
        payload.extend_from_slice(b"CHAOADV\0\0\0\0\0");
        payload.extend_from_slice(b"Chao Adventure\0\0");
        let mut mono = [0u8; 128];
        mono[0] = 0x80;
        payload.extend_from_slice(&mono);
        payload.push(1); // 1 frame
        payload.extend_from_slice(&10u16.to_be_bytes());
        let mut pal = [0u16; 16];
        pal[1] = 0xFF00;
        for w in pal {
            payload.extend_from_slice(&w.to_le_bytes());
        }
        let mut gpix = [0u8; ICON_BYTES];
        gpix[0] = 0x10;
        payload.extend_from_slice(&gpix);
        // Slots 1..7: empty
        for _ in 1..8 {
            payload.push(1);
            payload.push(0);
            payload.extend_from_slice(&[0u8; 4 + 5 + 12 + 16]);
        }

        let slots = parse_slots_info(&payload).unwrap();
        assert_eq!(slots[0].presence, SlotPresence::Ready);
        assert!(slots[0].readable && slots[0].capacity_known);
        assert_eq!(slots[0].total_blocks, 200);
        assert_eq!(slots[0].free_blocks, 145);
        assert_eq!(slots[0].appearance.icon_shape, 11);
        assert_eq!(slots[0].game_title, "Chao Adventure");
        assert!(matches!(slots[0].vmu_icon, Some(VmuIconArt::Mono(_))));
        let game_art = slots[0].game_icon.as_ref().unwrap();
        assert_eq!(game_art.frames.len(), 1);
        assert_eq!(&game_art.frames[0].rgba[0..4], &[255, 0, 0, 255]);
        assert_eq!(slots[1].presence, SlotPresence::Empty);
    }

    #[test]
    fn encodes_and_decodes_rich_list_and_details() {
        let mut list = vec![1];
        list.extend_from_slice(&200u16.to_be_bytes());
        list.extend_from_slice(&188u16.to_be_bytes());
        list.extend_from_slice(&1u16.to_be_bytes());
        list.push(0x33);
        list.push(1); // protected
        list.extend_from_slice(&12u16.to_be_bytes());
        list.extend_from_slice(&3u16.to_be_bytes());
        list.extend_from_slice(b"SONICADV_01\0");
        list.extend_from_slice(b"2026-12-23 14:30:00\0");
        let parsed = parse_rich_list(&list).unwrap();
        assert_eq!(parsed.total_blocks, Some(200));
        assert_eq!(parsed.free_blocks, Some(188));
        assert!(!parsed.icons_supported);
        assert_eq!(parsed.files.len(), 1);
        assert!(parsed.files[0].protected);
        assert_eq!(parsed.files[0].display_name, "SONICADV_01");
        assert_eq!(parsed.files[0].modified, "2026-12-23 14:30:00");
        assert!(parsed.files[0].icon.is_none());

        // VML2 v2 request & response with mixed icon-present and icon-absent entries.
        let a1 = Slot { controller: 0, number: 1 };
        let req1 = list2_request(a1, false);
        assert_eq!(&req1[..7], &[b'V', b'M', b'L', b'2', 1, 0, 1]);
        let req2 = list2_request(a1, true);
        assert_eq!(&req2[..7], &[b'V', b'M', b'L', b'2', 2, 0, 1]);

        let mut list2 = vec![2];
        list2.extend_from_slice(&200u16.to_be_bytes());
        list2.extend_from_slice(&180u16.to_be_bytes());
        list2.extend_from_slice(&2u16.to_be_bytes());
        // Entry 0: has icon
        list2.push(0x33);
        list2.push(0);
        list2.extend_from_slice(&4u16.to_be_bytes());
        list2.extend_from_slice(&0u16.to_be_bytes());
        list2.extend_from_slice(b"SONICADV_01\0");
        list2.extend_from_slice(b"2026-12-23 14:30:00\0");
        list2.push(1); // has_icon
        let mut pal = [0u16; 16];
        pal[1] = 0xF123;
        pal[2] = 0xFABC;
        for w in pal {
            list2.extend_from_slice(&w.to_le_bytes());
        }
        let mut pixels = [0u8; ICON_BYTES];
        pixels[0] = 0x12;
        list2.extend_from_slice(&pixels);
        // Entry 1: no icon
        list2.push(0x33);
        list2.push(0);
        list2.extend_from_slice(&1u16.to_be_bytes());
        list2.extend_from_slice(&1u16.to_be_bytes());
        list2.extend_from_slice(b"RAW_FILE\0\0\0\0");
        list2.extend_from_slice(b"Unknown\0\0\0\0\0\0\0\0\0\0\0\0\0");
        list2.push(0); // no icon

        let parsed2 = parse_rich_list(&list2).unwrap();
        assert!(parsed2.icons_supported);
        assert_eq!(parsed2.files.len(), 2);
        let icon0 = parsed2.files[0].icon.as_ref().unwrap();
        assert_eq!((icon0.width, icon0.height), (32, 32));
        assert_eq!(&icon0.rgba[0..4], &[0x11, 0x22, 0x33, 0xff]);
        assert_eq!(&icon0.rgba[4..8], &[0xaa, 0xbb, 0xcc, 0xff]);
        assert!(parsed2.files[1].icon.is_none());

        // Reject invalid has_icon byte, truncated icon, and trailing bytes.
        let mut bad_flag = list2.clone();
        *bad_flag.last_mut().unwrap() = 2;
        assert!(parse_rich_list(&bad_flag).is_err());
        assert!(parse_rich_list(&list2[..list2.len() - 10]).is_err());
        let mut trailing = list2.clone();
        trailing.push(0);
        assert!(parse_rich_list(&trailing).is_err());

        // Build minimal VMS details payload: 128B header + 1 icon + 16-col eyecatch.
        let mut vms = vec![0u8; 128 + ICON_BYTES + 32 + EYECATCH_PIXELS / 2];
        vms[0..16].copy_from_slice(b"SONIC SAVE      ");
        vms[16..48].copy_from_slice(b"Station Square Save             ");
        vms[48..64].copy_from_slice(b"SONIC ADVENTURE ");
        vms[64..66].copy_from_slice(&1u16.to_le_bytes()); // icon_cnt = 1
        vms[66..68].copy_from_slice(&15u16.to_le_bytes()); // anim_speed
        vms[68..70].copy_from_slice(&3u16.to_le_bytes()); // 16-col eyecatch
        vms[70..72].copy_from_slice(&0x1234u16.to_le_bytes());
        vms[72..76].copy_from_slice(&2048u32.to_le_bytes());
        vms[96..98].copy_from_slice(&0xF0F0u16.to_le_bytes()); // green palette[0]
        vms[128 + ICON_BYTES..128 + ICON_BYTES + 2].copy_from_slice(&0xF00Fu16.to_le_bytes()); // blue eyecatch pal[0]

        let mut det = vec![1, 1, 0x33, 0];
        det.extend_from_slice(&12u16.to_be_bytes());
        det.extend_from_slice(&0u16.to_be_bytes());
        det.extend_from_slice(b"SONICADV_01\0");
        det.extend_from_slice(b"2026-12-23 14:30:00\0");
        det.extend_from_slice(&(vms.len() as u32).to_be_bytes());
        det.extend_from_slice(&vms);

        let d = parse_details(&det).unwrap();
        assert!(d.has_header && !d.artwork_truncated);
        assert_eq!(d.short_description, "SONIC SAVE");
        assert_eq!(d.long_description, "Station Square Save");
        assert_eq!(d.application, "SONIC ADVENTURE");
        assert_eq!(d.crc, 0x1234);
        assert_eq!(d.data_length, 2048);
        assert_eq!(d.icons.len(), 1);
        assert_eq!(&d.icons[0].rgba[0..4], &[0, 255, 0, 255]);
        let eye = d.eyecatch.unwrap();
        assert_eq!((eye.width, eye.height), (72, 56));
        assert_eq!(&eye.rgba[0..4], &[0, 0, 255, 255]);
    }

    #[test]
    fn encodes_manage_requests() {
        let a1 = Slot { controller: 0, number: 1 };
        let b2 = Slot { controller: 1, number: 2 };
        let fmt = manage_request(3, a1, None, &[], false, false);
        assert_eq!(fmt.len(), HEADER_SIZE);
        assert_eq!(&fmt[..7], &[b'V', b'M', b'U', b'M', 3, 0, 1]);
        assert!(fmt[7..].iter().all(|&b| b == 0));

        let name = *b"TESTFILE\0\0\0\0";
        let cp = manage_request(0, a1, Some(b2), &[name], false, true);
        assert_eq!(cp.len(), HEADER_SIZE + 12);
        assert_eq!(&cp[..12], &[b'V', b'M', b'U', b'M', 0, 0, 1, 1, 2, 1, 0, 1]);
        assert_eq!(&cp[HEADER_SIZE..], &name);
    }

    #[test]
    fn saves_static_and_animated_vmu_artwork() {
        assert_eq!(default_art_filename("SONICADV_01", "icon", "png"), "SONICADV_01_icon.png");
        assert_eq!(default_art_filename("../bad/name", "eyecatch", "png"), "bad_name_eyecatch.png");
        assert_eq!(default_art_filename("...", "icon", "gif"), "vmu_icon.gif");

        let frame0 = PixelImage {
            width: 2,
            height: 2,
            rgba: vec![
                255, 0, 0, 255, 0, 255, 0, 128,
                0, 0, 255, 255, 0, 0, 0, 0,
            ],
        };
        let frame1 = PixelImage {
            width: 2,
            height: 2,
            rgba: vec![
                0, 0, 255, 255, 255, 255, 0, 255,
                255, 0, 0, 255, 0, 255, 255, 255,
            ],
        };
        let tmp = std::env::temp_dir().join(format!("dream-pilot-art-test-{}", std::process::id()));
        std::fs::create_dir_all(&tmp).unwrap();

        let png_path = tmp.join("icon.png");
        save_image(&png_path, &[frame0.clone()], 0, 10).unwrap();
        let decoded_png = image::open(&png_path).unwrap().to_rgba8();
        assert_eq!(decoded_png.dimensions(), (2, 2));
        assert_eq!(decoded_png.get_pixel(0, 0).0, [255, 0, 0, 255]);
        assert_eq!(decoded_png.get_pixel(1, 0).0, [0, 255, 0, 128]);

        let jpg_path = tmp.join("eyecatch.jpg");
        save_image(&jpg_path, &[frame0.clone()], 0, 10).unwrap();
        let decoded_jpg = image::open(&jpg_path).unwrap().to_rgb8();
        assert_eq!(decoded_jpg.dimensions(), (2, 2));

        let gif_path = tmp.join("anim.gif");
        save_image(&gif_path, &[frame0, frame1], 0, 6).unwrap();
        let decoder = image::codecs::gif::GifDecoder::new(std::io::BufReader::new(
            File::open(&gif_path).unwrap(),
        ))
        .unwrap();
        use image::AnimationDecoder;
        let frames: Vec<_> = decoder.into_frames().collect_frames().unwrap();
        assert_eq!(frames.len(), 2);

        let _ = std::fs::remove_dir_all(&tmp);
    }
}
