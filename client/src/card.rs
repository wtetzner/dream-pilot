use crate::artwork;
use crate::vmu_ops::PixelImage;
use image::RgbaImage;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Component, Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

mod existing_redump;
mod redump;

const MAX_SLOT: u16 = 9999;
const MAX_FILE_BYTES: u64 = u32::MAX as u64;
const MAX_DISC_COVER_BYTES: usize = 4 * 1024 * 1024;
const CATALOG_NAME: &str = "DREAMPILOT.TOML";
const LEGACY_CATALOG_NAME: &str = "VMUBRIDGE.TOML";
const CONFIG_NAME: &str = "GDEMU.INI";
const SUPPORT_DIR: &str = "DREAMPILOT";
const COVERS_DIR: &str = "covers";
const MAX_DISCS_PER_GAME: usize = 16;

#[derive(Debug, Clone)]
pub(super) struct Card {
    pub root: PathBuf,
    pub games: Vec<CardGame>,
    pub last_backup: Option<PathBuf>,
    pub last_converted: usize,
    folders: BTreeMap<u16, PathBuf>,
    original_catalogs: Vec<(PathBuf, String)>,
    original_config: Option<(PathBuf, String)>,
    original_covers_dir: Option<PathBuf>,
}

#[derive(Debug, Clone)]
pub(super) struct CardDisc {
    pub slot: u16,
    pub disc: u8,
    pub label: String,
    source: Source,
}

impl CardDisc {
    pub fn pending_import(&self) -> Option<&Path> {
        match &self.source {
            Source::Import(path) => Some(path.as_path()),
            Source::Existing(_) => None,
        }
    }
}

#[derive(Debug, Clone)]
pub(super) struct CardCover {
    pub rgba: RgbaImage,
    pub preview: PixelImage,
    pub thumb: PixelImage,
}

impl CardCover {
    fn from_rgba(img: &RgbaImage) -> Self {
        let rgba = artwork::prepare_cover_256(img);
        let preview = artwork::rgba_to_pixel_image(&rgba);
        let thumb = artwork::make_cover_thumb(&rgba, 28);
        Self {
            rgba,
            preview,
            thumb,
        }
    }
}

pub(super) const PERIPH_WINCE: u32 = 1 << 0;
pub(super) const PERIPH_VGA: u32 = 1 << 4;
pub(super) const PERIPH_JUMP_PACK: u32 = 1 << 9;
pub(super) const PERIPH_MIC: u32 = 1 << 10;
pub(super) const PERIPH_VMU: u32 = 1 << 11;
pub(super) const PERIPH_GUN: u32 = 1 << 25;
pub(super) const PERIPH_KEYBOARD: u32 = 1 << 26;
pub(super) const PERIPH_MOUSE: u32 = 1 << 27;

pub(super) fn peripheral_names(mask: u32) -> Vec<&'static str> {
    let mut out = Vec::new();
    if (mask & PERIPH_VMU) != 0 {
        out.push("VMU");
    }
    if (mask & PERIPH_JUMP_PACK) != 0 {
        out.push("Jump Pack");
    }
    if (mask & PERIPH_MIC) != 0 {
        out.push("Microphone");
    }
    if (mask & PERIPH_KEYBOARD) != 0 {
        out.push("Keyboard");
    }
    if (mask & PERIPH_MOUSE) != 0 {
        out.push("Mouse");
    }
    if (mask & PERIPH_GUN) != 0 {
        out.push("Light Gun");
    }
    out
}

#[derive(Debug, Clone)]
pub(super) struct CardGame {
    pub title: String,
    pub product_id: Option<String>,
    pub region: Option<String>,
    pub version: Option<String>,
    pub release_date: Option<String>,
    pub maker: Option<String>,
    pub peripherals: Option<u32>,
    pub vga: Option<bool>,
    pub wince: bool,
    pub force_vga: Option<bool>,
    pub fast_boot: Option<bool>,
    pub favorite: bool,
    pub collections: Vec<String>,
    pub discs: Vec<CardDisc>,
    pub cover: Option<CardCover>,
    disc_total_hint: Option<u8>,
}

impl CardGame {
    pub fn first_slot(&self) -> u16 {
        self.discs.first().map_or(0, |d| d.slot)
    }

    pub fn is_multidisc(&self) -> bool {
        self.discs.len() > 1
    }
}

