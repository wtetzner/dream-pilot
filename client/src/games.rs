use crate::connection::{self, Endpoint};
use crate::{files, read_reply, ConnectionOptions};
use clap::Subcommand;
use std::collections::HashSet;
use std::io::{BufRead, Write};

const MAX_SLOT: u16 = 9999;
const MAX_TITLE_SIZE: usize = 127;
const MAX_CATALOG_SIZE: usize = (MAX_SLOT as usize - 1) * (4 + MAX_TITLE_SIZE);

#[derive(Debug, Subcommand)]
pub(super) enum Command {
    /// List the games on the GDEMU SD card.
    List {
        #[command(flatten)]
        connection: ConnectionOptions,
    },
    /// Launch a game from the GDEMU SD card.
    Launch {
        #[command(flatten)]
        connection: ConnectionOptions,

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
pub(super) struct Game {
    pub slot: u16,
    pub title: String,
    pub favorite: bool,
    pub collections: Vec<String>,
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
            favorite,
            collections,
        });
    }
    Ok(games)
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

pub(super) fn list_detailed(receiver: &mut Endpoint) -> Result<Vec<Game>, String> {
    let mut request = [0; crate::HEADER_SIZE];
    request[..4].copy_from_slice(b"GDM2");
    let input = files::send_request(receiver.connect()?, &request)?;
    match files::read_payload(input, 4 * 1024 * 1024, false) {
        Ok((payload, _)) => parse_catalog_version(&payload, true),
        // Earlier receivers interpret an unknown request as a VMU upload.
        Err(error)
            if error
                == "Unsupported upload protocol. Update the receiver and uploader together." =>
        {
            list_games(receiver)
        }
        Err(error) => Err(error),
    }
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

pub(super) fn launch(receiver: &mut Endpoint, slot: u16) -> Result<String, String> {
    if !(1..=MAX_SLOT).contains(&slot) {
        return Err("expected a GDEMU slot between 1 and 9999".into());
    }
    let input = files::send_request(receiver.connect()?, &launch_request(slot))?;
    read_reply(input)
}

pub(super) fn execute(command: &Command, mut output: impl Write) -> Result<(), String> {
    match command {
        Command::List {
            connection: options,
        } => {
            let mut receiver = connection::select(options)?;
            for game in list_games(&mut receiver)? {
                writeln!(output, "{:02}\t{}", game.slot, game.title)
                    .map_err(|error| format!("writing GDEMU game list: {error}"))?;
            }
        }
        Command::Launch {
            connection: options,
            target,
        } => {
            let mut receiver = connection::select(options)?;
            let slot = match target {
                LaunchTarget::Slot(slot) => *slot,
                LaunchTarget::Title(title) => {
                    resolve_title(&list_games(&mut receiver)?, title)?.slot
                }
            };
            let message = launch(&mut receiver, slot)?;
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
        assert_eq!(parse_catalog(b"\0\x02\0\x01\xff").unwrap()[0].title, "�");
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
