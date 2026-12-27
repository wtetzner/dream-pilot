use crate::artwork;
use crate::connection::{self, Endpoint};
use crate::vmu_ops::PixelImage;
use crate::{files, read_reply, ConnectionOptions};
use clap::{Subcommand, ValueEnum};
use std::collections::HashSet;
use std::io::{BufRead, Write};

const MAX_SLOT: u16 = 9999;
const MAX_TITLE_SIZE: usize = 127;
const MAX_DISCS_PER_GAME: usize = 16;
const MAX_CATALOG_SIZE: usize = (MAX_SLOT as usize - 1) * (4 + MAX_TITLE_SIZE);

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
pub(super) enum CliGameFilter {
    All,
    Favorites,
    #[value(name = "non-vga")]
    NonVga,
    Vga,
    #[value(name = "multi-disc")]
    MultiDisc,
    Wince,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
pub(super) enum CliGameSort {
    Slot,
    Title,
    Date,
    Region,
    #[value(name = "non-vga")]
    NonVga,
    Vga,
}

#[derive(Debug, Subcommand)]
pub(super) enum Command {
    /// List the games on the GDEMU SD card.
    List {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Filter the listed games by metadata.
        #[arg(long, value_enum, default_value_t = CliGameFilter::All)]
        filter: CliGameFilter,

        /// Sort order for the listed games.
        #[arg(long, value_enum, default_value_t = CliGameSort::Slot)]
        sort: CliGameSort,
    },
    /// Launch a game from the GDEMU SD card.
    Launch {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Disc number to launch when targeting a multi-disc game by title (1-16).
        #[arg(long, value_name = "N", value_parser = clap::value_parser!(u8).range(1..=16))]
        disc: Option<u8>,

        /// Force VGA output (patch IP.BIN in RAM) for this launch if a VGA cable is attached.
        #[arg(long, conflicts_with = "no_force_vga")]
        force_vga: bool,

        /// Disable Force VGA for this launch even if enabled on the console or game.
        #[arg(long, conflicts_with = "force_vga")]
        no_force_vga: bool,

        /// Fast boot (skip BIOS swirl and Sega license screen) for this launch.
        #[arg(long, conflicts_with = "no_fast_boot")]
        fast_boot: bool,

        /// Disable Fast Boot (use retail BIOS boot) for this launch even if enabled.
        #[arg(long, conflicts_with = "fast_boot")]
        no_fast_boot: bool,

        /// Numbered SD card slot or exact game title (case-insensitive).
        #[arg(value_name = "SLOT|TITLE", value_parser = LaunchTarget::parse)]
        target: LaunchTarget,
    },
}

#[derive(Debug, PartialEq, Eq, Clone)]
pub(super) enum LaunchTarget {
    Slot(u16),
    Title(String),
}

impl LaunchTarget {
    fn parse(value: &str) -> Result<Self, String> {
        if value.is_empty() {
            return Err("expected a GDEMU slot or game title".into());
        }
        if value.bytes().all(|byte| byte.is_ascii_digit()) {
            let slot = value
                .parse::<u16>()
                .ok()
                .filter(|slot| (1..=MAX_SLOT).contains(slot))
                .ok_or("expected a GDEMU slot between 1 and 9999")?;
            return Ok(Self::Slot(slot));
        }
        if value.trim().is_empty() || value.chars().any(char::is_control) {
            return Err("expected a nonempty game title".into());
        }
        Ok(Self::Title(value.to_owned()))
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct GameDisc {
    pub slot: u16,
    pub disc: u8,
    pub label: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct Game {
    pub slot: u16,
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
    pub has_cover: bool,
    pub collections: Vec<String>,
    pub discs: Vec<GameDisc>,
}

impl Game {
    pub(super) fn is_multidisc(&self) -> bool {
        self.discs.len() > 1
    }

    pub(super) fn slot_range_label(&self) -> String {
        if self.discs.len() > 1 {
            let first = self.discs.first().map_or(self.slot, |d| d.slot);
            let last = self.discs.last().map_or(self.slot, |d| d.slot);
            format!("{first:02}–{last:02}")
        } else {
            format!("{:02}", self.slot)
        }
    }

    pub(super) fn disc_slot(&self, disc_number: u8) -> Option<u16> {
        self.discs
            .iter()
            .find(|d| d.disc == disc_number)
            .or_else(|| self.discs.get(disc_number.checked_sub(1)? as usize))
            .map(|d| d.slot)
    }
}

fn take_text(input: &mut &[u8]) -> Result<String, String> {
    let [size_hi, size_lo, rest @ ..] = *input else {
        return Err("Dreamcast returned an incomplete GDEMU catalog string".into());
    };
    let size = usize::from(u16::from_be_bytes([*size_hi, *size_lo]));
    if !(1..=MAX_TITLE_SIZE).contains(&size) || size > rest.len() {
        return Err("Dreamcast returned an invalid GDEMU catalog string length".into());
    }
    let (text, remaining) = rest.split_at(size);
    // Catalogs from older card managers may contain names in legacy encodings.
    let text = String::from_utf8_lossy(text);
    if text.trim().is_empty() || text.chars().any(char::is_control) {
        return Err("Dreamcast returned an invalid GDEMU catalog string".into());
    }
    *input = remaining;
    Ok(text.into_owned())
}

fn take_optional_text(input: &mut &[u8], max_len: usize) -> Result<Option<String>, String> {
    let [size_hi, size_lo, rest @ ..] = *input else {
        return Err("Dreamcast returned an incomplete GDEMU catalog string".into());
    };
    let size = usize::from(u16::from_be_bytes([*size_hi, *size_lo]));
    if size > max_len || size > rest.len() {
        return Err("Dreamcast returned an invalid GDEMU catalog string length".into());
    }
    let (text, remaining) = rest.split_at(size);
    *input = remaining;
    if size == 0 {
        return Ok(None);
    }
    let text = String::from_utf8_lossy(text);
    if text.chars().any(char::is_control) {
        return Err("Dreamcast returned an invalid GDEMU catalog string".into());
    }
    let trimmed = text.trim();
    Ok((!trimmed.is_empty()).then(|| trimmed.to_owned()))
}

fn parse_catalog_version(mut payload: &[u8], metadata: bool) -> Result<Vec<Game>, String> {
    let mut games = Vec::new();
    let mut slots = HashSet::new();
    while !payload.is_empty() {
        let [slot_hi, slot_lo, rest @ ..] = payload else {
            return Err("Dreamcast returned an incomplete GDEMU catalog entry".into());
        };
        let slot = u16::from_be_bytes([*slot_hi, *slot_lo]);
        if !(2..=MAX_SLOT).contains(&slot) || !slots.insert(slot) {
            return Err("Dreamcast returned an invalid or duplicate GDEMU slot".into());
        }
        payload = rest;
        let title = take_text(&mut payload)?;
        let mut favorite = false;
        let mut collections = Vec::new();
        if metadata {
            let [flag, hi, lo, rest @ ..] = payload else {
                return Err("Dreamcast returned incomplete GDEMU game metadata".into());
            };
            if *flag > 1 {
                return Err("Dreamcast returned an invalid favorite flag".into());
            }
            favorite = *flag == 1;
            let count = u16::from_be_bytes([*hi, *lo]);
            payload = rest;
            for _ in 0..count {
                collections.push(take_text(&mut payload)?);
            }
        }
        games.push(Game {
            slot,
            title,
            product_id: None,
            region: None,
            version: None,
            release_date: None,
            maker: None,
            peripherals: None,
            vga: None,
            wince: false,
            force_vga: None,
            fast_boot: None,
            favorite,
            has_cover: false,
            collections,
            discs: vec![GameDisc {
                slot,
                disc: 1,
                label: "Disc 1".into(),
            }],
        });
    }
    Ok(games)
}

fn parse_catalog_grouped(mut payload: &[u8], version: u8) -> Result<Vec<Game>, String> {
    let mut games = Vec::new();
    let mut slots = HashSet::new();
    while !payload.is_empty() {
        let title = take_text(&mut payload)?;
        let product_id = take_optional_text(&mut payload, 15)?;
        let region = take_optional_text(&mut payload, 7)?;
        let (version_str, release_date, maker, peripherals) = if version >= 4 {
            let ver = take_optional_text(&mut payload, 15)?;
            let release_date = take_optional_text(&mut payload, 15)?;
            let maker = take_optional_text(&mut payload, 31)?;
            let [p0, p1, p2, p3, rest @ ..] = payload else {
                return Err("Dreamcast returned incomplete GDEMU v4 peripherals".into());
            };
            let raw = u32::from_be_bytes([*p0, *p1, *p2, *p3]);
            payload = rest;
            let periph = (raw != u32::MAX).then_some(raw);
            (ver, release_date, maker, periph)
        } else {
            (None, None, None, None)
        };
        let [flags, rest @ ..] = payload else {
            return Err("Dreamcast returned incomplete GDEMU game metadata".into());
        };
        payload = rest;
        let fast_boot = if version >= 5 {
            let [flags2, rest @ ..] = payload else {
                return Err("Dreamcast returned incomplete GDEMU v5 game metadata".into());
            };
            payload = rest;
            match *flags2 & 3 {
                1 => Some(false),
                2 => Some(true),
                _ => None,
            }
        } else {
            None
        };
        let [col_hi, col_lo, rest @ ..] = payload else {
            return Err("Dreamcast returned incomplete GDEMU game metadata".into());
        };
        let favorite = (*flags & 1) != 0;
        let has_cover = (*flags & 2) != 0;
        let (vga, wince, force_vga) = if version >= 4 {
            let vga = match (*flags >> 2) & 3 {
                1 => Some(false),
                2 => Some(true),
                _ => peripherals.map(|p| (p & crate::card::PERIPH_VGA) != 0),
            };
            let wince = (*flags & 16) != 0;
            let force_vga = match (*flags >> 5) & 3 {
                1 => Some(false),
                2 => Some(true),
                _ => None,
            };
            (vga, wince, force_vga)
        } else {
            (None, false, None)
        };
        let col_count = u16::from_be_bytes([*col_hi, *col_lo]);
        payload = rest;
        let mut collections = Vec::with_capacity(col_count as usize);
        for _ in 0..col_count {
            collections.push(take_text(&mut payload)?);
        }
        let [disc_count, rest @ ..] = payload else {
            return Err("Dreamcast returned incomplete GDEMU disc count".into());
        };
        let disc_count = *disc_count as usize;
        if !(1..=MAX_DISCS_PER_GAME).contains(&disc_count) {
            return Err("Dreamcast returned an invalid GDEMU disc count".into());
        }
        payload = rest;
        let mut discs = Vec::with_capacity(disc_count);
        for i in 0..disc_count {
            let [s_hi, s_lo, disc_num, rest @ ..] = payload else {
                return Err("Dreamcast returned an incomplete GDEMU disc entry".into());
            };
            let slot = u16::from_be_bytes([*s_hi, *s_lo]);
            if !(2..=MAX_SLOT).contains(&slot) || !slots.insert(slot) {
                return Err("Dreamcast returned an invalid or duplicate GDEMU slot".into());
            }
            payload = rest;
            let disc = if *disc_num >= 1 {
                *disc_num
            } else {
                (i + 1) as u8
            };
            let label = take_optional_text(&mut payload, 31)?
                .unwrap_or_else(|| format!("Disc {disc}"));
            discs.push(GameDisc { slot, disc, label });
        }
        let first_slot = discs[0].slot;
        games.push(Game {
            slot: first_slot,
            title,
            product_id,
            region,
            version: version_str,
            release_date,
            maker,
            peripherals,
            vga,
            wince,
            force_vga,
            fast_boot,
            favorite,
            has_cover,
            collections,
            discs,
        });
    }
    Ok(games)
}

#[cfg(test)]
fn parse_catalog_v3(payload: &[u8]) -> Result<Vec<Game>, String> {
    parse_catalog_grouped(payload, 3)
}

fn parse_catalog_v4(payload: &[u8]) -> Result<Vec<Game>, String> {
    parse_catalog_grouped(payload, 4)
}

fn parse_catalog_v5(payload: &[u8]) -> Result<Vec<Game>, String> {
    parse_catalog_grouped(payload, 5)
}

fn parse_catalog(payload: &[u8]) -> Result<Vec<Game>, String> {
    parse_catalog_version(payload, false)
}

fn read_catalog(input: impl BufRead) -> Result<Vec<Game>, String> {
    let (payload, _) = files::read_payload(input, MAX_CATALOG_SIZE, false)?;
    parse_catalog(&payload)
}

pub(super) fn list_games(receiver: &mut Endpoint) -> Result<Vec<Game>, String> {
    let input = files::send_request(receiver.connect()?, b"GDML")?;
    read_catalog(input)
}

fn is_legacy_unsupported(error: &str) -> bool {
    error == "Unsupported upload protocol. Update the receiver and uploader together."
}

fn list_v2(receiver: &mut Endpoint) -> Result<Vec<Game>, String> {
    let mut request = [0; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDM2");
    let input = files::send_request(receiver.connect()?, &request)?;
    match files::read_payload(input, 4 * 1024 * 1024, false) {
        Ok((payload, _)) => parse_catalog_version(&payload, true),
        Err(error) if is_legacy_unsupported(&error) => list_games(receiver),
        Err(error) => Err(error),
    }
}

fn list_v3(receiver: &mut Endpoint) -> Result<Vec<Game>, String> {
    let mut request = [0; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDM3");
    let input = files::send_request(receiver.connect()?, &request)?;
    match files::read_payload(input, 4 * 1024 * 1024, false) {
        Ok((payload, _)) => parse_catalog_grouped(&payload, 3),
        Err(error) if is_legacy_unsupported(&error) => list_v2(receiver),
        Err(error) => Err(error),
    }
}

fn list_v4(receiver: &mut Endpoint) -> Result<Vec<Game>, String> {
    let mut request = [0; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDM4");
    let input = files::send_request(receiver.connect()?, &request)?;
    match files::read_payload(input, 4 * 1024 * 1024, false) {
        Ok((payload, _)) => parse_catalog_v4(&payload),
        // Earlier receivers interpret an unknown padded tag as a VMU upload.
        Err(error) if is_legacy_unsupported(&error) => list_v3(receiver),
        Err(error) => Err(error),
    }
}

pub(super) fn list_detailed(receiver: &mut Endpoint) -> Result<Vec<Game>, String> {
    let mut request = [0; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDM5");
    let input = files::send_request(receiver.connect()?, &request)?;
    match files::read_payload(input, 4 * 1024 * 1024, false) {
        Ok((payload, _)) => parse_catalog_v5(&payload),
        Err(error) if is_legacy_unsupported(&error) => list_v4(receiver),
        Err(error) => Err(error),
    }
}

fn cover_request(game_index: u16) -> [u8; crate::HEADER_SIZE] {
    let mut request = [0; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDMA");
    request[4..6].copy_from_slice(&game_index.to_be_bytes());
    request
}

pub(super) fn fetch_cover(
    receiver: &mut Endpoint,
    game_index: usize,
) -> Result<PixelImage, String> {
    let index = u16::try_from(game_index).map_err(|_| "Invalid GDEMU game index".to_string())?;
    let input = files::send_request(receiver.connect()?, &cover_request(index))?;
    let (payload, _) = files::read_payload(input, artwork::COVER_VQ_BYTES, false)?;
    artwork::decode_vq_cover(&payload)
        .ok_or_else(|| "Dreamcast returned an invalid cover art payload".into())
}

fn resolve_title<'a>(games: &'a [Game], title: &str) -> Result<&'a Game, String> {
    let normalized = title.to_lowercase();
    let matches: Vec<_> = games
        .iter()
        .filter(|game| game.title.to_lowercase() == normalized)
        .collect();
    match matches.as_slice() {
        [] => Err(format!("no GDEMU game named {title:?} in the catalog")),
        [game] => Ok(*game),
        _ => {
            let slots = matches
                .iter()
                .map(|game| format!("{:02}", game.slot))
                .collect::<Vec<_>>()
                .join(", ");
            Err(format!(
                "multiple GDEMU games named {title:?} (slots {slots}). Specify a numeric slot."
            ))
        }
    }
}

fn launch_request(slot: u16) -> [u8; 6] {
    let mut request = *b"GDMB\0\0";
    request[4..].copy_from_slice(&slot.to_be_bytes());
    request
}

fn launch_ext_request(
    slot: u16,
    vga_override: Option<bool>,
    fast_boot_override: Option<bool>,
) -> [u8; crate::HEADER_SIZE] {
    let mut request = [0u8; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDMX");
    request[4..6].copy_from_slice(&slot.to_be_bytes());
    request[6] = match vga_override {
        None => 0,
        Some(false) => 1,
        Some(true) => 2,
    };
    request[7] = match fast_boot_override {
        None => 0,
        Some(false) => 1,
        Some(true) => 2,
    };
    request
}

pub(super) fn launch_with_options(
    receiver: &mut Endpoint,
    slot: u16,
    vga_override: Option<bool>,
    fast_boot_override: Option<bool>,
) -> Result<String, String> {
    if !(1..=MAX_SLOT).contains(&slot) {
        return Err("expected a GDEMU slot between 1 and 9999".into());
    }
    if vga_override.is_some() || fast_boot_override.is_some() {
        let input = files::send_request(
            receiver.connect()?,
            &launch_ext_request(slot, vga_override, fast_boot_override),
        )?;
        return match read_reply(input) {
            Ok(msg) => Ok(msg),
            Err(error) if is_legacy_unsupported(&error) => Err(
                "This Dreamcast receiver does not support launch option overrides. Update the receiver.".into(),
            ),
            Err(error) => Err(error),
        };
    }
    let input = files::send_request(receiver.connect()?, &launch_request(slot))?;
    read_reply(input)
}

pub(super) fn execute(command: &Command, mut output: impl Write) -> Result<(), String> {
    match command {
        Command::List {
            connection: options,
            filter,
            sort,
        } => {
            let mut receiver = connection::select(options)?;
            let mut games: Vec<Game> = list_detailed(&mut receiver)?
                .into_iter()
                .filter(|g| match filter {
                    CliGameFilter::All => true,
                    CliGameFilter::Favorites => g.favorite,
                    CliGameFilter::NonVga => g.vga == Some(false),
                    CliGameFilter::Vga => g.vga == Some(true),
                    CliGameFilter::MultiDisc => g.is_multidisc(),
                    CliGameFilter::Wince => g.wince,
                })
                .collect();
            match sort {
                CliGameSort::Slot => games.sort_by_key(|g| g.slot),
                CliGameSort::Title => games.sort_by(|a, b| {
                    a.title
                        .to_lowercase()
                        .cmp(&b.title.to_lowercase())
                        .then_with(|| a.slot.cmp(&b.slot))
                }),
                CliGameSort::Date => games.sort_by(|a, b| {
                    a.release_date
                        .is_none()
                        .cmp(&b.release_date.is_none())
                        .then_with(|| a.release_date.cmp(&b.release_date))
                        .then_with(|| a.title.to_lowercase().cmp(&b.title.to_lowercase()))
                }),
                CliGameSort::Region => games.sort_by(|a, b| {
                    a.region
                        .is_none()
                        .cmp(&b.region.is_none())
                        .then_with(|| a.region.cmp(&b.region))
                        .then_with(|| a.title.to_lowercase().cmp(&b.title.to_lowercase()))
                }),
                CliGameSort::NonVga => games.sort_by(|a, b| {
                    let rank = |v: Option<bool>| match v {
                        Some(false) => 0u8,
                        Some(true) => 1u8,
                        None => 2u8,
                    };
                    rank(a.vga)
                        .cmp(&rank(b.vga))
                        .then_with(|| a.title.to_lowercase().cmp(&b.title.to_lowercase()))
                }),
                CliGameSort::Vga => games.sort_by(|a, b| {
                    let rank = |v: Option<bool>| match v {
                        Some(true) => 0u8,
                        Some(false) => 1u8,
                        None => 2u8,
                    };
                    rank(a.vga)
                        .cmp(&rank(b.vga))
                        .then_with(|| a.title.to_lowercase().cmp(&b.title.to_lowercase()))
                }),
            }
            for game in games {
                let mut tags = Vec::new();
                if let Some(region) = &game.region {
                    tags.push(region.clone());
                }
                if let Some(date) = &game.release_date {
                    tags.push(date.chars().take(4).collect());
                }
                if game.wince {
                    tags.push("WinCE".into());
                }
                match game.vga {
                    Some(false) => tags.push("No VGA".into()),
                    Some(true) => tags.push("VGA".into()),
                    None => {}
                }
                if game.is_multidisc() {
                    let disc_slots = game
                        .discs
                        .iter()
                        .map(|d| format!("{:02}", d.slot))
                        .collect::<Vec<_>>()
                        .join(", ");
                    tags.push(format!("{} discs: {}", game.discs.len(), disc_slots));
                }
                if tags.is_empty() {
                    writeln!(output, "{}\t{}", game.slot_range_label(), game.title)
                        .map_err(|error| format!("writing GDEMU game list: {error}"))?;
                } else {
                    writeln!(
                        output,
                        "{}\t{} [{}]",
                        game.slot_range_label(),
                        game.title,
                        tags.join(" | ")
                    )
                    .map_err(|error| format!("writing GDEMU game list: {error}"))?;
                }
            }
        }
        Command::Launch {
            connection: options,
            disc,
            force_vga,
            no_force_vga,
            fast_boot,
            no_fast_boot,
            target,
        } => {
            let mut receiver = connection::select(options)?;
            let slot = match target {
                LaunchTarget::Slot(slot) => {
                    if disc.is_some() {
                        return Err(
                            "--disc can only be used when launching by game title".into()
                        );
                    }
                    *slot
                }
                LaunchTarget::Title(title) => {
                    let games = list_detailed(&mut receiver)?;
                    let game = resolve_title(&games, title)?;
                    if let Some(disc_num) = *disc {
                        game.disc_slot(disc_num).ok_or_else(|| {
                            format!(
                                "{} has {} disc(s); disc {disc_num} was not found",
                                game.title,
                                game.discs.len()
                            )
                        })?
                    } else {
                        game.slot
                    }
                }
            };
            let vga_override = if *force_vga {
                Some(true)
            } else if *no_force_vga {
                Some(false)
            } else {
                None
            };
            let fast_boot_override = if *fast_boot {
                Some(true)
            } else if *no_fast_boot {
                Some(false)
            } else {
                None
            };
            let message = launch_with_options(&mut receiver, slot, vga_override, fast_boot_override)?;
            writeln!(output, "{message}")
                .map_err(|error| format!("writing launch status: {error}"))?;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::crc32;

    #[test]
    fn catalog_validates_entries_and_exact_response() {
        let title = "Café";
        let mut payload = b"\0\x02\0\x05".to_vec();
        payload.extend_from_slice(title.as_bytes());
        payload.extend_from_slice(b"\0\x04\0\x04Game");
        let mut response = format!("OK {} {:08x}\n", payload.len(), crc32(&payload)).into_bytes();
        response.extend_from_slice(&payload);
        let games = read_catalog(&response[..]).unwrap();
        assert_eq!(games[0].slot, 2);
        assert_eq!(games[0].title, title);
        assert_eq!(games[1].slot, 4);
        assert_eq!(games[1].title, "Game");
        assert!(read_catalog(&b"OK 0 00000000\n"[..]).unwrap().is_empty());
        assert_eq!(parse_catalog(b"\0\x02\0\x01\xff").unwrap()[0].title, "\u{FFFD}");
        assert!(read_catalog(&response[..response.len() - 1]).is_err());
        *response.last_mut().unwrap() ^= 1;
        assert!(read_catalog(&response[..]).is_err());
        response.push(0);
        assert!(read_catalog(&response[..]).is_err());
        for invalid in [
            &b"\0\x02"[..],
            &b"\0\x01\0\x01A"[..],
            &b"\x27\x10\0\x01A"[..],
            &b"\0\x02\0\0"[..],
            &b"\0\x02\0\x02A"[..],
            &b"\0\x02\0\x01\n"[..],
            &b"\0\x02\0\x01A\0\x02\0\x01B"[..],
        ] {
            assert!(parse_catalog(invalid).is_err(), "accepted {invalid:?}");
        }
    }

    #[test]
    fn detailed_catalog_preserves_metadata() {
        let payload = b"\0\x02\0\x04Game\x01\0\x02\0\x06Arcade\0\x04RPGs";
        let games = parse_catalog_version(payload, true).unwrap();
        assert!(games[0].favorite);
        assert_eq!(games[0].collections, ["Arcade", "RPGs"]);
        assert!(parse_catalog_version(&payload[..payload.len() - 1], true).is_err());
        let mut invalid = payload.to_vec();
        invalid[8] = 2;
        assert!(parse_catalog_version(&invalid, true).is_err());
    }

    #[test]
    fn v3_catalog_parses_multidisc_metadata_and_cover_flags() {
        let mut payload = Vec::new();
        let push_str = |buf: &mut Vec<u8>, s: &str| {
            buf.extend_from_slice(&(s.len() as u16).to_be_bytes());
            buf.extend_from_slice(s.as_bytes());
        };
        push_str(&mut payload, "Shenmue");
        push_str(&mut payload, "MK-51059");
        push_str(&mut payload, "U");
        payload.push(0x03); // favorite + has_cover
        payload.extend_from_slice(&1u16.to_be_bytes());
        push_str(&mut payload, "Adventure");
        payload.push(2); // 2 discs
        payload.extend_from_slice(&3u16.to_be_bytes());
        payload.push(1);
        push_str(&mut payload, "Disc 1");
        payload.extend_from_slice(&4u16.to_be_bytes());
        payload.push(2);
        push_str(&mut payload, "Passport");

        let games = parse_catalog_v3(&payload).unwrap();
        assert_eq!(games.len(), 1);
        assert_eq!(games[0].slot, 3);
        assert_eq!(games[0].product_id.as_deref(), Some("MK-51059"));
        assert_eq!(games[0].region.as_deref(), Some("U"));
        assert!(games[0].favorite);
        assert!(games[0].has_cover);
        assert_eq!(games[0].collections, ["Adventure"]);
        assert_eq!(games[0].discs.len(), 2);
        assert_eq!(games[0].disc_slot(2), Some(4));
        assert_eq!(games[0].discs[1].label, "Passport");
        assert_eq!(games[0].slot_range_label(), "03–04");

        let req = cover_request(7);
        assert_eq!(&req[..6], b"GDMA\0\x07");
        assert!(req[6..].iter().all(|&b| b == 0));
    }

    #[test]
    fn v4_catalog_parses_extended_metadata_and_launch_ext() {
        let mut payload = Vec::new();
        let push_str = |buf: &mut Vec<u8>, s: &str| {
            buf.extend_from_slice(&(s.len() as u16).to_be_bytes());
            buf.extend_from_slice(s.as_bytes());
        };
        push_str(&mut payload, "Hydro Thunder");
        push_str(&mut payload, "T-9701N");
        push_str(&mut payload, "U");
        push_str(&mut payload, "V1.002");
        push_str(&mut payload, "1999-08-19");
        push_str(&mut payload, "MIDWAY");
        payload.extend_from_slice(&0x0000_0a00u32.to_be_bytes());
        // flags: favorite(1) | has_cover(2) | vga=NO(1 << 2) | wince(0) | force_vga=ON(2 << 5)
        payload.push(1 | 2 | (1 << 2) | (2 << 5));
        payload.extend_from_slice(&1u16.to_be_bytes());
        push_str(&mut payload, "Racing");
        payload.push(1);
        payload.extend_from_slice(&5u16.to_be_bytes());
        payload.push(1);
        push_str(&mut payload, "Disc 1");

        let games = parse_catalog_v4(&payload).unwrap();
        assert_eq!(games.len(), 1);
        let g = &games[0];
        assert_eq!(g.slot, 5);
        assert_eq!(g.title, "Hydro Thunder");
        assert_eq!(g.version.as_deref(), Some("V1.002"));
        assert_eq!(g.release_date.as_deref(), Some("1999-08-19"));
        assert_eq!(g.maker.as_deref(), Some("MIDWAY"));
        assert_eq!(g.peripherals, Some(0x0000_0a00));
        assert_eq!(g.vga, Some(false));
        assert!(!g.wince);
        assert_eq!(g.force_vga, Some(true));
        assert_eq!(g.fast_boot, None);
        assert!(g.favorite && g.has_cover);

        // V5 adds flags2 byte (fast_boot = ON -> 2) right after flags.
        let mut v5_payload = Vec::new();
        push_str(&mut v5_payload, "Hydro Thunder");
        push_str(&mut v5_payload, "T-9701N");
        push_str(&mut v5_payload, "U");
        push_str(&mut v5_payload, "V1.002");
        push_str(&mut v5_payload, "1999-08-19");
        push_str(&mut v5_payload, "MIDWAY");
        v5_payload.extend_from_slice(&0x0000_0a00u32.to_be_bytes());
        v5_payload.push(1 | 2 | (1 << 2) | (2 << 5));
        v5_payload.push(2); // fast_boot = ON
        v5_payload.extend_from_slice(&0u16.to_be_bytes());
        v5_payload.push(1);
        v5_payload.extend_from_slice(&5u16.to_be_bytes());
        v5_payload.push(1);
        push_str(&mut v5_payload, "Disc 1");
        let v5_games = parse_catalog_v5(&v5_payload).unwrap();
        assert_eq!(v5_games[0].fast_boot, Some(true));

        let ext = launch_ext_request(5, Some(true), None);
        assert_eq!(&ext[..8], b"GDMX\0\x05\x02\0");
        assert!(ext[8..].iter().all(|&b| b == 0));
        let ext_off = launch_ext_request(5, Some(false), Some(true));
        assert_eq!(&ext_off[..8], b"GDMX\0\x05\x01\x02");
        let ext_fast_only = launch_ext_request(5, None, Some(false));
        assert_eq!(&ext_fast_only[..8], b"GDMX\0\x05\0\x01");
    }

    #[test]
    fn launches_numeric_slots_or_resolves_unique_titles() {
        assert_eq!(LaunchTarget::parse("0004").unwrap(), LaunchTarget::Slot(4));
        assert_eq!(LaunchTarget::parse("1").unwrap(), LaunchTarget::Slot(1));
        assert_eq!(
            LaunchTarget::parse("9999").unwrap(),
            LaunchTarget::Slot(9999)
        );
        for invalid in ["0", "10000", "999999999", "", "  ", "\n"] {
            assert!(
                LaunchTarget::parse(invalid).is_err(),
                "accepted {invalid:?}"
            );
        }
        assert_eq!(&launch_request(256), b"GDMB\x01\0");
        let games = parse_catalog(b"\0\x02\0\x04Game\0\x04\0\x04GAME\0\x06\0\x06Unique").unwrap();
        assert_eq!(resolve_title(&games, "unique").unwrap().slot, 6);
        assert!(resolve_title(&games, "game")
            .unwrap_err()
            .contains("02, 04"));
        assert!(resolve_title(&games, "missing").is_err());
        assert!(resolve_title(&games, "Uni").is_err());
    }
}