#[derive(Debug, Clone)]
enum Source {
    Existing(PathBuf),
    Import(PathBuf),
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
struct DiscMeta {
    title: Option<String>,
    product_id: Option<String>,
    region: Option<String>,
    version: Option<String>,
    release_date: Option<String>,
    maker: Option<String>,
    peripherals: Option<u32>,
    vga: Option<bool>,
    wince: bool,
    disc_number: Option<u8>,
    disc_total: Option<u8>,
}

#[derive(Debug, Serialize, Deserialize)]
struct Catalog {
    version: u32,
    #[serde(default)]
    games: Vec<CatalogGame>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct CatalogDisc {
    slot: u16,
    disc: u8,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    label: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
struct CatalogGame {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    slot: Option<u16>,
    title: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    product_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    region: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    version: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    release_date: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    maker: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    peripherals: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    vga: Option<bool>,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    wince: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    force_vga: Option<bool>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    fast_boot: Option<bool>,
    #[serde(default)]
    favorite: bool,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    collections: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    cover: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    discs: Vec<CatalogDisc>,
}

impl CatalogGame {
    fn resolved_discs(&self) -> Vec<CatalogDisc> {
        if !self.discs.is_empty() {
            self.discs.clone()
        } else if let Some(slot) = self.slot {
            vec![CatalogDisc {
                slot,
                disc: 1,
                label: String::new(),
            }]
        } else {
            Vec::new()
        }
    }
}

fn error(path: &Path, message: impl std::fmt::Display) -> String {
    format!("{}: {message}", path.display())
}

fn read_directory(path: &Path) -> Result<Vec<fs::DirEntry>, String> {
    fs::read_dir(path)
        .and_then(|entries| entries.collect())
        .map_err(|err| error(path, err))
}

fn matching_path(parent: &Path, name: &str) -> Result<Option<PathBuf>, String> {
    let mut matches = read_directory(parent)?.into_iter().filter(|entry| {
        entry
            .file_name()
            .to_str()
            .is_some_and(|n| n.eq_ignore_ascii_case(name))
    });
    let Some(first) = matches.next() else {
        return Ok(None);
    };
    if matches.next().is_some() {
        return Err(error(parent, format!("multiple files named {name}")));
    }
    Ok(Some(first.path()))
}

fn find_covers_dir(root: &Path) -> Result<Option<PathBuf>, String> {
    let Some(support) = matching_path(root, SUPPORT_DIR)? else {
        return Ok(None);
    };
    if !fs::symlink_metadata(&support)
        .map_err(|err| error(&support, err))?
        .is_dir()
    {
        return Ok(None);
    }
    let Some(covers) = matching_path(&support, COVERS_DIR)? else {
        return Ok(None);
    };
    if !fs::symlink_metadata(&covers)
        .map_err(|err| error(&covers, err))?
        .is_dir()
    {
        return Ok(None);
    }
    Ok(Some(covers))
}

fn regular_file(path: &Path) -> Result<fs::Metadata, String> {
    let metadata = fs::symlink_metadata(path).map_err(|err| error(path, err))?;
    if !metadata.is_file() {
        return Err(error(path, "expected a regular file"));
    }
    Ok(metadata)
}

fn read_optional_text(parent: &Path, name: &str) -> Result<Option<(PathBuf, String)>, String> {
    matching_path(parent, name)?
        .map(|path| {
            if regular_file(&path)?.len() > 4 * 1024 * 1024 {
                return Err(error(&path, "metadata exceeds 4 MiB"));
            }
            let text = fs::read_to_string(&path).map_err(|err| error(&path, err))?;
            Ok((path, text))
        })
        .transpose()
}

// Prefer the DreamPilot catalog if both names exist. Keep both in the
// snapshot so saving can safely move them into the recovery backup.
fn read_catalogs(root: &Path) -> Result<Vec<(PathBuf, String)>, String> {
    let mut catalogs = Vec::new();
    for name in [CATALOG_NAME, LEGACY_CATALOG_NAME] {
        if let Some(catalog) = read_optional_text(root, name)? {
            catalogs.push(catalog);
        }
    }
    Ok(catalogs)
}

fn numbered_folders(root: &Path) -> Result<BTreeMap<u16, PathBuf>, String> {
    let mut folders = BTreeMap::new();
    for entry in read_directory(root)? {
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        if !name.bytes().all(|byte| byte.is_ascii_digit()) {
            continue;
        }
        let slot = name
            .parse::<u16>()
            .ok()
            .filter(|slot| (1..=MAX_SLOT).contains(slot))
            .ok_or_else(|| error(&entry.path(), "invalid GDEMU folder number"))?;
        if format!("{slot:02}") != name {
            return Err(error(&entry.path(), "incorrect GDEMU folder number format"));
        }
        if !entry
            .file_type()
            .map_err(|err| error(&entry.path(), err))?
            .is_dir()
        {
            return Err(error(&entry.path(), "expected a numbered GDEMU directory"));
        }
        folders.insert(slot, entry.path());
    }
    Ok(folders)
}

fn is_safe_filename(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= 64
        && !name.contains('/')
        && !name.contains('\\')
        && !name.contains("..")
        && !name.chars().any(char::is_control)
}

fn validate_entry(game: &CatalogGame) -> Result<(), String> {
    let discs = game.resolved_discs();
    if discs.is_empty() || discs.len() > MAX_DISCS_PER_GAME {
        return Err(format!(
            "game {:?} must have between 1 and {MAX_DISCS_PER_GAME} discs",
            game.title
        ));
    }
    for disc in &discs {
        if !(2..=MAX_SLOT).contains(&disc.slot) {
            return Err(format!("invalid GDEMU slot {}", disc.slot));
        }
        if disc.label.len() > 31 || disc.label.chars().any(char::is_control) {
            return Err(format!(
                "slot {:02} has an invalid disc label",
                disc.slot
            ));
        }
    }
    let first_slot = discs[0].slot;
    if game.title.trim().is_empty()
        || game.title.len() > 127
        || game.title.chars().any(char::is_control)
    {
        return Err(format!(
            "slot {:02} requires a title of 1–127 UTF-8 bytes without control characters",
            first_slot
        ));
    }
    if let Some(pid) = &game.product_id {
        if pid.len() > 15 || pid.chars().any(char::is_control) {
            return Err(format!("slot {:02} has an invalid product_id", first_slot));
        }
    }
    if let Some(region) = &game.region {
        if region.len() > 7 || region.chars().any(char::is_control) {
            return Err(format!("slot {:02} has an invalid region", first_slot));
        }
    }
    if let Some(version) = &game.version {
        if version.len() > 15 || version.chars().any(char::is_control) {
            return Err(format!("slot {:02} has an invalid version", first_slot));
        }
    }
    if let Some(date) = &game.release_date {
        if date.len() > 15 || date.chars().any(char::is_control) {
            return Err(format!("slot {:02} has an invalid release_date", first_slot));
        }
    }
    if let Some(maker) = &game.maker {
        if maker.len() > 31 || maker.chars().any(char::is_control) {
            return Err(format!("slot {:02} has an invalid maker", first_slot));
        }
    }
    if let Some(periph) = &game.peripherals {
        if !periph.is_empty()
            && (periph.len() > 8 || !periph.bytes().all(|b| b.is_ascii_hexdigit()))
        {
            return Err(format!("slot {:02} has an invalid peripherals mask", first_slot));
        }
    }
    if let Some(cover) = &game.cover {
        if !is_safe_filename(cover) {
            return Err(format!("slot {:02} has an invalid cover filename", first_slot));
        }
    }
    for collection in &game.collections {
        if collection.trim().is_empty()
            || collection.len() > 63
            || collection.chars().any(char::is_control)
        {
            return Err(format!(
                "slot {:02} has a collection name exceeding 63 UTF-8 bytes or containing control characters",
                first_slot
            ));
        }
    }
    Ok(())
}

fn parse_catalog(text: &str) -> Result<Vec<CatalogGame>, String> {
    let catalog: Catalog = toml::from_str(text).map_err(|err| format!("Invalid catalog: {err}"))?;
    if !matches!(catalog.version, 1 | 2) {
        return Err(format!("unsupported catalog version {}", catalog.version));
    }
    let mut seen_slots = BTreeSet::new();
    for game in &catalog.games {
        validate_entry(game)?;
        for disc in game.resolved_discs() {
            if !seen_slots.insert(disc.slot) {
                return Err("duplicate slot in the GDEMU catalog".into());
            }
        }
    }
    Ok(catalog.games)
}

fn game_image(folder: &Path) -> Result<PathBuf, String> {
    let mut paths = Vec::new();
    for extension in ["gdi", "cdi", "ccd", "mds", "iso"] {
        if let Some(path) = matching_path(folder, &format!("disc.{extension}"))? {
            regular_file(&path)?;
            paths.push(path);
        }
    }
    match paths.as_slice() {
        [path] => Ok(path.clone()),
        [] => Err(error(folder, "no supported disc image")),
        _ => Err(error(folder, "multiple disc images")),
    }
}

fn extension(path: &Path) -> String {
    path.extension()
        .and_then(|ext| ext.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase()
}

#[derive(Debug, PartialEq, Eq)]
struct Track {
    number: u32,
    lba: u32,
    kind: u32,
    sector_size: u32,
    file: PathBuf,
    offset: u64,
    length: u64,
}

fn next_field<'a>(line: &mut &'a str) -> Option<&'a str> {
    *line = line.trim_start();
    if line.is_empty() {
        return None;
    }
    let end = line.find(char::is_whitespace).unwrap_or(line.len());
    let field = &line[..end];
    *line = &line[end..];
    Some(field)
}

fn track_path(base: &Path, name: &str) -> Result<PathBuf, String> {
    // A descriptor names files relative to itself. Keep paths within its directory.
    let path = Path::new(name);
    if name.contains('\\') || !path.components().all(|p| matches!(p, Component::Normal(_))) {
        return Err(format!("invalid GDI track name {name:?}"));
    }
    let mut result = base.to_owned();
    for component in path.components() {
        let Component::Normal(part) = component else {
            unreachable!()
        };
        let part = part.to_str().ok_or("invalid GDI track name")?;
        result = matching_path(&result, part)?
            .ok_or_else(|| error(base, format!("missing GDI track {name:?}")))?;
        if fs::symlink_metadata(&result)
            .map_err(|err| error(&result, err))?
            .is_symlink()
        {
            return Err(error(&result, "GDI track paths must not contain symlinks"));
        }
    }
    Ok(result)
}

fn parse_gdi(path: &Path) -> Result<Vec<Track>, String> {
    if regular_file(path)?.len() > 1024 * 1024 {
        return Err(error(path, "GDI descriptor exceeds 1 MiB"));
    }
    let text = fs::read_to_string(path).map_err(|err| error(path, err))?;
    let mut lines = text
        .trim_start_matches('\u{feff}')
        .lines()
        .filter(|line| !line.trim().is_empty());
    let count = lines
        .next()
        .and_then(|line| line.trim().parse::<usize>().ok())
        .filter(|n| (1..=99).contains(n))
        .ok_or_else(|| error(path, "invalid GDI track count"))?;
    let base = path
        .parent()
        .ok_or_else(|| error(path, "missing parent directory"))?;
    let mut tracks: Vec<Track> = Vec::with_capacity(count);
    for mut line in lines {
        if tracks.len() == count {
            return Err(error(path, "GDI track count does not match descriptor"));
        }
        let number: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid track number"))?;
        let lba: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid track address"))?;
        let kind: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid track type"))?;
        let sector_size: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid sector size"))?;
        let line = line.trim();
        let (filename, offset) = line
            .rsplit_once(char::is_whitespace)
            .ok_or_else(|| error(path, "missing track filename or offset"))?;
        let filename = filename.trim();
        let filename = filename
            .strip_prefix('"')
            .and_then(|s| s.strip_suffix('"'))
            .unwrap_or(filename);
        let offset: u64 = offset
            .parse()
            .map_err(|err| error(path, format!("invalid track offset: {err}")))?;
        if filename.is_empty()
            || filename.contains('"')
            || number as usize != tracks.len() + 1
            || tracks.last().is_some_and(|previous| previous.lba >= lba)
            || !matches!(kind, 0 | 4)
            || !matches!(sector_size, 2048 | 2336 | 2352 | 2448)
        {
            return Err(error(path, "invalid GDI track layout"));
        }
        let file = track_path(base, filename)?;
        let length = regular_file(&file)?.len();
        if length > MAX_FILE_BYTES
            || offset
                .checked_add(sector_size as u64)
                .is_none_or(|end| end > length)
        {
            return Err(error(&file, "track too large for FAT32 or truncated"));
        }
        tracks.push(Track {
            number,
            lba,
            kind,
            sector_size,
            file,
            offset,
            length,
        });
    }
    if tracks.len() != count {
        return Err(error(path, "GDI track count does not match descriptor"));
    }
    Ok(tracks)
}

fn clean_ip_field(raw: &[u8], max_len: usize) -> Option<String> {
    let text = std::str::from_utf8(raw)
        .ok()?
        .trim_matches(|c: char| c.is_whitespace() || c == '\0');
    if text.is_empty() || text.chars().any(char::is_control) {
        return None;
    }
    let mut out = String::new();
    for ch in text.chars() {
        if out.len() + ch.len_utf8() > max_len {
            break;
        }
        out.push(ch);
    }
    let trimmed = out.trim();
    (!trimmed.is_empty()).then(|| trimmed.to_string())
}

fn parse_device_disc_info(raw: &[u8]) -> (Option<u8>, Option<u8>) {
    let Ok(text) = std::str::from_utf8(raw) else {
        return (None, None);
    };
    let upper = text.to_ascii_uppercase();
    let rest = upper
        .find("GD-ROM")
        .map(|i| &upper[i + 6..])
        .or_else(|| upper.find("CD-ROM").map(|i| &upper[i + 6..]));
    let Some(rest) = rest else {
        return (None, None);
    };
    let rest = rest.trim_start();
    let Some((left, right)) = rest.split_once('/') else {
        return (None, None);
    };
    let disc: u8 = left
        .chars()
        .take_while(|c| c.is_ascii_digit())
        .collect::<String>()
        .parse()
        .ok()
        .filter(|&v| (1..=MAX_DISCS_PER_GAME as u8).contains(&v))
        .unwrap_or(0);
    let total: u8 = right
        .chars()
        .take_while(|c| c.is_ascii_digit())
        .collect::<String>()
        .parse()
        .ok()
        .filter(|&v| (1..=MAX_DISCS_PER_GAME as u8).contains(&v))
        .unwrap_or(0);
    if disc >= 1 && total >= disc {
        (Some(disc), Some(total))
    } else {
        (None, None)
    }
}

fn parse_area_symbols(raw: &[u8]) -> Option<String> {
    let mut out = String::new();
    for &b in raw {
        let ch = (b as char).to_ascii_uppercase();
        if matches!(ch, 'J' | 'U' | 'E') && !out.contains(ch) {
            out.push(ch);
        }
    }
    (!out.is_empty()).then_some(out)
}

fn parse_peripherals_hex(raw: &str) -> Option<u32> {
    let trimmed = raw.trim_matches(|c: char| c.is_whitespace() || c == '\0');
    if trimmed.is_empty() || trimmed.len() > 8 || !trimmed.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    u32::from_str_radix(trimmed, 16).ok()
}

fn format_peripherals_hex(mask: u32) -> String {
    format!("{:07X}", mask & 0x0FFF_FFFF)
}

fn parse_release_date(raw: &[u8]) -> Option<String> {
    let text = clean_ip_field(raw, 15)?;
    let digits: String = text.chars().filter(|c| c.is_ascii_digit()).collect();
    if digits.len() == 8 && text.len() == 8 {
        let year: u16 = digits[0..4].parse().ok()?;
        let month: u8 = digits[4..6].parse().ok()?;
        let day: u8 = digits[6..8].parse().ok()?;
        if (1995..=2099).contains(&year) && (1..=12).contains(&month) && (1..=31).contains(&day) {
            return Some(format!("{year:04}-{month:02}-{day:02}"));
        }
    }
    Some(text)
}

fn ip_meta(bytes: &[u8]) -> Option<DiscMeta> {
    if bytes.len() < 256 || !bytes.starts_with(b"SEGA SEGAKATANA ") {
        return None;
    }
    let (disc_number, disc_total) = parse_device_disc_info(&bytes[0x20..0x30]);
    let region = parse_area_symbols(&bytes[0x30..0x38]);
    let peripherals = std::str::from_utf8(&bytes[0x38..0x40])
        .ok()
        .and_then(parse_peripherals_hex);
    let vga = peripherals.map(|p| (p & PERIPH_VGA) != 0);
    let boot_file = clean_ip_field(&bytes[0x60..0x70], 16);
    let wince = peripherals.is_some_and(|p| (p & PERIPH_WINCE) != 0)
        || boot_file
            .as_deref()
            .is_some_and(|f| f.eq_ignore_ascii_case("0WINCEOS.BIN"));
    let product_id = clean_ip_field(&bytes[0x40..0x4A], 15);
    let version = clean_ip_field(&bytes[0x4A..0x50], 15);
    let release_date = parse_release_date(&bytes[0x50..0x60]);
    let maker = clean_ip_field(&bytes[0x70..0x80], 31)
        .or_else(|| clean_ip_field(&bytes[0x10..0x20], 31));
    let title = clean_ip_field(&bytes[0x80..0x100], 127);
    if title.is_none()
        && product_id.is_none()
        && region.is_none()
        && disc_number.is_none()
        && peripherals.is_none()
    {
        return None;
    }
    Some(DiscMeta {
        title,
        product_id,
        region,
        version,
        release_date,
        maker,
        peripherals,
        vga,
        wince,
        disc_number,
        disc_total,
    })
}

fn gdi_meta(tracks: &[Track]) -> Option<DiscMeta> {
    // The first data track in the high-density area contains IP.BIN.
    let track = tracks
        .iter()
        .find(|t| t.kind == 4 && t.lba >= 45000)
        .or_else(|| tracks.iter().find(|t| t.kind == 4))?;
    let mut file = File::open(&track.file).ok()?;
    file.seek(SeekFrom::Start(track.offset)).ok()?;
    let mut bytes = vec![0; track.sector_size as usize];
    file.read_exact(&mut bytes).ok()?;
    for offset in [0, 8, 16, 24] {
        if let Some(meta) = bytes.get(offset..).and_then(ip_meta) {
            return Some(meta);
        }
    }
    None
}

fn find_cdi_ip(path: &Path) -> Option<(u64, DiscMeta)> {
    // Self-boot CDIs usually put the data session at the start or just after a
    // short audio session. Search a bounded prefix for the IP.BIN signature.
    let mut file = File::open(path).ok()?.take(32 * 1024 * 1024);
    let mut buffer = vec![0; 64 * 1024 + 255];
    let mut prefix = 0usize;
    let mut stream_pos = 0u64;
    loop {
        let count = file.read(&mut buffer[prefix..]).ok()?;
        if count == 0 {
            return None;
        }
        let bytes = &buffer[..prefix + count];
        let base_pos = stream_pos - prefix as u64;
        if let Some((offset, meta)) = bytes.windows(16).enumerate().find_map(|(offset, window)| {
            (window == b"SEGA SEGAKATANA ")
                .then(|| ip_meta(&bytes[offset..]).map(|m| (offset, m)))
                .flatten()
        }) {
            return Some((base_pos + offset as u64, meta));
        }
        stream_pos += count as u64;
        let total = prefix + count;
        prefix = total.min(255);
        buffer.copy_within(total - prefix..total, 0);
    }
}

fn cdi_meta(path: &Path) -> Option<DiscMeta> {
    find_cdi_ip(path).map(|(_, meta)| meta)
}

fn iso_number(bytes: &[u8]) -> Option<u32> {
    let le = u32::from_le_bytes(bytes.get(..4)?.try_into().ok()?);
    let be = u32::from_be_bytes(bytes.get(4..8)?.try_into().ok()?);
    (le == be).then_some(le)
}

fn read_gdi_sector(tracks: &[Track], lba: u32) -> Option<[u8; 2048]> {
    let track = tracks
        .iter()
        .filter(|t| t.kind == 4 && t.lba <= lba)
        .max_by_key(|t| t.lba)?;
    let rel = (lba - track.lba) as u64;
    let ss = track.sector_size as u64;
    let byte_off = track.offset.checked_add(rel.checked_mul(ss)?)?;
    if byte_off.checked_add(ss)? > track.length {
        return None;
    }
    let mut file = File::open(&track.file).ok()?;
    file.seek(SeekFrom::Start(byte_off)).ok()?;
    let mut raw = vec![0u8; track.sector_size as usize];
    file.read_exact(&mut raw).ok()?;
    let user_off = match track.sector_size {
        2048 => 0,
        2336 => 8,
        2352 | 2448 => {
            if raw[15] == 2 {
                24
            } else {
                16
            }
        }
        _ => return None,
    };
    let slice = raw.get(user_off..user_off + 2048)?;
    let mut out = [0u8; 2048];
    out.copy_from_slice(slice);
    Some(out)
}

fn find_iso_file_in_root<F>(
    root_lba: u32,
    root_size: u32,
    target_upper: &str,
    mut read_lba: F,
) -> Option<Vec<u8>>
where
    F: FnMut(u32) -> Option<[u8; 2048]>,
{
    if root_size == 0 || root_size > 2 * 1024 * 1024 {
        return None;
    }
    let dir_sectors = (root_size as usize).div_ceil(2048);
    let mut found: Option<(u32, u32)> = None;
    for s in 0..dir_sectors {
        let sector = read_lba(root_lba.checked_add(s as u32)?)?;
        let mut pos = 0usize;
        while pos < 2048 && sector[pos] != 0 {
            let len = sector[pos] as usize;
            if len < 34 || pos + len > 2048 {
                break;
            }
            let entry = &sector[pos..pos + len];
            if entry[25] & 2 == 0 {
                let nl = entry[32] as usize;
                if let Some(raw_name) = entry.get(33..33 + nl) {
                    let text = String::from_utf8_lossy(raw_name);
                    let base = text
                        .split(';')
                        .next()
                        .unwrap_or(&text)
                        .trim_end_matches('.');
                    if base.eq_ignore_ascii_case(target_upper) {
                        let lba = iso_number(&entry[2..10])?;
                        let size = iso_number(&entry[10..18])?;
                        found = Some((lba, size));
                        break;
                    }
                }
            }
            pos += len;
        }
        if found.is_some() {
            break;
        }
    }
    let (file_lba, file_size) = found?;
    let size = file_size as usize;
    if size == 0 || size > MAX_DISC_COVER_BYTES {
        return None;
    }
    let mut out = Vec::with_capacity(size);
    let mut remaining = size;
    let mut cur = file_lba;
    while remaining > 0 {
        let sector = read_lba(cur)?;
        let take = remaining.min(2048);
        out.extend_from_slice(&sector[..take]);
        remaining -= take;
        cur = cur.checked_add(1)?;
    }
    Some(out)
}

fn extract_gdi_0gdtex(tracks: &[Track]) -> Option<RgbaImage> {
    let hd_track = tracks
        .iter()
        .find(|t| t.kind == 4 && t.lba >= 45000)
        .or_else(|| tracks.iter().find(|t| t.kind == 4))?;
    let pvd = read_gdi_sector(tracks, hd_track.lba.checked_add(16)?)?;
    if !pvd.starts_with(b"\x01CD001\x01") {
        return None;
    }
    let root_lba = iso_number(&pvd[158..166])?;
    let root_size = iso_number(&pvd[166..174])?;
    // Detect whether ISO LBAs match GDI track LBAs directly or carry a +150 FAD offset.
    let bias: i64 = [0i64, -150i64].into_iter().find(|&b| {
        let Ok(adj) = u32::try_from(root_lba as i64 + b) else {
            return false;
        };
        read_gdi_sector(tracks, adj).is_some_and(|d| {
            d[0] >= 34 && d[25] & 2 != 0 && d[32..34] == [1, 0] && iso_number(&d[2..10]) == Some(root_lba)
        })
    })?;
    let bytes = find_iso_file_in_root(root_lba, root_size, "0GDTEX.PVR", |lba| {
        let adj = u32::try_from(lba as i64 + bias).ok()?;
        read_gdi_sector(tracks, adj)
    })?;
    artwork::decode_pvr(&bytes).ok()
}

fn extract_cdi_0gdtex(path: &Path) -> Option<RgbaImage> {
    let (ip_off, _) = find_cdi_ip(path)?;
    let mut file = File::open(path).ok()?;
    let file_len = file.metadata().ok()?.len();

    let mut read_at = |offset: u64| -> Option<[u8; 2048]> {
        if offset.checked_add(2048)? > file_len {
            return None;
        }
        file.seek(SeekFrom::Start(offset)).ok()?;
        let mut buf = [0u8; 2048];
        file.read_exact(&mut buf).ok()?;
        Some(buf)
    };

    let (sector_size, pvd) = [2336u64, 2352, 2048].into_iter().find_map(|ss| {
        let sec = read_at(ip_off.checked_add(16 * ss)?)?;
        sec.starts_with(b"\x01CD001\x01").then_some((ss, sec))
    })?;
    let root_lba = iso_number(&pvd[158..166])?;
    let root_size = iso_number(&pvd[166..174])?;
    let root_block = (17u32..512).find(|&blk| {
        read_at(ip_off + blk as u64 * sector_size).is_some_and(|d| {
            d[0] >= 34
                && d[25] & 2 != 0
                && d[32..34] == [1, 0]
                && iso_number(&d[2..10]) == Some(root_lba)
        })
    })?;
    let session_lba = root_lba.checked_sub(root_block)?;
    let bytes = find_iso_file_in_root(root_lba, root_size, "0GDTEX.PVR", |lba| {
        let rel = lba.checked_sub(session_lba)? as u64;
        read_at(ip_off.checked_add(rel.checked_mul(sector_size)?)?)
    })?;
    artwork::decode_pvr(&bytes).ok()
}

pub(super) fn extract_disc_cover(path: &Path) -> Option<RgbaImage> {
    match extension(path).as_str() {
        "gdi" => parse_gdi(path).ok().and_then(|tracks| extract_gdi_0gdtex(&tracks)),
        "cdi" => extract_cdi_0gdtex(path),
        _ => None,
    }
}

fn safe_title(text: &str, fallback: &str) -> String {
    let mut title = String::new();
    for c in text.trim().chars().filter(|c| !c.is_control()) {
        if title.len() + c.len_utf8() > 127 {
            break;
        }
        title.push(c);
    }
    if title.trim().is_empty() {
        fallback.into()
    } else {
        title
    }
}

/// Strip a trailing disc suffix such as "(Disc 1)", "(Disc 2 of 4)", "[CD 2]", "- Disc 3", or "Disc 2".
fn strip_disc_suffix(title: &str) -> (String, Option<u8>) {
    let trimmed = title.trim();
    // Try parenthesized or bracketed suffixes at the end: "... (Disc 2)" or "... [Disc 2 of 4]"
    for (open, close) in [('(', ')'), ('[', ']')] {
        if let Some(without_close) = trimmed.strip_suffix(close) {
            if let Some(pos) = without_close.rfind(open) {
                let inner = without_close[pos + 1..].trim();
                if let Some(num) = parse_disc_label_number(inner) {
                    let base = without_close[..pos].trim_end_matches(|c: char| {
                        c.is_whitespace() || c == '-' || c == ':'
                    });
                    if !base.is_empty() {
                        return (base.to_string(), Some(num));
                    }
                }
            }
        }
    }
    // Try bare suffix: "... - Disc 2" or "... Disc 2"
    let lower = trimmed.to_ascii_lowercase();
    for kw in ["disc ", "disk ", "cd "] {
        if let Some(pos) = lower.rfind(kw) {
            let after = trimmed[pos..].trim();
            if let Some(num) = parse_disc_label_number(after) {
                let before = trimmed[..pos].trim_end_matches(|c: char| {
                    c.is_whitespace() || c == '-' || c == ':'
                });
                if !before.is_empty() {
                    return (before.to_string(), Some(num));
                }
            }
        }
    }
    (trimmed.to_string(), None)
}

fn parse_disc_label_number(text: &str) -> Option<u8> {
    let lower = text.trim().to_ascii_lowercase();
    let rest = lower
        .strip_prefix("disc")
        .or_else(|| lower.strip_prefix("disk"))
        .or_else(|| lower.strip_prefix("cd"))?
        .trim_start_matches(|c: char| c.is_whitespace() || c == '#' || c == '.');
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    if digits.is_empty() {
        return None;
    }
    let after = rest[digits.len()..].trim();
    // Allow "", "of N", "/N"
    let ok_tail = after.is_empty()
        || after
            .strip_prefix("of ")
            .or_else(|| after.strip_prefix('/'))
            .is_some_and(|t| {
                let t = t.trim();
                !t.is_empty() && t.chars().all(|c| c.is_ascii_digit())
            });
    if !ok_tail {
        return None;
    }
    digits
        .parse::<u8>()
        .ok()
        .filter(|&v| (1..=MAX_DISCS_PER_GAME as u8).contains(&v))
}

fn is_generic_product_id(norm: &str) -> bool {
    norm.len() < 4
        || norm.bytes().all(|b| b == b'0')
        || matches!(norm, "T0000" | "MK00000" | "HDR0000" | "T00000")
        || norm.starts_with("IND")
}

struct InspectedImport {
    title: String,
    meta: DiscMeta,
    cover: Option<RgbaImage>,
}

fn inspect_import(path: &Path) -> Result<InspectedImport, String> {
    let bytes = regular_file(path)?.len();
    if bytes == 0 || bytes > MAX_FILE_BYTES {
        return Err(error(path, "empty image or file too large for FAT32"));
    }
    let (meta, cover) = match extension(path).as_str() {
        "gdi" => {
            let tracks = parse_gdi(path)?;
            redump::detect(&tracks)?;
            let meta = gdi_meta(&tracks).unwrap_or_default();
            let cover = extract_gdi_0gdtex(&tracks);
            (meta, cover)
        }
        "cdi" => {
            let meta = cdi_meta(path).unwrap_or_default();
            let cover = extract_cdi_0gdtex(path);
            (meta, cover)
        }
        _ => return Err(error(path, "select an extracted GDI or CDI image")),
    };
    let fallback = path
        .file_stem()
        .and_then(|p| p.to_str())
        .unwrap_or("Untitled game");
    let fallback = safe_title(fallback, "Untitled game");
    let title = safe_title(meta.title.as_deref().unwrap_or(&fallback), &fallback);
    Ok(InspectedImport { title, meta, cover })
}

fn existing_disc_info(folder: &Path, image: &Path, slot: u16) -> (String, DiscMeta) {
    let fallback = format!("Game {slot:02}");
    let name_txt = matching_path(folder, "name.txt")
        .ok()
        .flatten()
        .and_then(|path| {
            let mut bytes = Vec::new();
            File::open(path)
                .ok()?
                .take(4096)
                .read_to_end(&mut bytes)
                .ok()?;
            Some(bytes)
        })
        .map(|bytes| String::from_utf8_lossy(&bytes).into_owned())
        .filter(|text| !text.trim().is_empty());
    let meta = match extension(image).as_str() {
        "gdi" => parse_gdi(image).ok().and_then(|tracks| gdi_meta(&tracks)),
        "cdi" => cdi_meta(image),
        _ => None,
    }
    .unwrap_or_default();
    let title = safe_title(
        name_txt.as_deref().or(meta.title.as_deref()).unwrap_or(&fallback),
        &fallback,
    );
    (title, meta)
}

fn disc_image_path(source: &Source) -> Option<PathBuf> {
    match source {
        Source::Import(path) => Some(path.clone()),
        Source::Existing(folder) => game_image(folder).ok(),
    }
}

fn default_disc_label(disc: u8) -> String {
    format!("Disc {}", disc.max(1))
}

fn normalize_disc_numbers(discs: &mut [CardDisc]) {
    for (idx, d) in discs.iter_mut().enumerate() {
        let next_num = (idx + 1).min(u8::MAX as usize) as u8;
        let was_default = d.label.trim().is_empty()
            || d.label.eq_ignore_ascii_case(&default_disc_label(d.disc));
        d.disc = next_num;
        if was_default {
            d.label = default_disc_label(next_num);
        }
    }
}

fn make_cover_filename(index: usize, product_id: Option<&str>) -> String {
    let slug = product_id
        .map(artwork::normalize_product_id)
        .filter(|s| !s.is_empty());
    match slug {
        Some(id) => format!("{:03}_{}.png", index + 1, &id[..id.len().min(16)]),
        None => format!("{:03}.png", index + 1),
    }
}

fn load_saved_cover(covers_dir: Option<&Path>, filename: &str) -> Option<CardCover> {
    if !is_safe_filename(filename) {
        return None;
    }
    let dir = covers_dir?;
    let path = matching_path(dir, filename).ok().flatten()?;
    let img = artwork::load_cover_file(&path).ok()?;
    Some(CardCover::from_rgba(&img))
}

impl Card {
    pub fn scan(root: &Path) -> Result<Self, String> {
        let root = root.canonicalize().map_err(|err| error(root, err))?;
        existing_redump::recover(&root)?;
        let folders = numbered_folders(&root)?;
        let original_catalogs = read_catalogs(&root)?;
        let original_config = read_optional_text(&root, CONFIG_NAME)?;
        let original_covers_dir = find_covers_dir(&root)?;
        let catalog_entries = if let Some((path, text)) = original_catalogs.first() {
            parse_catalog(text).map_err(|err| error(path, err))?
        } else {
            Vec::new()
        };

        // Validate every existing numbered folder (slot >= 2) has a valid disc image.
        let mut slot_images: BTreeMap<u16, PathBuf> = BTreeMap::new();
        for (&slot, folder) in &folders {
            if slot == 1 {
                continue;
            }
            slot_images.insert(slot, game_image(folder)?);
        }

        let mut claimed = BTreeSet::new();
        let mut games = Vec::new();

        for entry in catalog_entries {
            let mut discs = Vec::new();
            let mut detected_meta: Option<DiscMeta> = None;
            for cd in entry.resolved_discs() {
                let Some(folder) = folders.get(&cd.slot) else {
                    continue;
                };
                if !claimed.insert(cd.slot) {
                    continue;
                }
                let image = &slot_images[&cd.slot];
                let (_, meta) = existing_disc_info(folder, image, cd.slot);
                let disc_num = if cd.disc >= 1 {
                    cd.disc
                } else {
                    meta.disc_number.unwrap_or((discs.len() + 1) as u8)
                };
                let label = if cd.label.trim().is_empty() {
                    default_disc_label(disc_num)
                } else {
                    cd.label.trim().to_string()
                };
                if detected_meta.is_none()
                    && (meta.product_id.is_some()
                        || meta.region.is_some()
                        || meta.peripherals.is_some()
                        || meta.release_date.is_some()
                        || meta.disc_total.is_some())
                {
                    detected_meta = Some(meta);
                }
                discs.push(CardDisc {
                    slot: cd.slot,
                    disc: disc_num,
                    label,
                    source: Source::Existing(folder.clone()),
                });
            }
            if discs.is_empty() {
                continue;
            }
            let cover = entry
                .cover
                .as_deref()
                .and_then(|name| load_saved_cover(original_covers_dir.as_deref(), name));
            let product_id = entry
                .product_id
                .or_else(|| detected_meta.as_ref().and_then(|m| m.product_id.clone()));
            let region = entry
                .region
                .or_else(|| detected_meta.as_ref().and_then(|m| m.region.clone()));
            let version = entry
                .version
                .or_else(|| detected_meta.as_ref().and_then(|m| m.version.clone()));
            let release_date = entry
                .release_date
                .or_else(|| detected_meta.as_ref().and_then(|m| m.release_date.clone()));
            let maker = entry
                .maker
                .or_else(|| detected_meta.as_ref().and_then(|m| m.maker.clone()));
            let peripherals = entry
                .peripherals
                .as_deref()
                .and_then(parse_peripherals_hex)
                .or_else(|| detected_meta.as_ref().and_then(|m| m.peripherals));
            let vga = entry
                .vga
                .or_else(|| peripherals.map(|p| (p & PERIPH_VGA) != 0))
                .or_else(|| detected_meta.as_ref().and_then(|m| m.vga));
            let wince = entry.wince
                || peripherals.is_some_and(|p| (p & PERIPH_WINCE) != 0)
                || detected_meta.as_ref().is_some_and(|m| m.wince);
            let disc_total_hint = detected_meta.as_ref().and_then(|m| m.disc_total);
            games.push(CardGame {
                title: entry.title,
                product_id,
                region,
                version,
                release_date,
                maker,
                peripherals,
                vga,
                wince,
                force_vga: entry.force_vga,
                fast_boot: entry.fast_boot,
                favorite: entry.favorite,
                collections: entry.collections,
                discs,
                cover,
                disc_total_hint,
            });
        }

        // Append any numbered folders on the card that were not listed in the catalog.
        for (&slot, folder) in &folders {
            if slot == 1 || claimed.contains(&slot) {
                continue;
            }
            let image = &slot_images[&slot];
            let (title, meta) = existing_disc_info(folder, image, slot);
            let disc_num = meta.disc_number.unwrap_or(1);
            games.push(CardGame {
                title,
                product_id: meta.product_id,
                region: meta.region,
                version: meta.version,
                release_date: meta.release_date,
                maker: meta.maker,
                peripherals: meta.peripherals,
                vga: meta.vga,
                wince: meta.wince,
                force_vga: None,
                fast_boot: None,
                favorite: false,
                collections: Vec::new(),
                discs: vec![CardDisc {
                    slot,
                    disc: disc_num,
                    label: default_disc_label(disc_num),
                    source: Source::Existing(folder.clone()),
                }],
                cover: None,
                disc_total_hint: meta.disc_total,
            });
        }

        games.sort_by_key(|g| g.first_slot());

        Ok(Self {
            root,
            games,
            last_backup: None,
            last_converted: 0,
            folders,
            original_catalogs,
            original_config,
            original_covers_dir,
        })
    }

    pub fn total_slots(&self) -> usize {
        self.games.iter().map(|g| g.discs.len()).sum()
    }

    pub fn slot_range(&self, index: usize) -> (u16, u16) {
        let mut start = 2u16;
        for (i, g) in self.games.iter().enumerate() {
            let count = g.discs.len().max(1) as u16;
            if i == index {
                return (start, start + count - 1);
            }
            start = start.saturating_add(count);
        }
        (start, start)
    }

    pub fn import(&mut self, paths: &[PathBuf]) -> Result<(), String> {
        if self.total_slots() + paths.len() > MAX_SLOT as usize - 1 {
            return Err("GDEMU supports up to 9998 disc slots plus the menu".into());
        }
        let mut inspected = Vec::with_capacity(paths.len());
        for path in paths {
            let path = path.canonicalize().map_err(|err| error(path, err))?;
            inspected.push((path.clone(), inspect_import(&path)?));
        }

        // Group newly imported multi-disc images together (or into an existing multi-disc game).
        let mut next_slot = (self.total_slots() + 2) as u16;
        let mut added_indices: Vec<usize> = Vec::new();

        for (path, info) in inspected {
            let (stripped_title, suffix_disc) = strip_disc_suffix(&info.title);
            let disc_num = info.meta.disc_number.or(suffix_disc).unwrap_or(1);
            let disc_total = info.meta.disc_total;
            let norm_pid = info
                .meta
                .product_id
                .as_deref()
                .map(artwork::normalize_product_id)
                .filter(|s| !is_generic_product_id(s));
            let base_key = artwork::normalize_title_key(&stripped_title);
            let cover = info.cover.as_ref().map(CardCover::from_rgba);

            let new_disc = CardDisc {
                slot: next_slot,
                disc: disc_num,
                label: default_disc_label(disc_num),
                source: Source::Import(path),
            };
            next_slot += 1;

            // Check if this belongs to an already-added import group (or existing multi-disc set).
            let target_idx = self.games.iter().enumerate().find_map(|(idx, g)| {
                if g.discs.len() >= MAX_DISCS_PER_GAME {
                    return None;
                }
                let has_disc = g.discs.iter().any(|d| d.disc == disc_num);
                if has_disc {
                    return None;
                }
                if let Some(pid) = &norm_pid {
                    let g_pid = g
                        .product_id
                        .as_deref()
                        .map(artwork::normalize_product_id)
                        .filter(|s| !is_generic_product_id(s));
                    if g_pid.as_deref() == Some(pid.as_str()) {
                        let is_multi = disc_total.is_some_and(|t| t > 1)
                            || g.disc_total_hint.is_some_and(|t| t > 1)
                            || suffix_disc.is_some()
                            || info.meta.disc_number.is_some_and(|n| n > 1)
                            || added_indices.contains(&idx);
                        if is_multi {
                            return Some(idx);
                        }
                    }
                }
                // Also match newly imported discs in the same batch by "(Disc N)" base title.
                if added_indices.contains(&idx) && suffix_disc.is_some() && !base_key.is_empty() {
                    let (g_base, g_suffix) = strip_disc_suffix(&g.title);
                    if (g_suffix.is_some() || g.discs.len() > 1)
                        && artwork::normalize_title_key(&g_base) == base_key
                    {
                        return Some(idx);
                    }
                }
                None
            });

            if let Some(idx) = target_idx {
                let g = &mut self.games[idx];
                let (clean_g, _) = strip_disc_suffix(&g.title);
                if !clean_g.is_empty() {
                    g.title = clean_g;
                }
                g.discs.push(new_disc);
                g.discs.sort_by_key(|d| d.disc);
                if g.cover.is_none() {
                    g.cover = cover;
                }
                if g.product_id.is_none() {
                    g.product_id = info.meta.product_id;
                }
                if g.region.is_none() {
                    g.region = info.meta.region;
                }
                if g.version.is_none() {
                    g.version = info.meta.version;
                }
                if g.release_date.is_none() {
                    g.release_date = info.meta.release_date;
                }
                if g.maker.is_none() {
                    g.maker = info.meta.maker;
                }
                if g.peripherals.is_none() {
                    g.peripherals = info.meta.peripherals;
                }
                if g.vga.is_none() {
                    g.vga = info.meta.vga;
                }
                g.wince |= info.meta.wince;
                if g.disc_total_hint.is_none() {
                    g.disc_total_hint = disc_total;
                }
            } else {
                let title = if disc_total.is_some_and(|t| t > 1) && suffix_disc.is_some() {
                    stripped_title
                } else {
                    info.title
                };
                self.games.push(CardGame {
                    title,
                    product_id: info.meta.product_id,
                    region: info.meta.region,
                    version: info.meta.version,
                    release_date: info.meta.release_date,
                    maker: info.meta.maker,
                    peripherals: info.meta.peripherals,
                    vga: info.meta.vga,
                    wince: info.meta.wince,
                    force_vga: None,
                    fast_boot: None,
                    favorite: false,
                    collections: Vec::new(),
                    discs: vec![new_disc],
                    cover,
                    disc_total_hint: disc_total,
                });
                added_indices.push(self.games.len() - 1);
            }
        }
        Ok(())
    }

    /// Explicitly group separate multi-disc entries currently on the card.
    /// Returns the number of multi-disc games formed or expanded.
    pub fn auto_group_multidisc(&mut self) -> usize {
        let mut by_pid: BTreeMap<String, Vec<usize>> = BTreeMap::new();
        let mut by_title: BTreeMap<String, Vec<usize>> = BTreeMap::new();

        for (idx, game) in self.games.iter().enumerate() {
            if let Some(pid) = game
                .product_id
                .as_deref()
                .map(artwork::normalize_product_id)
                .filter(|s| !is_generic_product_id(s))
            {
                by_pid.entry(pid).or_default().push(idx);
            }
            let (base, suffix_num) = strip_disc_suffix(&game.title);
            if suffix_num.is_some() || game.discs.len() > 1 {
                let key = artwork::normalize_title_key(&base);
                if !key.is_empty() {
                    by_title.entry(key).or_default().push(idx);
                }
            }
        }

        // Decide groups to merge (disjoint index sets, keeping earliest index as leader).
        let mut consumed = BTreeSet::new();
        let mut merge_groups: Vec<Vec<usize>> = Vec::new();

        for indices in by_pid.values() {
            if indices.len() < 2 {
                continue;
            }
            // Verify this looks like a real multi-disc set, not duplicate copies of disc 1/1.
            let mut disc_nums = BTreeSet::new();
            let mut has_multi_hint = false;
            let mut has_collision = false;
            for &i in indices {
                let g = &self.games[i];
                if g.disc_total_hint.is_some_and(|t| t > 1) || g.discs.len() > 1 {
                    has_multi_hint = true;
                }
                let (_, suffix) = strip_disc_suffix(&g.title);
                if suffix.is_some() {
                    has_multi_hint = true;
                }
                for d in &g.discs {
                    let num = suffix.filter(|_| g.discs.len() == 1).unwrap_or(d.disc);
                    if !disc_nums.insert(num) {
                        has_collision = true;
                    }
                }
            }
            let total_discs: usize = indices.iter().map(|&i| self.games[i].discs.len()).sum();
            if has_multi_hint && !has_collision && total_discs <= MAX_DISCS_PER_GAME {
                for &i in indices {
                    consumed.insert(i);
                }
                merge_groups.push(indices.clone());
            }
        }

        for indices in by_title.values() {
            let unconsumed: Vec<usize> = indices
                .iter()
                .copied()
                .filter(|i| !consumed.contains(i))
                .collect();
            if unconsumed.len() < 2 {
                continue;
            }
            let mut disc_nums = BTreeSet::new();
            let mut valid = true;
            for &i in &unconsumed {
                let g = &self.games[i];
                let (_, suffix) = strip_disc_suffix(&g.title);
                if g.discs.len() == 1 {
                    let Some(num) = suffix else {
                        valid = false;
                        break;
                    };
                    if !disc_nums.insert(num) {
                        valid = false;
                        break;
                    }
                } else {
                    for d in &g.discs {
                        if !disc_nums.insert(d.disc) {
                            valid = false;
                            break;
                        }
                    }
                }
            }
            let total_discs: usize = unconsumed.iter().map(|&i| self.games[i].discs.len()).sum();
            if valid && total_discs <= MAX_DISCS_PER_GAME {
                for &i in &unconsumed {
                    consumed.insert(i);
                }
                merge_groups.push(unconsumed);
            }
        }

        if merge_groups.is_empty() {
            return 0;
        }

        let mut leader_map: BTreeMap<usize, Vec<usize>> = BTreeMap::new();
        let mut to_skip = BTreeSet::new();
        for mut group in merge_groups {
            group.sort_unstable();
            let leader = group[0];
            for &idx in &group[1..] {
                to_skip.insert(idx);
            }
            leader_map.insert(leader, group);
        }

        let groups_merged = leader_map.len();
        let old_games = std::mem::take(&mut self.games);
        let mut slots: Vec<Option<CardGame>> = old_games.into_iter().map(Some).collect();

        for idx in 0..slots.len() {
            if to_skip.contains(&idx) {
                continue;
            }
            if let Some(group) = leader_map.get(&idx) {
                let mut combined = slots[idx].take().unwrap();
                let (clean_title, first_suffix) = strip_disc_suffix(&combined.title);
                if !clean_title.is_empty() {
                    combined.title = clean_title;
                }
                if combined.discs.len() == 1 {
                    if let Some(n) = first_suffix {
                        combined.discs[0].disc = n;
                        combined.discs[0].label = default_disc_label(n);
                    }
                }
                for &other_idx in &group[1..] {
                    let other = slots[other_idx].take().unwrap();
                    let (_, other_suffix) = strip_disc_suffix(&other.title);
                    combined.favorite |= other.favorite;
                    for col in other.collections {
                        if !combined.collections.contains(&col) {
                            combined.collections.push(col);
                        }
                    }
                    if combined.cover.is_none() {
                        combined.cover = other.cover;
                    }
                    if combined.product_id.is_none() {
                        combined.product_id = other.product_id;
                    }
                    if combined.region.is_none() {
                        combined.region = other.region;
                    }
                    if combined.version.is_none() {
                        combined.version = other.version;
                    }
                    if combined.release_date.is_none() {
                        combined.release_date = other.release_date;
                    }
                    if combined.maker.is_none() {
                        combined.maker = other.maker;
                    }
                    if combined.peripherals.is_none() {
                        combined.peripherals = other.peripherals;
                    }
                    if combined.vga.is_none() {
                        combined.vga = other.vga;
                    }
                    combined.wince |= other.wince;
                    if combined.force_vga.is_none() {
                        combined.force_vga = other.force_vga;
                    }
                    if combined.fast_boot.is_none() {
                        combined.fast_boot = other.fast_boot;
                    }
                    let single_other = other.discs.len() == 1;
                    for mut d in other.discs {
                        if single_other {
                            if let Some(n) = other_suffix {
                                d.disc = n;
                                d.label = default_disc_label(n);
                            }
                        }
                        combined.discs.push(d);
                    }
                }
                combined.discs.sort_by_key(|d| (d.disc, d.slot));
                normalize_disc_numbers(&mut combined.discs);
                self.games.push(combined);
            } else if let Some(game) = slots[idx].take() {
                self.games.push(game);
            }
        }
        groups_merged
    }

    /// Manually merge `other` game into `target` game. Returns the new index of `target`.
    pub fn merge_games(&mut self, target: usize, other: usize) -> Result<usize, String> {
        if target >= self.games.len() || other >= self.games.len() || target == other {
            return Err("Invalid game selection to merge".into());
        }
        if self.games[target].discs.len() + self.games[other].discs.len() > MAX_DISCS_PER_GAME {
            return Err(format!(
                "A multi-disc game can contain at most {MAX_DISCS_PER_GAME} discs"
            ));
        }
        let other_game = self.games.remove(other);
        let new_target = if other < target { target - 1 } else { target };
        let g = &mut self.games[new_target];
        let (clean, _) = strip_disc_suffix(&g.title);
        if !clean.is_empty() {
            g.title = clean;
        }
        g.favorite |= other_game.favorite;
        for col in other_game.collections {
            if !g.collections.contains(&col) {
                g.collections.push(col);
            }
        }
        if g.cover.is_none() {
            g.cover = other_game.cover;
        }
        if g.product_id.is_none() {
            g.product_id = other_game.product_id;
        }
        if g.region.is_none() {
            g.region = other_game.region;
        }
        if g.version.is_none() {
            g.version = other_game.version;
        }
        if g.release_date.is_none() {
            g.release_date = other_game.release_date;
        }
        if g.maker.is_none() {
            g.maker = other_game.maker;
        }
        if g.peripherals.is_none() {
            g.peripherals = other_game.peripherals;
        }
        if g.vga.is_none() {
            g.vga = other_game.vga;
        }
        g.wince |= other_game.wince;
        if g.force_vga.is_none() {
            g.force_vga = other_game.force_vga;
        }
        if g.fast_boot.is_none() {
            g.fast_boot = other_game.fast_boot;
        }
        g.discs.extend(other_game.discs);
        normalize_disc_numbers(&mut g.discs);
        Ok(new_target)
    }

    /// Split a multi-disc game back into individual single-disc games.
    pub fn ungroup_game(&mut self, index: usize) -> Result<usize, String> {
        if index >= self.games.len() {
            return Err("Invalid game index".into());
        }
        if self.games[index].discs.len() <= 1 {
            return Ok(1);
        }
        let game = self.games.remove(index);
        let count = game.discs.len();
        let mut insert_at = index;
        for (i, mut disc) in game.discs.into_iter().enumerate() {
            let label = if disc.label.trim().is_empty() {
                default_disc_label((i + 1) as u8)
            } else {
                disc.label.trim().to_string()
            };
            let title = safe_title(&format!("{} ({label})", game.title), &game.title);
            disc.disc = 1;
            disc.label = default_disc_label(1);
            self.games.insert(
                insert_at,
                CardGame {
                    title,
                    product_id: game.product_id.clone(),
                    region: game.region.clone(),
                    version: game.version.clone(),
                    release_date: game.release_date.clone(),
                    maker: game.maker.clone(),
                    peripherals: game.peripherals,
                    vga: game.vga,
                    wince: game.wince,
                    force_vga: game.force_vga,
                    fast_boot: game.fast_boot,
                    favorite: game.favorite,
                    collections: game.collections.clone(),
                    discs: vec![disc],
                    cover: game.cover.clone(),
                    disc_total_hint: Some(count as u8),
                },
            );
            insert_at += 1;
        }
        Ok(count)
    }

    pub fn move_disc(&mut self, game_index: usize, disc_index: usize, delta: isize) -> Result<usize, String> {
        let game = self
            .games
            .get_mut(game_index)
            .ok_or("Invalid game index")?;
        if disc_index >= game.discs.len() {
            return Err("Invalid disc index".into());
        }
        let next = disc_index as isize + delta;
        if next < 0 || next as usize >= game.discs.len() {
            return Ok(disc_index);
        }
        let next = next as usize;
        game.discs.swap(disc_index, next);
        normalize_disc_numbers(&mut game.discs);
        Ok(next)
    }

    /// Remove a single disc from a game. Returns `true` if the entire game was removed.
    pub fn remove_disc(&mut self, game_index: usize, disc_index: usize) -> Result<bool, String> {
        let game = self
            .games
            .get_mut(game_index)
            .ok_or("Invalid game index")?;
        if disc_index >= game.discs.len() {
            return Err("Invalid disc index".into());
        }
        if game.discs.len() == 1 {
            self.games.remove(game_index);
            return Ok(true);
        }
        game.discs.remove(disc_index);
        normalize_disc_numbers(&mut game.discs);
        Ok(false)
    }

    /// Replace the disc image for a single disc slot in-place, preserving slot
    /// order, user-edited metadata (title, favorite, collections, Force VGA,
    /// disc label), and existing cover art.
    pub fn replace_disc(
        &mut self,
        game_index: usize,
        disc_index: usize,
        path: &Path,
    ) -> Result<(), String> {
        if game_index >= self.games.len() {
            return Err("Invalid game index".into());
        }
        if disc_index >= self.games[game_index].discs.len() {
            return Err("Invalid disc index".into());
        }
        let canonical = path.canonicalize().map_err(|err| error(path, err))?;
        let info = inspect_import(&canonical)?;

        let game = &mut self.games[game_index];
        game.discs[disc_index].source = Source::Import(canonical);

        let has_ip_meta = info.meta != DiscMeta::default();
        if game.discs.len() == 1 || disc_index == 0 {
            if has_ip_meta {
                game.product_id = info.meta.product_id;
                game.region = info.meta.region;
                game.version = info.meta.version;
                game.release_date = info.meta.release_date;
                game.maker = info.meta.maker;
                game.peripherals = info.meta.peripherals;
                game.vga = info.meta.vga;
                if game.discs.len() == 1 {
                    game.wince = info.meta.wince;
                } else {
                    game.wince |= info.meta.wince;
                }
            }
        } else {
            if game.product_id.is_none() {
                game.product_id = info.meta.product_id;
            }
            if game.region.is_none() {
                game.region = info.meta.region;
            }
            if game.version.is_none() {
                game.version = info.meta.version;
            }
            if game.release_date.is_none() {
                game.release_date = info.meta.release_date;
            }
            if game.maker.is_none() {
                game.maker = info.meta.maker;
            }
            if game.peripherals.is_none() {
                game.peripherals = info.meta.peripherals;
            }
            if game.vga.is_none() {
                game.vga = info.meta.vga;
            }
            game.wince |= info.meta.wince;
        }

        if game.cover.is_none() {
            game.cover = info.cover.as_ref().map(CardCover::from_rgba);
        }
        Ok(())
    }

    pub fn set_disc_label(&mut self, game_index: usize, disc_index: usize, label: String) {
        if let Some(disc) = self
            .games
            .get_mut(game_index)
            .and_then(|g| g.discs.get_mut(disc_index))
        {
            let mut clean = String::new();
            for c in label.chars().filter(|c| !c.is_control()) {
                if clean.len() + c.len_utf8() > 31 {
                    break;
                }
                clean.push(c);
            }
            disc.label = clean;
        }
    }

    pub fn set_cover_image(&mut self, index: usize, img: RgbaImage) {
        if let Some(game) = self.games.get_mut(index) {
            game.cover = Some(CardCover::from_rgba(&img));
        }
    }

    pub fn set_cover_from_file(&mut self, index: usize, path: &Path) -> Result<(), String> {
        if index >= self.games.len() {
            return Err("Invalid game index".into());
        }
        let img = artwork::load_cover_file(path)?;
        self.set_cover_image(index, img);
        Ok(())
    }

    pub fn clear_cover(&mut self, index: usize) {
        if let Some(game) = self.games.get_mut(index) {
            game.cover = None;
        }
    }

    pub fn extract_cover_for_game(&mut self, index: usize) -> Result<bool, String> {
        let game = self.games.get(index).ok_or("Invalid game index")?;
        for disc in &game.discs {
            if let Some(path) = disc_image_path(&disc.source) {
                if let Some(img) = extract_disc_cover(&path) {
                    self.set_cover_image(index, img);
                    return Ok(true);
                }
            }
        }
        Ok(false)
    }

    /// Fill missing covers by extracting `0GDTEX.PVR` from each game's disc image(s).
    pub fn extract_missing_covers_from_discs(&mut self) -> usize {
        let mut count = 0;
        for index in 0..self.games.len() {
            if self.games[index].cover.is_some() {
                continue;
            }
            if self.extract_cover_for_game(index).unwrap_or(false) {
                count += 1;
            }
        }
        count
    }

    /// Match covers from an openMenu `BOX.DAT` / `ICON.DAT` archive by normalized product ID.
    pub fn import_covers_from_box_dat(&mut self, path: &Path) -> Result<usize, String> {
        let bytes = fs::read(path).map_err(|err| error(path, err))?;
        let pack = artwork::parse_box_dat(&bytes).map_err(|err| error(path, err))?;
        let mut matched = 0;
        for game in &mut self.games {
            let Some(pid) = game
                .product_id
                .as_deref()
                .map(artwork::normalize_product_id)
                .filter(|s| !s.is_empty())
            else {
                continue;
            };
            if let Some(img) = pack.get(&pid) {
                game.cover = Some(CardCover::from_rgba(img));
                matched += 1;
            }
        }
        Ok(matched)
    }

    /// Match cover image files in a folder by normalized product ID or game title.
    pub fn import_covers_from_folder(&mut self, dir: &Path) -> Result<usize, String> {
        let mut by_pid: BTreeMap<String, PathBuf> = BTreeMap::new();
        let mut by_title: BTreeMap<String, PathBuf> = BTreeMap::new();
        for entry in read_directory(dir)? {
            let path = entry.path();
            if !path.is_file() {
                continue;
            }
            let ext = extension(&path);
            if !matches!(
                ext.as_str(),
                "png" | "jpg" | "jpeg" | "gif" | "bmp" | "webp" | "pvr"
            ) {
                continue;
            }
            let Some(stem) = path.file_stem().and_then(|s| s.to_str()) else {
                continue;
            };
            let pid_key = artwork::normalize_product_id(stem);
            if !pid_key.is_empty() {
                by_pid.entry(pid_key).or_insert_with(|| path.clone());
            }
            let title_key = artwork::normalize_title_key(stem);
            if !title_key.is_empty() {
                by_title.entry(title_key).or_insert(path);
            }
        }
        let mut matched = 0;
        for game in &mut self.games {
            let candidate = game
                .product_id
                .as_deref()
                .map(artwork::normalize_product_id)
                .filter(|s| !s.is_empty())
                .and_then(|k| by_pid.get(&k))
                .or_else(|| {
                    let key = artwork::normalize_title_key(&game.title);
                    (!key.is_empty()).then(|| by_title.get(&key)).flatten()
                });
            let Some(path) = candidate else {
                continue;
            };
            if let Ok(img) = artwork::load_cover_file(path) {
                game.cover = Some(CardCover::from_rgba(&img));
                matched += 1;
            }
        }
        Ok(matched)
    }

    pub fn save(&self, template: &Path) -> Result<Card, String> {
        self.save_with(template, crate::menu_image::build_menu_image)
    }

    fn save_with(
        &self,
        template: &Path,
        build_menu: impl FnOnce(&Path, &Path, &str, Option<&[u8]>) -> Result<(), String>,
    ) -> Result<Card, String> {
        let (catalog, cover_files) = self.catalog()?;
        let serialized = toml::to_string_pretty(&catalog).map_err(|err| err.to_string())?;
        if serialized.len() > 16 * 1024 * 1024 {
            return Err("GDEMU catalog exceeds the 16 MiB menu capacity".into());
        }

        let cover_refs: Vec<(u32, &RgbaImage)> = self
            .games
            .iter()
            .enumerate()
            .filter_map(|(index, game)| game.cover.as_ref().map(|c| (index as u32, &c.rgba)))
            .collect();
        let artwork_bin = if cover_refs.is_empty() {
            None
        } else {
            Some(artwork::encode_artwork_bin_parallel(&cover_refs))
        };

        // A previous save may have been interrupted after a game was swapped
        // but before its recovery directory was cleaned up. Resolve that in
        // the original slot before this save can reorder the library.
        existing_redump::recover(&self.root)?;
        self.validate_snapshot()?;
        let backup = create_backup(&self.root)?;
        let staged = backup.join("prepared");
        let previous = backup.join("previous");
        let result = self.prepare_menu(
            &staged,
            &previous,
            template,
            &serialized,
            artwork_bin.as_deref(),
            &cover_files,
            build_menu,
        );
        if let Err(err) = result {
            let _ = fs::remove_dir_all(&backup);
            return Err(err);
        }

        if let Err(err) = self.validate_snapshot() {
            let _ = fs::remove_dir_all(&backup);
            return Err(err);
        }

        // Normalize retained games in their current slots before changing the
        // catalog or folder numbering. Each conversion is committed on its
        // own, so the SD card only needs room for one converted image at a time.
        let converted = match self.convert_existing_games() {
            Ok(count) => count,
            Err(err) => {
                let _ = fs::remove_dir_all(&backup);
                return Err(err);
            }
        };
        if let Err(err) = self.prepare_imports(&staged) {
            let _ = fs::remove_dir_all(&backup);
            return Err(conversion_error(err, converted));
        }
        // Copying new games may take minutes. Check the card's layout again
        // before renaming anything to ensure the draft is still applicable.
        if let Err(err) = self.validate_snapshot() {
            let _ = fs::remove_dir_all(&backup);
            return Err(conversion_error(err, converted));
        }

        let mut renames = Vec::new();
        if let Err(err) = self.install(&staged, &previous, &mut renames) {
            if let Err(rollback) = rollback(&renames) {
                return Err(conversion_error(
                    format!(
                        "{err}. Rollback also failed: {rollback}. Recovery files are at {}",
                        backup.display()
                    ),
                    converted,
                ));
            }
            let _ = fs::remove_dir_all(&backup);
            return Err(conversion_error(
                format!("{err}. Previous card layout restored."),
                converted,
            ));
        }
        let _ = fs::remove_dir_all(&staged);
        // The backup contains the original menu, catalog and config, plus
        // any removed game folders. Kept outside the numbered GDEMU range.
        let mut card = Self::scan(&self.root)
            .map_err(|err| format!("Card saved, but reloading it failed: {err}"))?;
        card.last_backup = Some(backup);
        card.last_converted = converted;
        Ok(card)
    }

    fn convert_existing_games(&self) -> Result<usize, String> {
        // Inspect all retained discs first. Reject an unsafe conversion before
        // changing any game, even when it is at the end of the game list.
        let mut candidates = Vec::new();
        for game in &self.games {
            for disc in &game.discs {
                let Source::Existing(folder) = &disc.source else {
                    continue;
                };
                let image = game_image(folder)?;
                if extension(&image) == "gdi" {
                    let Ok(tracks) = parse_gdi(&image) else {
                        continue;
                    };
                    if redump::detect(&tracks)? {
                        candidates.push((disc.slot, folder, image, tracks));
                    }
                }
            }
        }
        let mut completed = 0;
        for (slot, folder, image, tracks) in candidates {
            if let Err(err) = existing_redump::convert(&self.root, slot, folder, &image, &tracks) {
                return Err(conversion_error(err, completed));
            }
            completed += 1;
        }
        Ok(completed)
    }

    fn catalog(&self) -> Result<(Catalog, Vec<(String, RgbaImage)>), String> {
        if self.total_slots() > MAX_SLOT as usize - 1 {
            return Err("too many GDEMU discs".into());
        }
        let mut games = Vec::with_capacity(self.games.len());
        let mut cover_files = Vec::new();
        let mut next_slot = 2u16;
        for (index, game) in self.games.iter().enumerate() {
            if game.discs.is_empty() || game.discs.len() > MAX_DISCS_PER_GAME {
                return Err(format!(
                    "game {:?} must contain between 1 and {MAX_DISCS_PER_GAME} discs",
                    game.title
                ));
            }
            let cover_name = game.cover.as_ref().map(|c| {
                let name = make_cover_filename(index, game.product_id.as_deref());
                cover_files.push((name.clone(), c.rgba.clone()));
                name
            });
            let (slot, discs) = if game.discs.len() == 1 {
                let s = next_slot;
                next_slot += 1;
                (Some(s), Vec::new())
            } else {
                let mut list = Vec::with_capacity(game.discs.len());
                for (di, d) in game.discs.iter().enumerate() {
                    let s = next_slot;
                    next_slot += 1;
                    let num = (di + 1) as u8;
                    let label = if d.label.trim().is_empty() {
                        default_disc_label(num)
                    } else {
                        d.label.trim().to_string()
                    };
                    list.push(CatalogDisc {
                        slot: s,
                        disc: num,
                        label,
                    });
                }
                (None, list)
            };
            let entry = CatalogGame {
                slot,
                title: game.title.trim().to_string(),
                product_id: game
                    .product_id
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .map(String::from),
                region: game
                    .region
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .map(String::from),
                version: game
                    .version
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .map(String::from),
                release_date: game
                    .release_date
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .map(String::from),
                maker: game
                    .maker
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                    .map(String::from),
                peripherals: game.peripherals.map(format_peripherals_hex),
                vga: game.vga,
                wince: game.wince,
                force_vga: game.force_vga,
                fast_boot: game.fast_boot,
                favorite: game.favorite,
                collections: game
                    .collections
                    .iter()
                    .map(|c| c.trim().to_string())
                    .collect(),
                cover: cover_name,
                discs,
            };
            validate_entry(&entry)?;
            games.push(entry);
        }
        Ok((Catalog { version: 2, games }, cover_files))
    }

    fn validate_snapshot(&self) -> Result<(), String> {
        if numbered_folders(&self.root)? != self.folders
            || read_catalogs(&self.root)? != self.original_catalogs
            || read_optional_text(&self.root, CONFIG_NAME)? != self.original_config
        {
            return Err("The card changed since it was opened. Reload it before saving.".into());
        }
        let mut selected = BTreeSet::new();
        for game in &self.games {
            for disc in &game.discs {
                if let Source::Existing(folder) = &disc.source {
                    if !selected.insert(folder)
                        || disc.slot == 1
                        || self.folders.get(&disc.slot) != Some(folder)
                    {
                        return Err("Invalid or duplicate source folder in game list".into());
                    }
                }
            }
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn prepare_menu(
        &self,
        staged: &Path,
        previous: &Path,
        template: &Path,
        catalog: &str,
        artwork: Option<&[u8]>,
        cover_files: &[(String, RgbaImage)],
        build_menu: impl FnOnce(&Path, &Path, &str, Option<&[u8]>) -> Result<(), String>,
    ) -> Result<(), String> {
        mkdir(staged)?;
        mkdir(previous)?;
        let menu = staged.join("01");
        mkdir(&menu)?;
        build_menu(template, &menu.join("disc.cdi"), catalog, artwork)?;
        write_text(&menu.join("name.txt"), "DreamPilot\n")?;
        write_text(&staged.join(CATALOG_NAME), catalog)?;
        write_text(
            &staged.join(CONFIG_NAME),
            &boot_config(self.original_config.as_ref().map_or("", |(_, text)| text)),
        )?;
        if !cover_files.is_empty() {
            let covers = staged.join(COVERS_DIR);
            mkdir(&covers)?;
            for (name, rgba) in cover_files {
                let png = artwork::encode_cover_png(rgba)?;
                let path = covers.join(name);
                File::create_new(&path)
                    .and_then(|mut file| {
                        file.write_all(&png)?;
                        file.sync_all()
                    })
                    .map_err(|err| error(&path, err))?;
            }
        }
        Ok(())
    }

    fn prepare_imports(&self, staged: &Path) -> Result<(), String> {
        let mut next_slot = 2usize;
        for game in &self.games {
            let multi = game.discs.len() > 1;
            for (di, disc) in game.discs.iter().enumerate() {
                let slot = next_slot;
                next_slot += 1;
                if let Source::Import(image) = &disc.source {
                    let folder = staged.join(format!("{slot:02}"));
                    mkdir(&folder)?;
                    import_disc(image, &folder)?;
                    let name = if multi {
                        let lbl = if disc.label.trim().is_empty() {
                            default_disc_label((di + 1) as u8)
                        } else {
                            disc.label.trim().to_string()
                        };
                        format!("{} ({lbl})", game.title)
                    } else {
                        game.title.clone()
                    };
                    write_text(&folder.join("name.txt"), &name)?;
                }
            }
        }
        Ok(())
    }

    fn install(
        &self,
        staged: &Path,
        previous: &Path,
        renames: &mut Vec<(PathBuf, PathBuf)>,
    ) -> Result<(), String> {
        for folder in self.folders.values() {
            move_path(folder, &previous.join(folder.file_name().unwrap()), renames)?;
        }
        for (path, _) in self.original_catalogs.iter().chain(&self.original_config) {
            move_path(path, &previous.join(path.file_name().unwrap()), renames)?;
        }
        if let Some(old_covers) = &self.original_covers_dir {
            move_path(old_covers, &previous.join("covers"), renames)?;
        }
        move_path(&staged.join("01"), &self.root.join("01"), renames)?;
        let mut next_slot = 2usize;
        for game in &self.games {
            for disc in &game.discs {
                let target = format!("{next_slot:02}");
                next_slot += 1;
                let source = match &disc.source {
                    Source::Existing(folder) => previous.join(folder.file_name().unwrap()),
                    Source::Import(_) => staged.join(&target),
                };
                move_path(&source, &self.root.join(&target), renames)?;
            }
        }
        for name in [CATALOG_NAME, CONFIG_NAME] {
            move_path(&staged.join(name), &self.root.join(name), renames)?;
        }
        let staged_covers = staged.join(COVERS_DIR);
        if staged_covers.is_dir() {
            let support = match matching_path(&self.root, SUPPORT_DIR)? {
                Some(path) => path,
                None => {
                    let path = self.root.join(SUPPORT_DIR);
                    mkdir(&path)?;
                    path
                }
            };
            move_path(&staged_covers, &support.join(COVERS_DIR), renames)?;
        }
        Ok(())
    }
}

fn boot_config(old: &str) -> String {
    let mut result = String::new();
    for line in old.lines().filter(|line| {
        !line
            .split_once('=')
            .is_some_and(|(key, _)| key.trim().eq_ignore_ascii_case("reset_goto"))
    }) {
        result.push_str(line);
        result.push('\n');
    }
    result.push_str("reset_goto = 1\n");
    result
}

fn mkdir(path: &Path) -> Result<(), String> {
    fs::create_dir(path).map_err(|err| error(path, err))
}

fn create_backup(root: &Path) -> Result<PathBuf, String> {
    let timestamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs();
    for index in 0..1000 {
        let path = root.join(format!(".dream-pilot-backup-{timestamp}-{index}"));
        match fs::create_dir(&path) {
            Ok(()) => return Ok(path),
            Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(err) => return Err(error(&path, err)),
        }
    }
    Err("Unable to allocate a GDEMU card recovery directory".into())
}

fn write_text(path: &Path, text: &str) -> Result<(), String> {
    File::create_new(path)
        .and_then(|mut file| {
            file.write_all(text.as_bytes())?;
            file.sync_all()
        })
        .map_err(|err| error(path, err))
}

fn copy_track(source: &Path, destination: &Path) -> Result<(), String> {
    // Recheck size when copying, since the source may have changed since import.
    let bytes = regular_file(source)?.len();
    if bytes == 0 || bytes > MAX_FILE_BYTES {
        return Err(error(source, "empty file or file too large for FAT32"));
    }
    let mut input = File::open(source).map_err(|err| error(source, err))?;
    let mut output = File::create_new(destination).map_err(|err| error(destination, err))?;
    let copied = std::io::copy(&mut input, &mut output).map_err(|err| error(destination, err))?;
    if copied != bytes {
        return Err(error(source, "source file changed while copying"));
    }
    output.sync_all().map_err(|err| error(destination, err))
}

fn import_disc(image: &Path, folder: &Path) -> Result<(), String> {
    match extension(image).as_str() {
        "cdi" => copy_track(image, &folder.join("disc.cdi")),
        "gdi" => {
            let tracks = parse_gdi(image)?;
            let convert = redump::detect(&tracks)?;
            write_gdi(&tracks, folder, convert)
        }
        _ => Err(error(image, "unsupported game image")),
    }
}

fn write_gdi(tracks: &[Track], folder: &Path, convert: bool) -> Result<(), String> {
    let mut descriptor = format!("{}\n", tracks.len());
    let mut copied: BTreeMap<PathBuf, String> = BTreeMap::new();
    for (index, track) in tracks.iter().enumerate() {
        let mut lba = track.lba;
        let filename = if let Some(filename) = copied.get(&track.file) {
            filename.clone()
        } else {
            // GDEMU requires DOS 8.3 filenames. Rewrite the descriptor
            // when normalizing arbitrary source track filenames.
            let ext = if track.kind == 0 { "raw" } else { "bin" };
            let filename = format!("track{:02}.{ext}", track.number);
            if let Some(path) = matching_path(folder, &filename)? {
                return Err(error(&path, "track filename conflicts with existing file"));
            }
            let destination = folder.join(&filename);
            if convert {
                lba = redump::copy_track(tracks, index, &destination)?;
            } else {
                copy_track(&track.file, &destination)?;
            }
            copied.insert(track.file.clone(), filename.clone());
            filename
        };
        use std::fmt::Write as _;
        writeln!(
            &mut descriptor,
            "{} {} {} {} {} {}",
            track.number, lba, track.kind, track.sector_size, filename, track.offset
        )
        .unwrap();
    }
    write_text(&folder.join("disc.gdi"), &descriptor)
}

fn conversion_error(error: String, completed: usize) -> String {
    if completed == 0 {
        error
    } else {
        format!("{error}. {completed} existing GDI image(s) were already converted in their original slots.")
    }
}

fn move_path(
    source: &Path,
    destination: &Path,
    renames: &mut Vec<(PathBuf, PathBuf)>,
) -> Result<(), String> {
    ensure_absent(destination)?;

    fs::rename(source, destination)
        .map_err(|err| format!("{} → {}: {err}", source.display(), destination.display()))?;
    renames.push((source.to_owned(), destination.to_owned()));
    Ok(())
}

fn ensure_absent(path: &Path) -> Result<(), String> {
    match path.symlink_metadata() {
        Ok(_) => Err(error(path, "destination already exists")),
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(err) => Err(error(path, err)),
    }
}

fn rollback(renames: &[(PathBuf, PathBuf)]) -> Result<(), String> {
    let mut errors = Vec::new();
    for (source, destination) in renames.iter().rev() {
        if let Err(err) = ensure_absent(source)
            .and_then(|()| fs::rename(destination, source).map_err(|err| err.to_string()))
        {
            errors.push(format!(
                "{} → {}: {err}",
                destination.display(),
                source.display()
            ));
        }
    }
    if errors.is_empty() {
        Ok(())
    } else {
        Err(errors.join(". "))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use image::Rgba;

    struct TestDir(PathBuf);
    impl TestDir {
        fn new() -> Self {
            Self(create_backup(&std::env::temp_dir()).unwrap())
        }
    }
    impl Drop for TestDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn fake_menu(
        _: &Path,
        destination: &Path,
        catalog: &str,
        _artwork: Option<&[u8]>,
    ) -> Result<(), String> {
        write_text(destination, catalog)
    }

    fn cdi(root: &Path, slot: u16, title: &str) {
        let dir = root.join(format!("{slot:02}"));
        mkdir(&dir).unwrap();
        write_text(&dir.join("disc.cdi"), title).unwrap();
        write_text(&dir.join("name.txt"), title).unwrap();
    }

    fn make_ip_sector(
        title: &str,
        product_id: &str,
        region: &str,
        disc_num: u8,
        disc_total: u8,
    ) -> Vec<u8> {
        let mut sec = vec![0u8; 2352];
        let ip = &mut sec[16..16 + 256];
        ip.fill(b' ');
        ip[0..16].copy_from_slice(b"SEGA SEGAKATANA ");
        let dev = format!("ABCD GD-ROM{disc_num}/{disc_total}");
        ip[0x20..0x20 + dev.len()].copy_from_slice(dev.as_bytes());
        ip[0x30..0x30 + region.len()].copy_from_slice(region.as_bytes());
        ip[0x40..0x40 + product_id.len()].copy_from_slice(product_id.as_bytes());
        ip[0x80..0x80 + title.len()].copy_from_slice(title.as_bytes());
        sec[15] = 1; // Mode 1
        sec
    }

    #[test]
    fn save_reorders_imports_and_persists_catalog_with_recovery_backup() {
        let card = TestDir::new();
        let source = TestDir::new();
        cdi(&card.0, 1, "Old menu");
        cdi(&card.0, 2, "Remove");
        cdi(&card.0, 4, "Retain");
        write_text(
            &card.0.join(CONFIG_NAME),
            "image_tests = 0\nreset_goto = 4\n",
        )
        .unwrap();
        write_text(&card.0.join("other.txt"), "Keep").unwrap();
        let imported = source.0.join("New Game.cdi");
        write_text(&imported, "New image").unwrap();

        let mut draft = Card::scan(&card.0).unwrap();
        assert_eq!(draft.games.len(), 2);
        assert_eq!(draft.games[1].first_slot(), 4);
        draft.games.remove(0);
        draft.import(&[imported]).unwrap();
        draft.games.swap(0, 1);
        draft.games[0].favorite = true;
        draft.games[0].collections = vec!["Arcade".into(), "日本語".into()];
        draft.games[1].title = "Renamed Retain".into();

        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(updated.games.len(), 2);
        assert_eq!(updated.games[0].first_slot(), 2);
        assert_eq!(updated.games[1].first_slot(), 3);
        assert_eq!(updated.games[0].title, "New Game");
        assert_eq!(updated.games[1].title, "Renamed Retain");
        assert!(updated.games[0].favorite);
        assert_eq!(updated.games[0].collections, ["Arcade", "日本語"]);
        assert_eq!(
            fs::read_to_string(card.0.join("03/disc.cdi")).unwrap(),
            "Retain"
        );
        assert_eq!(
            fs::read_to_string(card.0.join("02/disc.cdi")).unwrap(),
            "New image"
        );
        assert_eq!(
            fs::read_to_string(card.0.join("01/disc.cdi")).unwrap(),
            fs::read_to_string(card.0.join(CATALOG_NAME)).unwrap()
        );
        assert_eq!(
            fs::read_to_string(card.0.join("other.txt")).unwrap(),
            "Keep"
        );
        assert_eq!(
            fs::read_to_string(card.0.join(CONFIG_NAME)).unwrap(),
            "image_tests = 0\nreset_goto = 1\n"
        );
        let backup = updated.last_backup.unwrap().join("previous");
        assert_eq!(
            fs::read_to_string(backup.join("01/disc.cdi")).unwrap(),
            "Old menu"
        );
        assert_eq!(
            fs::read_to_string(backup.join("02/disc.cdi")).unwrap(),
            "Remove"
        );
        assert!(!backup.join("04").exists());
        assert!(!card.0.join("04").exists());
    }

    #[test]
    fn migrates_legacy_catalog_and_preserves_favorites_and_collections() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Game");
        let legacy_catalog = "version = 1\n[[games]]\nslot = 2\ntitle = \"Legacy title\"\nfavorite = true\ncollections = [\"Arcade\"]\n";
        write_text(&root.0.join(LEGACY_CATALOG_NAME), legacy_catalog).unwrap();
        let draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games[0].title, "Legacy title");
        assert!(draft.games[0].favorite);
        assert_eq!(draft.games[0].collections, ["Arcade"]);

        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert!(updated.games[0].favorite);
        assert_eq!(updated.games[0].collections, ["Arcade"]);
        assert!(root.0.join(CATALOG_NAME).is_file());
        assert!(!root.0.join(LEGACY_CATALOG_NAME).exists());
        assert_eq!(
            fs::read_to_string(root.0.join("01/name.txt")).unwrap(),
            "DreamPilot\n"
        );
        assert_eq!(
            fs::read_to_string(
                updated
                    .last_backup
                    .unwrap()
                    .join("previous")
                    .join(LEGACY_CATALOG_NAME)
            )
            .unwrap(),
            legacy_catalog
        );
    }

    #[test]
    fn prefers_new_catalog_and_backs_up_both_names() {
        let root = TestDir::new();
        cdi(&root.0, 2, "Game");
        let legacy = "version = 1\n[[games]]\nslot = 2\ntitle = \"Old title\"\n";
        let current = "version = 1\n[[games]]\nslot = 2\ntitle = \"New title\"\n";
        write_text(&root.0.join(LEGACY_CATALOG_NAME), legacy).unwrap();
        write_text(&root.0.join(CATALOG_NAME), current).unwrap();
        let draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games[0].title, "New title");
        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        let backup = updated.last_backup.unwrap().join("previous");
        assert_eq!(
            fs::read_to_string(backup.join(LEGACY_CATALOG_NAME)).unwrap(),
            legacy
        );
        assert_eq!(
            fs::read_to_string(backup.join(CATALOG_NAME)).unwrap(),
            current
        );
    }

    #[test]
    fn rejects_stale_drafts_and_preserves_menu_when_build_fails() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Original");
        let draft = Card::scan(&root.0).unwrap();
        assert!(draft
            .save_with(Path::new("unused"), |_, _, _, _| Err("failure".into()))
            .is_err());
        assert_eq!(
            fs::read_to_string(root.0.join("01/disc.cdi")).unwrap(),
            "Original"
        );
        cdi(&root.0, 2, "New");
        assert!(draft
            .save_with(Path::new("unused"), fake_menu)
            .unwrap_err()
            .contains("changed"));
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.cdi")).unwrap(),
            "New"
        );
    }

    #[test]
    fn rollback_restores_folders_after_partial_install() {
        let root = TestDir::new();
        let source = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Old game");
        write_text(&root.0.join(CONFIG_NAME), "reset_goto = 1").unwrap();
        let image = source.0.join("New Game.cdi");
        write_text(&image, "New data").unwrap();
        let mut draft = Card::scan(&root.0).unwrap();
        draft.import(&[image]).unwrap();

        let backup = create_backup(&root.0).unwrap();
        let staged = backup.join("prepared");
        let previous = backup.join("previous");
        let (cat, covers) = draft.catalog().unwrap();
        let catalog = toml::to_string(&cat).unwrap();
        draft
            .prepare_menu(
                &staged,
                &previous,
                Path::new("unused"),
                &catalog,
                None,
                &covers,
                fake_menu,
            )
            .unwrap();
        draft.prepare_imports(&staged).unwrap();
        // Model a failed rename of the new game after the old menu and game
        // were already moved aside and the new menu was already installed.
        fs::remove_dir_all(staged.join("03")).unwrap();
        let mut renames = Vec::new();
        assert!(draft.install(&staged, &previous, &mut renames).is_err());
        rollback(&renames).unwrap();
        assert_eq!(
            fs::read_to_string(root.0.join("01/disc.cdi")).unwrap(),
            "Old menu"
        );
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.cdi")).unwrap(),
            "Old game"
        );
        assert_eq!(
            fs::read_to_string(root.0.join(CONFIG_NAME)).unwrap(),
            "reset_goto = 1"
        );
        assert!(!root.0.join("03").exists());
    }

    #[test]
    fn gdi_import_renames_tracks_and_extracts_title_and_metadata() {
        let root = TestDir::new();
        let source = TestDir::new();
        let image = source.0.join("My Game.gdi");
        let track = make_ip_sector("IP GAME", "MK-51059", "U", 1, 1);
        fs::write(source.0.join("Long track filename.bin"), &track).unwrap();
        write_text(&image, "1\n1 45000 4 2352 \"Long track filename.bin\" 0\n").unwrap();
        let mut draft = Card::scan(&root.0).unwrap();
        draft.import(&[image]).unwrap();
        assert_eq!(draft.games[0].title, "IP GAME");
        assert_eq!(draft.games[0].product_id.as_deref(), Some("MK-51059"));
        assert_eq!(draft.games[0].region.as_deref(), Some("U"));
        draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.gdi")).unwrap(),
            "1\n1 45000 4 2352 track01.bin 0\n"
        );
        assert_eq!(fs::read(root.0.join("02/track01.bin")).unwrap(), track);
    }

    #[test]
    fn multidisc_auto_grouping_consecutive_slots_covers_and_v2_roundtrip() {
        let root = TestDir::new();
        let source = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        // Existing v1 card with Shenmue Disc 1 at slot 02, Crazy Taxi at slot 03, Shenmue Disc 2 at slot 04.
        let s2 = root.0.join("02");
        mkdir(&s2).unwrap();
        fs::write(
            s2.join("track01.bin"),
            make_ip_sector("SHENMUE", "MK-51059", "U", 1, 3),
        )
        .unwrap();
        write_text(&s2.join("disc.gdi"), "1\n1 45000 4 2352 track01.bin 0\n").unwrap();
        cdi(&root.0, 3, "Crazy Taxi");
        let s4 = root.0.join("04");
        mkdir(&s4).unwrap();
        fs::write(
            s4.join("track01.bin"),
            make_ip_sector("SHENMUE", "MK-51059", "U", 2, 3),
        )
        .unwrap();
        write_text(&s4.join("disc.gdi"), "1\n1 45000 4 2352 track01.bin 0\n").unwrap();

        // v1 scan leaves existing entries ungrouped!
        let mut draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games.len(), 3);
        assert_eq!(draft.games[0].product_id.as_deref(), Some("MK-51059"));
        assert_eq!(draft.games[2].product_id.as_deref(), Some("MK-51059"));

        // Explicit Group multi-disc merges slots 02 & 04 into a single game.
        let grouped = draft.auto_group_multidisc();
        assert_eq!(grouped, 1);
        assert_eq!(draft.games.len(), 2);
        assert_eq!(draft.games[0].title, "SHENMUE");
        assert_eq!(draft.games[0].discs.len(), 2);
        assert_eq!(draft.slot_range(0), (2, 3));
        assert_eq!(draft.slot_range(1), (4, 4));

        // Attach a custom cover to Shenmue and import Disc 3 — auto-groups into Shenmue!
        let d3 = source.0.join("Shenmue Disc 3.gdi");
        fs::write(
            source.0.join("d3.bin"),
            make_ip_sector("SHENMUE", "MK-51059", "U", 3, 3),
        )
        .unwrap();
        write_text(&d3, "1\n1 45000 4 2352 d3.bin 0\n").unwrap();
        draft.import(&[d3]).unwrap();
        assert_eq!(draft.games.len(), 2);
        assert_eq!(draft.games[0].discs.len(), 3);
        draft.set_cover_image(0, RgbaImage::from_pixel(32, 32, Rgba([220, 40, 40, 255])));

        let mut captured_artwork: Option<Vec<u8>> = None;
        let updated = draft
            .save_with(Path::new("unused"), |_, dst, cat, art| {
                captured_artwork = art.map(|a| a.to_vec());
                write_text(dst, cat)
            })
            .unwrap();

        // Shenmue now occupies consecutive slots 02, 03, 04; Crazy Taxi moved to slot 05!
        assert_eq!(updated.games.len(), 2);
        assert_eq!(updated.games[0].discs.len(), 3);
        assert_eq!(
            updated.games[0]
                .discs
                .iter()
                .map(|d| d.slot)
                .collect::<Vec<_>>(),
            vec![2, 3, 4]
        );
        assert_eq!(updated.games[1].first_slot(), 5);
        assert!(updated.games[0].cover.is_some());
        assert!(updated.games[1].cover.is_none());
        let art = captured_artwork.expect("ARTWORK.BIN generated");
        assert_eq!(&art[..8], artwork::ARTWORK_MAGIC);
        assert_eq!(
            u32::from_le_bytes(art[8..12].try_into().unwrap()),
            1
        );
        // Saved PNG cover persists on disk and reloads cleanly!
        assert!(root.0.join("DREAMPILOT/covers/001_MK51059.png").is_file());
        let rescanned = Card::scan(&root.0).unwrap();
        assert_eq!(rescanned.games.len(), 2);
        assert_eq!(rescanned.games[0].discs.len(), 3);
        assert!(rescanned.games[0].cover.is_some());
    }

    #[test]
    fn extracts_0gdtex_pvr_from_gdi_image() {
        let source = TestDir::new();
        // Build a minimal 24-sector Mode 1 (2352 bytes/sector) GDI data track at LBA 45000
        // containing IP.BIN (0), PVD (16), Root Dir (20), and 0GDTEX.PVR (21).
        let mut track = vec![0u8; 24 * 2352];
        let set_sector = |buf: &mut [u8], blk: usize, data: &[u8]| {
            let off = blk * 2352;
            buf[off + 15] = 1; // Mode 1
            buf[off + 16..off + 16 + data.len()].copy_from_slice(data);
        };
        let ip = make_ip_sector("PVR GAME", "T-9999N", "U", 1, 1);
        track[..2352].copy_from_slice(&ip);

        // PVD at block 16 (LBA 45016), root dir at LBA 45020
        let mut pvd = vec![0u8; 2048];
        pvd[..7].copy_from_slice(b"\x01CD001\x01");
        let write_both = |dst: &mut [u8], v: u32| {
            dst[..4].copy_from_slice(&v.to_le_bytes());
            dst[4..8].copy_from_slice(&v.to_be_bytes());
        };
        write_both(&mut pvd[158..166], 45020);
        write_both(&mut pvd[166..174], 2048);
        set_sector(&mut track, 16, &pvd);

        // Minimal 4x4 RGB565 Rectangle PVR at block 21 (LBA 45021)
        let mut pvr = Vec::new();
        pvr.extend_from_slice(b"PVRT");
        pvr.extend_from_slice(&((8 + 32) as u32).to_le_bytes());
        pvr.push(0x01); // RGB565
        pvr.push(0x09); // Rect
        pvr.extend_from_slice(&[0, 0]);
        pvr.extend_from_slice(&4u16.to_le_bytes());
        pvr.extend_from_slice(&4u16.to_le_bytes());
        for _ in 0..16 {
            pvr.extend_from_slice(&0x07E0u16.to_le_bytes()); // pure green
        }
        set_sector(&mut track, 21, &pvr);

        // Root directory at block 20
        let mut dir = vec![0u8; 2048];
        // "." entry
        dir[0] = 34;
        write_both(&mut dir[2..10], 45020);
        write_both(&mut dir[10..18], 2048);
        dir[25] = 2;
        dir[32] = 1;
        dir[33] = 0;
        // "0GDTEX.PVR;1" entry
        let name = b"0GDTEX.PVR;1";
        let rec_len = 33 + name.len() + ((33 + name.len()) % 2);
        let e = &mut dir[34..34 + rec_len];
        e[0] = rec_len as u8;
        write_both(&mut e[2..10], 45021);
        write_both(&mut e[10..18], pvr.len() as u32);
        e[25] = 0;
        e[32] = name.len() as u8;
        e[33..33 + name.len()].copy_from_slice(name);
        set_sector(&mut track, 20, &dir);

        fs::write(source.0.join("t1.bin"), &track).unwrap();
        let gdi = source.0.join("pvr.gdi");
        write_text(&gdi, "1\n1 45000 4 2352 t1.bin 0\n").unwrap();

        let cover = extract_disc_cover(&gdi).expect("extracted 0GDTEX.PVR");
        assert_eq!(cover.dimensions(), (4, 4));
        assert_eq!(cover.get_pixel(1, 1).0, [0, 255, 0, 255]);
    }

    #[test]
    fn cdi_title_across_chunk_boundary() {
        let root = TestDir::new();
        let image = root.0.join("test.cdi");
        let mut data = vec![0; 90 * 1024];
        let start = 64 * 1024 + 250;
        data[start..start + 16].copy_from_slice(b"SEGA SEGAKATANA ");
        data[start + 0x80..start + 0x80 + 5].copy_from_slice(b"TITLE");
        fs::write(&image, &data).unwrap();
        assert_eq!(cdi_meta(&image).and_then(|m| m.title), Some("TITLE".into()));
    }

    #[test]
    fn empty_catalog_and_track_traversal() {
        let source = TestDir::new();
        let root = TestDir::new();
        let mut draft = Card::scan(&root.0).unwrap();
        let image = source.0.join("bad.gdi");
        write_text(&image, "1\n1 45000 4 2352 ../track.bin 0\n").unwrap();
        assert!(draft.import(&[image]).is_err());
        assert!(draft.games.is_empty());
        let empty = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert!(empty.games.is_empty());
        assert!(
            parse_catalog(&fs::read_to_string(root.0.join(CATALOG_NAME)).unwrap())
                .unwrap()
                .is_empty()
        );
    }

    const REDUMP_TEST_SECTOR_SIZE: usize = 2352;

    fn redump_test_bcd(value: u32) -> u8 {
        ((value / 10) * 16 + value % 10) as u8
    }

    // Raw Mode 1 header and user data only. The importer checks the address,
    // mode and zero payload of the padding without needing synthetic ECC/EDC.
    fn redump_test_data(lba: u32, sectors: usize, payload: u8) -> Vec<u8> {
        let mut bytes = vec![0; sectors * REDUMP_TEST_SECTOR_SIZE];
        for (index, sector) in bytes.chunks_exact_mut(REDUMP_TEST_SECTOR_SIZE).enumerate() {
            sector[1..11].fill(0xff);
            let fad = lba + index as u32 + 150;
            sector[12] = redump_test_bcd(fad / (75 * 60));
            sector[13] = redump_test_bcd(fad / 75 % 60);
            sector[14] = redump_test_bcd(fad % 75);
            sector[15] = 1;
            sector[16..16 + 2048].fill(payload);
        }
        bytes
    }

    fn redump_test_audio(sectors: usize, payload: u8) -> Vec<u8> {
        let mut bytes = vec![0; (150 + sectors) * REDUMP_TEST_SECTOR_SIZE];
        bytes[150 * REDUMP_TEST_SECTOR_SIZE..].fill(payload);
        bytes
    }

    type RedumpTestTrack = (u32, u32, Vec<u8>);

    fn redump_test_basic_tracks() -> Vec<RedumpTestTrack> {
        let mut high_data = redump_test_data(45000, 8, 0x33);
        high_data[16..32].copy_from_slice(b"SEGA SEGAKATANA ");
        high_data[16 + 0x80..16 + 0x100].fill(b' ');
        high_data[16 + 0x80..16 + 0x80 + 11].copy_from_slice(b"REDUMP TEST");
        vec![
            (0, 4, redump_test_data(0, 8, 0x11)),
            (8, 0, redump_test_audio(5, 0x22)),
            (45000, 4, high_data),
        ]
    }

    fn redump_test_descriptor(tracks: &[RedumpTestTrack], installed: bool) -> String {
        use std::fmt::Write as _;
        let mut descriptor = format!("{}\n", tracks.len());
        for (index, (lba, kind, _)) in tracks.iter().enumerate() {
            let number = index + 1;
            let name = if installed {
                let ext = if *kind == 0 { "raw" } else { "bin" };
                format!("track{number:02}.{ext}")
            } else {
                format!("source{number:02}.bin")
            };
            writeln!(&mut descriptor, "{number} {lba} {kind} 2352 {name} 0").unwrap();
        }
        descriptor
    }

    fn redump_test_write(root: &Path, tracks: &[RedumpTestTrack]) -> PathBuf {
        for (index, (_, _, data)) in tracks.iter().enumerate() {
            fs::write(root.join(format!("source{:02}.bin", index + 1)), data).unwrap();
        }
        let disc = root.join("test.gdi");
        write_text(&disc, &redump_test_descriptor(tracks, false)).unwrap();
        disc
    }

    fn redump_test_assert_tracks(root: &Path, tracks: &[RedumpTestTrack], installed: bool) {
        let descriptor = root.join(if installed { "disc.gdi" } else { "test.gdi" });
        assert_eq!(
            fs::read_to_string(descriptor).unwrap(),
            redump_test_descriptor(tracks, installed)
        );
        for (index, (_, kind, data)) in tracks.iter().enumerate() {
            let number = index + 1;
            let filename = if installed {
                let ext = if *kind == 0 { "raw" } else { "bin" };
                format!("track{number:02}.{ext}")
            } else {
                format!("source{number:02}.bin")
            };
            assert_eq!(
                fs::read(root.join(filename)).unwrap(),
                *data,
                "track {number}"
            );
        }
    }

    fn redump_test_import(card: &Path, image: PathBuf) {
        let mut draft = Card::scan(card).unwrap();
        draft.import(&[image]).unwrap();
        assert_eq!(draft.games[0].title, "REDUMP TEST");
        let saved = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.games.len(), 1);
        assert_eq!(saved.games[0].title, "REDUMP TEST");
    }

    #[test]
    fn redump_three_track_import_trims_only_audio_pause() {
        let source = TestDir::new();
        let card = TestDir::new();
        let tracks = redump_test_basic_tracks();
        let image = redump_test_write(&source.0, &tracks);
        redump_test_import(&card.0, image);

        let mut normalized = tracks.clone();
        normalized[1].0 += 150;
        normalized[1].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        redump_test_assert_tracks(&card.0.join("02"), &normalized, true);
        redump_test_assert_tracks(&source.0, &tracks, false);
    }

    #[test]
    fn redump_audio_ending_import_trims_every_audio_pause() {
        let source = TestDir::new();
        let card = TestDir::new();
        let mut tracks = redump_test_basic_tracks();
        tracks.push((45008, 0, redump_test_audio(7, 0x44)));
        tracks.push((45165, 0, redump_test_audio(9, 0x55)));
        let image = redump_test_write(&source.0, &tracks);
        redump_test_import(&card.0, image);

        let mut normalized = tracks.clone();
        for index in [1, 3, 4] {
            normalized[index].0 += 150;
            normalized[index].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        }
        redump_test_assert_tracks(&card.0.join("02"), &normalized, true);
        redump_test_assert_tracks(&source.0, &tracks, false);
    }

    fn redump_test_split_tracks() -> Vec<RedumpTestTrack> {
        let mut tracks = redump_test_basic_tracks();
        tracks.push((45008, 0, redump_test_audio(7, 0x44)));
        let lba = 45165;
        // A nonzero CDDA tail in the first 75 sectors belongs to the prior
        // audio track. The subsequent 150 raw Mode 1 sectors are a data pause.
        let mut final_data = vec![0x55; 75 * REDUMP_TEST_SECTOR_SIZE];
        final_data.extend(redump_test_data(lba + 75, 150, 0));
        final_data.extend(redump_test_data(lba + 225, 4, 0x66));
        tracks.push((lba, 4, final_data));
        tracks
    }

    #[test]
    fn redump_split_data_preserves_audio_tail_and_reimports_unchanged() {
        let source = TestDir::new();
        let card = TestDir::new();
        let reimported = TestDir::new();
        let tracks = redump_test_split_tracks();
        let image = redump_test_write(&source.0, &tracks);
        redump_test_import(&card.0, image);

        let mut normalized = tracks.clone();
        for index in [1, 3] {
            normalized[index].0 += 150;
            normalized[index].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        }
        normalized[3]
            .2
            .extend_from_slice(&tracks[4].2[..75 * REDUMP_TEST_SECTOR_SIZE]);
        normalized[4].0 += 225;
        normalized[4].2.drain(..225 * REDUMP_TEST_SECTOR_SIZE);
        let installed = card.0.join("02");
        redump_test_assert_tracks(&installed, &normalized, true);
        redump_test_assert_tracks(&source.0, &tracks, false);

        redump_test_import(&reimported.0, installed.join("disc.gdi"));
        redump_test_assert_tracks(&reimported.0.join("02"), &normalized, true);
        redump_test_assert_tracks(&installed, &normalized, true);
    }

    #[test]
    fn redump_invalid_or_nonzero_pause_keeps_card_and_source_unchanged() {
        for (track_index, offset) in [(1, 0), (4, 75 * REDUMP_TEST_SECTOR_SIZE + 16), (0, 15)] {
            let source = TestDir::new();
            let card = TestDir::new();
            cdi(&card.0, 1, "Original menu");
            let mut tracks = redump_test_split_tracks();
            tracks[track_index].2[offset] ^= 0x80;
            let image = redump_test_write(&source.0, &tracks);
            let mut draft = Card::scan(&card.0).unwrap();
            let result = draft
                .import(&[image])
                .and_then(|()| draft.save_with(Path::new("unused"), fake_menu).map(|_| ()));
            assert!(
                result.is_err(),
                "invalid pause or Mode 1 header for track {}",
                track_index + 1
            );
            assert_eq!(
                fs::read_to_string(card.0.join("01/disc.cdi")).unwrap(),
                "Original menu"
            );
            assert!(!card.0.join("02").exists());
            assert!(!card.0.join(CATALOG_NAME).exists());
            redump_test_assert_tracks(&source.0, &tracks, false);
        }
    }

    #[test]
    fn redump_pause_is_checked_again_before_saving() {
        let source = TestDir::new();
        let card = TestDir::new();
        cdi(&card.0, 1, "Original menu");
        let mut tracks = redump_test_basic_tracks();
        let image = redump_test_write(&source.0, &tracks);
        let mut draft = Card::scan(&card.0).unwrap();
        draft.import(&[image]).unwrap();

        tracks[1].2[0] = 1;
        fs::write(source.0.join("source02.bin"), &tracks[1].2).unwrap();
        let err = draft.save_with(Path::new("unused"), fake_menu).unwrap_err();
        assert!(err.contains("audio pause"));
        assert_eq!(
            fs::read_to_string(card.0.join("01/disc.cdi")).unwrap(),
            "Original menu"
        );
        assert!(!card.0.join("02").exists());
        redump_test_assert_tracks(&source.0, &tracks, false);
    }

    #[test]
    fn gdi_import_preserves_shared_tracks_and_offsets() {
        let source = TestDir::new();
        let card = TestDir::new();
        let data = vec![0x55; 3 * 2352];
        fs::write(source.0.join("shared.bin"), &data).unwrap();
        let image = source.0.join("shared.gdi");
        write_text(
            &image,
            "3\n1 0 4 2352 shared.bin 0\n2 1 0 2352 shared.bin 2352\n3 45000 4 2352 shared.bin 4704\n",
        )
        .unwrap();
        let mut draft = Card::scan(&card.0).unwrap();
        draft.import(&[image]).unwrap();
        draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(
            fs::read_to_string(card.0.join("02/disc.gdi")).unwrap(),
            "3\n1 0 4 2352 track01.bin 0\n2 1 0 2352 track01.bin 2352\n3 45000 4 2352 track01.bin 4704\n"
        );
        assert_eq!(fs::read(card.0.join("02/track01.bin")).unwrap(), data);
    }

    #[test]
    fn save_converts_existing_redump_games_and_preserves_metadata() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Another game");
        let folder = root.0.join("04");
        mkdir(&folder).unwrap();
        let tracks = redump_test_split_tracks();
        let descriptor = redump_test_write(&folder, &tracks);
        fs::rename(descriptor, folder.join("disc.gdi")).unwrap();
        write_text(&folder.join("name.txt"), "My custom title").unwrap();
        fs::write(folder.join("folder.txt"), []).unwrap();
        fs::write(folder.join("._source02.bin"), "old track metadata").unwrap();
        fs::write(folder.join("._name.txt"), "name metadata").unwrap();
        mkdir(&folder.join("artwork")).unwrap();
        fs::write(folder.join("artwork/cover.png"), [1, 2, 3]).unwrap();

        let mut draft = Card::scan(&root.0).unwrap();
        draft.games[1].favorite = true;
        draft.games[1].collections = vec!["Arcade".into()];
        draft.games.swap(0, 1);
        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(updated.last_converted, 1);
        assert_eq!(updated.games[0].first_slot(), 2);
        assert_eq!(updated.games[0].title, "My custom title");
        assert!(updated.games[0].favorite);
        assert_eq!(updated.games[0].collections, ["Arcade"]);
        let folder = root.0.join("02");
        let mut normalized = tracks.clone();
        for index in [1, 3] {
            normalized[index].0 += 150;
            normalized[index].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        }
        normalized[3]
            .2
            .extend_from_slice(&tracks[4].2[..75 * REDUMP_TEST_SECTOR_SIZE]);
        normalized[4].0 += 225;
        normalized[4].2.drain(..225 * REDUMP_TEST_SECTOR_SIZE);
        redump_test_assert_tracks(&folder, &normalized, true);
        assert_eq!(
            fs::read_to_string(folder.join("name.txt")).unwrap(),
            "My custom title"
        );
        assert_eq!(fs::metadata(folder.join("folder.txt")).unwrap().len(), 0);
        assert_eq!(
            fs::read(folder.join("artwork/cover.png")).unwrap(),
            [1, 2, 3]
        );
        assert_eq!(
            fs::read_to_string(folder.join("._name.txt")).unwrap(),
            "name metadata"
        );
        assert!(!folder.join("._source02.bin").exists());
        assert!(!root.0.join(".dream-pilot-convert-04").exists());
        assert_eq!(
            fs::read_to_string(root.0.join("03/disc.cdi")).unwrap(),
            "Another game"
        );

        let saved_again = updated.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved_again.last_converted, 0);
        redump_test_assert_tracks(&folder, &normalized, true);
    }

    #[test]
    fn existing_redump_failure_keeps_original_game() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        let folder = root.0.join("02");
        mkdir(&folder).unwrap();
        let tracks = redump_test_basic_tracks();
        let descriptor = redump_test_write(&folder, &tracks);
        fs::rename(descriptor, folder.join("disc.gdi")).unwrap();
        // A non-disc file has the same name as a converted track. The save
        // must fail before replacing the existing directory.
        write_text(&folder.join("track01.bin"), "unrelated data").unwrap();
        let draft = Card::scan(&root.0).unwrap();
        assert!(draft.save_with(Path::new("unused"), fake_menu).is_err());
        assert_eq!(
            fs::read_to_string(root.0.join("01/disc.cdi")).unwrap(),
            "Old menu"
        );
        assert_eq!(
            fs::read_to_string(folder.join("disc.gdi")).unwrap(),
            redump_test_descriptor(&tracks, false)
        );
        assert_eq!(fs::read(folder.join("source02.bin")).unwrap(), tracks[1].2);
        assert_eq!(
            fs::read_to_string(folder.join("track01.bin")).unwrap(),
            "unrelated data"
        );
        assert!(!root.0.join(".dream-pilot-convert-02").exists());
    }

    #[test]
    fn existing_redump_batch_checks_all_retained_games_and_skips_removed_ones() {
        let root = TestDir::new();
        let tracks = redump_test_basic_tracks();
        for slot in [2, 3, 4] {
            let folder = root.0.join(format!("{slot:02}"));
            mkdir(&folder).unwrap();
            fs::rename(
                redump_test_write(&folder, &tracks),
                folder.join("disc.gdi"),
            )
            .unwrap();
        }
        let mut invalid = tracks[1].2.clone();
        invalid[0] = 1;
        fs::write(root.0.join("04/source02.bin"), &invalid).unwrap();
        let mut draft = Card::scan(&root.0).unwrap();
        assert!(draft.save_with(Path::new("unused"), fake_menu).is_err());
        for slot in ["02", "03"] {
            assert_eq!(
                fs::read(root.0.join(slot).join("source02.bin")).unwrap(),
                tracks[1].2
            );
        }

        draft.games.pop();
        let saved = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.last_converted, 2);
        let mut normalized = tracks.clone();
        normalized[1].0 += 150;
        normalized[1].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        for slot in ["02", "03"] {
            redump_test_assert_tracks(&root.0.join(slot), &normalized, true);
        }
        let removed = saved.last_backup.unwrap().join("previous/04");
        assert_eq!(fs::read(removed.join("source02.bin")).unwrap(), invalid);
        assert!(!root.0.join("04").exists());
    }

    #[test]
    fn interrupted_existing_conversion_restores_original_before_commit() {
        let root = TestDir::new();
        let folder = root.0.join("02");
        mkdir(&folder).unwrap();
        let tracks = redump_test_basic_tracks();
        let image = folder.join("disc.gdi");
        fs::rename(redump_test_write(&folder, &tracks), &image).unwrap();
        let stage = root.0.join(".dream-pilot-convert-02");
        mkdir(&stage).unwrap();
        write_text(&stage.join("slot.txt"), "02\n").unwrap();
        let prepared = stage.join("prepared");
        mkdir(&prepared).unwrap();
        write_gdi(&parse_gdi(&image).unwrap(), &prepared, true).unwrap();
        fs::rename(&folder, stage.join("original")).unwrap();
        fs::rename(&prepared, &folder).unwrap();

        Card::scan(&root.0).unwrap();
        assert!(!stage.exists());
        assert_eq!(
            fs::read_to_string(&image).unwrap(),
            redump_test_descriptor(&tracks, false)
        );
        assert_eq!(fs::read(folder.join("source02.bin")).unwrap(), tracks[1].2);
    }

    #[test]
    fn interrupted_existing_conversion_keeps_committed_replacement() {
        let root = TestDir::new();
        let folder = root.0.join("02");
        mkdir(&folder).unwrap();
        let tracks = redump_test_basic_tracks();
        let image = folder.join("disc.gdi");
        fs::rename(redump_test_write(&folder, &tracks), &image).unwrap();
        let stage = root.0.join(".dream-pilot-convert-02");
        mkdir(&stage).unwrap();
        write_text(&stage.join("slot.txt"), "02\n").unwrap();
        let prepared = stage.join("prepared");
        mkdir(&prepared).unwrap();
        write_gdi(&parse_gdi(&image).unwrap(), &prepared, true).unwrap();
        fs::rename(&folder, stage.join("original")).unwrap();
        fs::rename(&prepared, &folder).unwrap();
        write_text(&stage.join("committed.txt"), "complete\n").unwrap();
        Card::scan(&root.0).unwrap();
        assert!(!stage.exists());
        let mut normalized = tracks.clone();
        normalized[1].0 += 150;
        normalized[1].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        redump_test_assert_tracks(&folder, &normalized, true);
    }

    #[test]
    fn extracts_extended_ip_metadata_and_roundtrips_catalog_v2() {
        let mut ip = [b' '; 256];
        ip[0..16].copy_from_slice(b"SEGA SEGAKATANA ");
        ip[0x10..0x20].copy_from_slice(b"SEGA ENTERPRISES");
        ip[0x20..0x2f].copy_from_slice(b"ABCD GD-ROM1/1 ");
        ip[0x30..0x33].copy_from_slice(b"U  ");
        // Non-VGA, WinCE=0, VMU (0x800) + Jump Pack (0x200) + Keyboard (0x4000000) = 0x4000A00
        ip[0x38..0x3f].copy_from_slice(b"4000A00");
        ip[0x40..0x48].copy_from_slice(b"T-9701N ");
        ip[0x4a..0x50].copy_from_slice(b"V1.002");
        ip[0x50..0x58].copy_from_slice(b"19990819");
        ip[0x70..0x76].copy_from_slice(b"MIDWAY");
        ip[0x80..0x8d].copy_from_slice(b"HYDRO THUNDER");

        let meta = ip_meta(&ip).expect("valid IP.BIN");
        assert_eq!(meta.title.as_deref(), Some("HYDRO THUNDER"));
        assert_eq!(meta.product_id.as_deref(), Some("T-9701N"));
        assert_eq!(meta.region.as_deref(), Some("U"));
        assert_eq!(meta.version.as_deref(), Some("V1.002"));
        assert_eq!(meta.release_date.as_deref(), Some("1999-08-19"));
        assert_eq!(meta.maker.as_deref(), Some("MIDWAY"));
        assert_eq!(meta.peripherals, Some(0x0400_0A00));
        assert_eq!(meta.vga, Some(false));
        assert!(!meta.wince);
        assert_eq!(
            peripheral_names(meta.peripherals.unwrap()),
            vec!["VMU", "Jump Pack", "Keyboard"]
        );

        // Set VGA bit (0x10) and WinCE bit (0x01)
        ip[0x38..0x3f].copy_from_slice(b"0000A11");
        let wince_meta = ip_meta(&ip).expect("valid WinCE IP.BIN");
        assert_eq!(wince_meta.vga, Some(true));
        assert!(wince_meta.wince);

        // Verify DREAMPILOT.TOML v2 round-trip via Card::scan + Card::save_with
        let root = TestDir::new();
        let slot_dir = root.0.join("02");
        mkdir(&slot_dir).unwrap();
        let mut raw_sector = vec![0u8; 2352];
        raw_sector[15] = 1;
        // Restore non-VGA IP.BIN into sector
        ip[0x38..0x3f].copy_from_slice(b"4000A00");
        raw_sector[16..16 + 256].copy_from_slice(&ip);
        fs::write(slot_dir.join("disc.cdi"), &raw_sector).unwrap();

        let mut card = Card::scan(&root.0).unwrap();
        assert_eq!(card.games.len(), 1);
        let g = &mut card.games[0];
        assert_eq!(g.title, "HYDRO THUNDER");
        assert_eq!(g.version.as_deref(), Some("V1.002"));
        assert_eq!(g.release_date.as_deref(), Some("1999-08-19"));
        assert_eq!(g.maker.as_deref(), Some("MIDWAY"));
        assert_eq!(g.peripherals, Some(0x0400_0A00));
        assert_eq!(g.vga, Some(false));
        assert!(!g.wince);
        assert_eq!(g.force_vga, None);
        assert_eq!(g.fast_boot, None);
        g.force_vga = Some(true);
        g.fast_boot = Some(true);

        let saved = card.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.games[0].force_vga, Some(true));
        assert_eq!(saved.games[0].fast_boot, Some(true));
        let reloaded = Card::scan(&root.0).unwrap();
        assert_eq!(reloaded.games[0].version.as_deref(), Some("V1.002"));
        assert_eq!(reloaded.games[0].release_date.as_deref(), Some("1999-08-19"));
        assert_eq!(reloaded.games[0].maker.as_deref(), Some("MIDWAY"));
        assert_eq!(reloaded.games[0].peripherals, Some(0x0400_0A00));
        assert_eq!(reloaded.games[0].vga, Some(false));
        assert!(!reloaded.games[0].wince);
        assert_eq!(reloaded.games[0].force_vga, Some(true));
        assert_eq!(reloaded.games[0].fast_boot, Some(true));
    }

    #[test]
    fn replace_disc_swaps_image_in_place_and_preserves_order_and_metadata() {
        let root = TestDir::new();
        let src = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "First Game");
        cdi(&root.0, 3, "Original Middle");
        cdi(&root.0, 4, "Last Game");

        let replacement = src.0.join("patched_middle.cdi");
        write_text(&replacement, "Patched Middle Image").unwrap();

        let mut draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games.len(), 3);
        draft.games[1].title = "Custom Middle Title".into();
        draft.games[1].favorite = true;
        draft.games[1].collections = vec!["Favorites".into(), "RPG".into()];
        draft.games[1].force_vga = Some(false);
        draft.games[1].fast_boot = Some(true);

        draft.replace_disc(1, 0, &replacement).unwrap();
        assert_eq!(draft.games.len(), 3);
        assert_eq!(draft.games[1].first_slot(), 3);
        assert_eq!(draft.games[1].title, "Custom Middle Title");
        assert!(draft.games[1].favorite);
        assert_eq!(draft.games[1].collections, ["Favorites", "RPG"]);
        assert_eq!(draft.games[1].force_vga, Some(false));
        assert_eq!(draft.games[1].fast_boot, Some(true));
        assert!(draft.games[1].discs[0].pending_import().is_some());

        let saved = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.games.len(), 3);
        assert_eq!(saved.games[0].first_slot(), 2);
        assert_eq!(saved.games[1].first_slot(), 3);
        assert_eq!(saved.games[2].first_slot(), 4);
        assert_eq!(saved.games[1].title, "Custom Middle Title");
        assert!(saved.games[1].favorite);
        assert_eq!(saved.games[1].collections, ["Favorites", "RPG"]);
        assert_eq!(saved.games[1].force_vga, Some(false));
        assert_eq!(saved.games[1].fast_boot, Some(true));
        assert!(saved.games[1].discs[0].pending_import().is_none());

        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.cdi")).unwrap(),
            "First Game"
        );
        assert_eq!(
            fs::read_to_string(root.0.join("03/disc.cdi")).unwrap(),
            "Patched Middle Image"
        );
        assert_eq!(
            fs::read_to_string(root.0.join("04/disc.cdi")).unwrap(),
            "Last Game"
        );
        // Old slot 03 image is preserved in recovery backup
        let backup = saved.last_backup.unwrap().join("previous");
        assert_eq!(
            fs::read_to_string(backup.join("03/disc.cdi")).unwrap(),
            "Original Middle"
        );
    }

    #[test]
    fn replace_disc_updates_single_disc_within_multidisc_game() {
        let root = TestDir::new();
        let src = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Disc 1 Original");
        cdi(&root.0, 3, "Disc 2 Original");
        let catalog = r#"
version = 2
[[games]]
title = "Shenmue"
[[games.discs]]
slot = 2
disc = 1
label = "Passport"
[[games.discs]]
slot = 3
disc = 2
label = "Chapter 1"
"#;
        write_text(&root.0.join(CATALOG_NAME), catalog).unwrap();

        let replacement = src.0.join("shenmue_disc2_fixed.cdi");
        write_text(&replacement, "Disc 2 Fixed").unwrap();

        let mut draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games.len(), 1);
        assert_eq!(draft.games[0].discs.len(), 2);

        draft.replace_disc(0, 1, &replacement).unwrap();
        assert!(draft.games[0].discs[0].pending_import().is_none());
        assert!(draft.games[0].discs[1].pending_import().is_some());
        assert_eq!(draft.games[0].discs[1].label, "Chapter 1");

        let saved = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.games.len(), 1);
        assert_eq!(saved.games[0].discs.len(), 2);
        assert_eq!(saved.games[0].discs[0].label, "Passport");
        assert_eq!(saved.games[0].discs[1].label, "Chapter 1");
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.cdi")).unwrap(),
            "Disc 1 Original"
        );
        assert_eq!(
            fs::read_to_string(root.0.join("03/disc.cdi")).unwrap(),
            "Disc 2 Fixed"
        );
    }
}
