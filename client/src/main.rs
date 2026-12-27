mod artwork;
mod card;
mod connection;
mod desktop;
mod discovery;
mod files;
mod games;
mod gui;
mod menu_image;
mod serial;
mod system;
mod timezone;
mod vmu_icon;
mod vmu_ops;

use clap::builder::{NonEmptyStringValueParser, OsStringValueParser, TypedValueParser};
use clap::error::ErrorKind;
use clap::{Args, CommandFactory, Parser, Subcommand, ValueEnum};
use std::ffi::{OsStr, OsString};
use std::fmt;
use std::fs::File;
use std::io::{self, BufRead, BufReader, IsTerminal, Read, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Duration;

use connection::{Endpoint, Link};

const DEFAULT_PORT: u16 = 17421;
const PROTOCOL_VERSION: u8 = 2;
const HEADER_SIZE: usize = 28;
const CONNECT_TIMEOUT: Duration = Duration::from_secs(20);
const TRANSFER_TIMEOUT: Duration = Duration::from_secs(180);
const BLOCK_SIZE: usize = 512;
const MAX_GAME_SIZE: usize = 128 * BLOCK_SIZE;
const MAX_FILE_SIZE: usize = 254 * BLOCK_SIZE;
const MAX_REPLY_SIZE: usize = 512;
const MAX_VMUS: usize = 8;

/// Transfer VMU files and launch games from a Dreamcast GDEMU.
///
/// Run without arguments to open the desktop client.
#[derive(Debug, Parser)]
#[command(arg_required_else_help = true)]
struct Cli {
    #[command(subcommand)]
    transfer: Transfer,
}

#[derive(Debug, Args)]
struct ConnectionOptions {
    /// Connect directly to a Dreamcast IPv4 address or hostname.
    ///
    /// With neither --host nor --serial, discover receivers over the network and USB serial.
    #[arg(long, value_name = "HOST", value_parser = NonEmptyStringValueParser::new())]
    host: Option<String>,

    /// Connect directly to a USB serial device, such as /dev/cu.usbserial-123 or COM3.
    #[arg(long, value_name = "DEVICE", value_parser = NonEmptyStringValueParser::new(),
        conflicts_with_all = ["host", "port"])]
    serial: Option<String>,

    /// Discovery and transfer network port.
    #[arg(long, default_value_t = DEFAULT_PORT, value_parser = clap::value_parser!(u16).range(1..))]
    port: u16,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum CheckpointSetting {
    /// Keep the BIOS checkpoint in sync with the Dreamcast clock.
    On,
    /// Leave the BIOS clock checkpoint unchanged.
    Off,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum ClockSyncSetting {
    /// Synchronize the Dreamcast clock automatically using NTP.
    Ntp,
    /// Keep the Dreamcast clock in manual mode without NTP updates.
    Manual,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum AudioSetting {
    Stereo,
    Mono,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, ValueEnum)]
enum ToggleSetting {
    On,
    Off,
}

#[derive(Debug, Args)]
struct DestConnectionOptions {
    /// Destination Dreamcast IPv4 address or hostname for cross-console copy/move.
    #[arg(long, value_name = "HOST", value_parser = NonEmptyStringValueParser::new())]
    dest_host: Option<String>,

    /// Destination USB serial device for cross-console copy/move.
    #[arg(long, value_name = "DEVICE", value_parser = NonEmptyStringValueParser::new(),
        conflicts_with_all = ["dest_host", "dest_port"])]
    dest_serial: Option<String>,

    /// Destination network port for cross-console copy/move.
    #[arg(long, default_value_t = DEFAULT_PORT, value_parser = clap::value_parser!(u16).range(1..))]
    dest_port: u16,
}

impl DestConnectionOptions {
    fn endpoint(&self) -> Option<Endpoint> {
        if let Some(host) = &self.dest_host {
            return Some(Endpoint::Host(host.clone(), self.dest_port));
        }
        if let Some(path) = &self.dest_serial {
            return Some(Endpoint::Serial {
                path: path.clone(),
                id: None,
            });
        }
        None
    }
}

#[derive(Debug, Subcommand)]
enum SystemCommand {
    /// Exit DreamPilot and return to the Dreamcast's built-in BIOS menu.
    ExitBios {
        #[command(flatten)]
        connection: ConnectionOptions,
    },
}

#[derive(Debug, Subcommand)]
enum Transfer {
    /// Upload VMS games or data files.
    #[command(
        after_help = "Append :SLOT (A1 through D2) to select a VMU. With several files, paths without a suffix are assigned to the remaining occupied slots in order."
    )]
    Push {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Replace the installed game or a matching data file (default).
        #[arg(long, overrides_with = "no_replace")]
        replace: bool,

        /// Fail if the VMU already has a game or matching data file.
        #[arg(long, overrides_with = "replace")]
        no_replace: bool,

        /// Install as a data file.
        #[arg(long)]
        data: bool,

        /// Override the on-card filename for a single upload.
        #[arg(long, value_parser = parse_upload_name)]
        name: Option<String>,

        /// Local VMS files to upload.
        #[arg(required = true, num_args = 1..=MAX_VMUS, value_name = "FILE.vms[:SLOT]",
            value_parser = OsStringValueParser::new().try_map(FileTarget::parse))]
        files: Vec<FileTarget>,
    },
    /// Download complete VMS games or data files.
    #[command(
        after_help = "Append :SLOT (A1 through D2) to select a VMU. With several files, paths without a suffix are assigned to the remaining occupied slots in order. Omit the output path to use the on-card filename."
    )]
    Pull {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Select the on-card filename to download. Omit to download the installed game.
        #[arg(long, value_name = "NAME", value_parser = files::parse_text_name, conflicts_with = "name_hex")]
        name: Option<[u8; files::NAME_SIZE]>,

        /// Select a file by its 12-byte on-card filename in hexadecimal.
        #[arg(long, value_name = "HEX", value_parser = files::parse_hex_name)]
        name_hex: Option<[u8; files::NAME_SIZE]>,

        /// Local destinations for the downloaded files.
        #[arg(num_args = 1..=MAX_VMUS, value_name = "OUTPUT.vms[:SLOT]",
            value_parser = OsStringValueParser::new().try_map(FileTarget::parse))]
        files: Vec<FileTarget>,
    },
    /// List files on a VMU.
    List {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Show block capacity, copy protection, and modification timestamps.
        #[arg(short, long)]
        long: bool,

        /// VMU slot, A1 through D2. Omit for automatic selection.
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        slot: Option<Slot>,
    },
    /// Inspect a VMU file's VMS header, descriptions, and artwork metadata.
    Inspect {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Select the on-card filename to inspect. Omit to inspect the installed game.
        #[arg(long, value_name = "NAME", value_parser = files::parse_text_name, conflicts_with = "name_hex")]
        name: Option<[u8; files::NAME_SIZE]>,

        /// Select a file by its 12-byte on-card filename in hexadecimal.
        #[arg(long, value_name = "HEX", value_parser = files::parse_hex_name)]
        name_hex: Option<[u8; files::NAME_SIZE]>,

        /// VMU slot, A1 through D2. Omit for automatic selection.
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        slot: Option<Slot>,
    },
    /// Copy VMU files between slots on the same Dreamcast or across two Dreamcasts.
    Copy {
        #[command(flatten)]
        connection: ConnectionOptions,

        #[command(flatten)]
        destination_connection: DestConnectionOptions,

        /// Copy every file from the source VMU.
        #[arg(long, conflicts_with_all = ["name", "name_hex"])]
        all: bool,

        /// Replace matching files on the destination VMU.
        #[arg(long)]
        replace: bool,

        /// On-card filename(s) to copy. Repeat to select multiple files.
        #[arg(long, value_name = "NAME", value_parser = files::parse_text_name)]
        name: Vec<[u8; files::NAME_SIZE]>,

        /// On-card filename(s) in 24-digit hexadecimal. Repeat to select multiple files.
        #[arg(long, value_name = "HEX", value_parser = files::parse_hex_name)]
        name_hex: Vec<[u8; files::NAME_SIZE]>,

        /// Source VMU slot (A1 through D2).
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        source: Slot,

        /// Destination VMU slot (A1 through D2).
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        destination: Slot,
    },
    /// Move VMU files between slots on the same Dreamcast or across two Dreamcasts.
    Move {
        #[command(flatten)]
        connection: ConnectionOptions,

        #[command(flatten)]
        destination_connection: DestConnectionOptions,

        /// Move every file from the source VMU.
        #[arg(long, conflicts_with_all = ["name", "name_hex"])]
        all: bool,

        /// Replace matching files on the destination VMU.
        #[arg(long)]
        replace: bool,

        /// On-card filename(s) to move. Repeat to select multiple files.
        #[arg(long, value_name = "NAME", value_parser = files::parse_text_name)]
        name: Vec<[u8; files::NAME_SIZE]>,

        /// On-card filename(s) in 24-digit hexadecimal. Repeat to select multiple files.
        #[arg(long, value_name = "HEX", value_parser = files::parse_hex_name)]
        name_hex: Vec<[u8; files::NAME_SIZE]>,

        /// Source VMU slot (A1 through D2).
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        source: Slot,

        /// Destination VMU slot (A1 through D2).
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        destination: Slot,
    },
    /// Delete files from a VMU.
    Delete {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Delete every file from the VMU.
        #[arg(long, conflicts_with_all = ["name", "name_hex"])]
        all: bool,

        /// On-card filename(s) to delete. Repeat to select multiple files.
        #[arg(long, value_name = "NAME", value_parser = files::parse_text_name)]
        name: Vec<[u8; files::NAME_SIZE]>,

        /// On-card filename(s) in 24-digit hexadecimal. Repeat to select multiple files.
        #[arg(long, value_name = "HEX", value_parser = files::parse_hex_name)]
        name_hex: Vec<[u8; files::NAME_SIZE]>,

        /// VMU slot (A1 through D2).
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        slot: Slot,
    },
    /// Format a connected VMU with a clean 200-block filesystem (erases all files).
    Format {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// VMU slot (A1 through D2).
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        slot: Slot,
    },
    /// List and launch games on a GDEMU SD card.
    Games {
        #[command(subcommand)]
        command: games::Command,
    },
    /// View or select the Dreamcast clock's named time zone or UTC offset.
    Timezone {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// List supported time zones locally, without connecting to the receiver.
        #[arg(long, conflicts_with = "zone")]
        list: bool,

        /// IANA time zone (America/New_York) or UTC offset (+05:30 or -- -08:00).
        /// Omit to show the selected zone.
        #[arg(value_name = "ZONE", value_parser = timezone::parse_zone, allow_negative_numbers = true)]
        zone: Option<String>,
    },
    /// View or change whether DreamPilot updates the BIOS clock checkpoint.
    Checkpoint {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Checkpoint setting: on or off. Omit to show the current setting.
        #[arg(value_name = "SETTING")]
        setting: Option<CheckpointSetting>,
    },
    /// View or customize a VMU's icon and background color, or push a custom image icon.
    Icon {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// List all 124 built-in BIOS icon shapes locally, without connecting to the receiver.
        #[arg(
            long,
            conflicts_with_all = ["image", "lcd", "description", "mono_only", "invert_lcd", "shape", "color", "alpha", "clear_custom", "slot"]
        )]
        list_shapes: bool,

        /// Convert an image (PNG, JPEG, GIF, BMP, PPM/PGM) or raw ICONDATA_VMS and install it as the VMU's custom icon.
        #[arg(long, value_name = "IMAGE", conflicts_with = "clear_custom")]
        image: Option<PathBuf>,

        /// Optional separate image for the 32x32 monochrome VMU LCD icon (used with --image).
        #[arg(long, value_name = "IMAGE", requires = "image")]
        lcd: Option<PathBuf>,

        /// Up to 16-character description stored inside ICONDATA_VMS (used with --image).
        #[arg(long, value_name = "TEXT", requires = "image")]
        description: Option<String>,

        /// Store only the 1-block monochrome LCD icon in ICONDATA_VMS (omit the 16-color BIOS icon).
        #[arg(long, requires = "image")]
        mono_only: bool,

        /// Invert black/white pixels on the generated monochrome VMU LCD icon.
        #[arg(long, requires = "image")]
        invert_lcd: bool,

        /// Built-in BIOS icon shape (0-123 or name, e.g. 'cat' or 'heart').
        #[arg(long, value_name = "SHAPE", value_parser = vmu_icon::parse_shape)]
        shape: Option<u8>,

        /// VMU card background color (#RRGGBB, #RRGGBBAA, preset name, or 'default').
        #[arg(long, value_name = "COLOR", value_parser = vmu_icon::parse_color)]
        color: Option<vmu_icon::ColorSpec>,

        /// Opacity (0-255; 100-255 recommended) for a custom background color.
        #[arg(long, value_name = "ALPHA")]
        alpha: Option<u8>,

        /// Remove ICONDATA_VMS from the VMU so the built-in BIOS icon shape is shown.
        #[arg(long)]
        clear_custom: bool,

        /// VMU slot, A1 through D2. Omit for automatic selection.
        #[arg(value_parser = |slot: &str| Slot::parse(slot.as_bytes()))]
        slot: Option<Slot>,
    },
    /// View or configure the Dreamcast clock mode (NTP/manual) and manual date & time.
    Clock {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Set clock synchronization mode (ntp or manual).
        #[arg(value_name = "MODE", conflicts_with_all = ["set", "now"])]
        mode: Option<ClockSyncSetting>,

        /// Set Dreamcast local date and time manually ("YYYY-MM-DD HH:MM"); switches to manual mode.
        #[arg(long, value_name = "YYYY-MM-DD HH:MM", value_parser = system::LocalDateTime::parse,
            conflicts_with = "now")]
        set: Option<system::LocalDateTime>,

        /// Set Dreamcast clock to this computer's current local time; switches to manual mode.
        #[arg(long)]
        now: bool,
    },
    /// View or change Dreamcast name, hostname, BIOS settings (language, audio, auto start), or exit to BIOS.
    System {
        #[command(flatten)]
        connection: ConnectionOptions,

        /// Set DreamPilot console display name (up to 32 printable ASCII characters; stored in partition 3).
        #[arg(long, value_name = "NAME", value_parser = system::validate_console_name, conflicts_with = "clear_name")]
        name: Option<String>,

        /// Clear the saved DreamPilot console display name.
        #[arg(long)]
        clear_name: bool,

        /// Set Sega / KOS ISP hostname (up to 23 characters; stored in flash block 0xE0).
        #[arg(long, value_name = "HOSTNAME", value_parser = system::validate_hostname, conflicts_with = "clear_hostname")]
        hostname: Option<String>,

        /// Clear the saved ISP hostname in flash block 0xE0.
        #[arg(long)]
        clear_hostname: bool,

        /// Set BIOS language (japanese, english, german, french, spanish, italian).
        #[arg(long, value_name = "LANGUAGE", value_parser = system::BiosLanguage::parse)]
        language: Option<system::BiosLanguage>,

        /// Set BIOS audio output (stereo or mono).
        #[arg(long, value_name = "MODE")]
        audio: Option<AudioSetting>,

        /// Set BIOS auto start (on or off).
        #[arg(long, value_name = "STATE")]
        autostart: Option<ToggleSetting>,

        /// Force VGA output (IP.BIN RAM patch) for non-VGA discs when a VGA cable is connected (on or off).
        #[arg(long, value_name = "STATE")]
        force_vga: Option<ToggleSetting>,

        /// Fast boot: skip Dreamcast BIOS swirl and license screen on launch (on or off).
        #[arg(long, value_name = "STATE")]
        fast_boot: Option<ToggleSetting>,

        /// Set default Dreamcast Games tab layout (list, grid, compact, carousel, or large).
        #[arg(long, value_name = "VIEW", value_parser = system::GamesLayout::parse)]
        games_view: Option<system::GamesLayout>,

        #[command(subcommand)]
        command: Option<SystemCommand>,
    },
    /// Show the Dreamcast receiver's connection, GDEMU, clock, BIOS, and VMU status.
    Status {
        #[command(flatten)]
        connection: ConnectionOptions,
    },
}

impl Cli {
    fn into_transfer(self) -> Result<Transfer, clap::Error> {
        let (command, result) = match &self.transfer {
            Transfer::Push { files, name, .. } if files.len() > 1 && name.is_some() => {
                ("push", Err(String::from("--name requires a single upload")))
            }
            Transfer::Push { files, .. } => ("push", validate_unique_slots(files)),
            Transfer::Pull { files, .. } => ("pull", validate_unique_slots(files)),
            Transfer::Copy {
                all,
                name,
                name_hex,
                source,
                destination,
                destination_connection,
                ..
            } => (
                "copy",
                validate_manage_args(
                    *all,
                    name,
                    name_hex,
                    Some((*source, *destination, destination_connection.endpoint().is_none())),
                ),
            ),
            Transfer::Move {
                all,
                name,
                name_hex,
                source,
                destination,
                destination_connection,
                ..
            } => (
                "move",
                validate_manage_args(
                    *all,
                    name,
                    name_hex,
                    Some((*source, *destination, destination_connection.endpoint().is_none())),
                ),
            ),
            Transfer::Delete {
                all, name, name_hex, ..
            } => ("delete", validate_manage_args(*all, name, name_hex, None)),
            Transfer::List { .. }
            | Transfer::Inspect { .. }
            | Transfer::Format { .. }
            | Transfer::Games { .. }
            | Transfer::Timezone { .. }
            | Transfer::Checkpoint { .. }
            | Transfer::Icon { .. }
            | Transfer::Clock { .. }
            | Transfer::System { .. }
            | Transfer::Status { .. } => {
                return Ok(self.transfer);
            }
        };
        result.map_err(|message| {
            let mut parser = Self::command();
            parser.build();
            parser
                .find_subcommand_mut(command)
                .expect("command is defined")
                .error(ErrorKind::ArgumentConflict, message)
        })?;
        Ok(self.transfer)
    }
}

fn validate_manage_args(
    all: bool,
    names: &[[u8; files::NAME_SIZE]],
    name_hex: &[[u8; files::NAME_SIZE]],
    copy_move: Option<(Slot, Slot, bool)>,
) -> Result<(), String> {
    if !all && names.is_empty() && name_hex.is_empty() {
        return Err("specify --all or at least one --name / --name-hex".into());
    }
    if let Some((src, dst, same_console)) = copy_move {
        if same_console && src == dst {
            return Err(format!(
                "source and destination slots are both {src}; pick a different slot or pass --dest-host / --dest-serial"
            ));
        }
    }
    Ok(())
}

#[derive(Clone, Debug)]
struct FileTarget {
    path: PathBuf,
    slot: Option<Slot>,
}

impl FileTarget {
    fn parse(arg: OsString) -> Result<Self, &'static str> {
        let bytes = arg.as_encoded_bytes();
        if let [prefix @ .., b':', controller, number] = bytes {
            let drive_relative =
                cfg!(windows) && prefix.len() == 1 && prefix[0].is_ascii_alphabetic();
            if !drive_relative {
                if let Ok(slot) = Slot::parse(&[*controller, *number]) {
                    if prefix.is_empty() {
                        return Err("a slot suffix must follow a file path");
                    }
                    // The prefix ends at an ASCII colon in this same OsStr's encoding.
                    let path = unsafe { OsStr::from_encoded_bytes_unchecked(prefix) };
                    return Ok(Self {
                        path: PathBuf::from(path),
                        slot: Some(slot),
                    });
                }
            }
        }
        if arg.is_empty() {
            return Err("expected a nonempty file path");
        }
        Ok(Self {
            path: PathBuf::from(arg),
            slot: None,
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
struct Slot {
    controller: u8,
    number: u8,
}

impl Slot {
    fn parse(bytes: &[u8]) -> Result<Self, &'static str> {
        let [controller, number @ b'1'..=b'2'] = *bytes else {
            return Err("expected a VMU slot from A1 through D2");
        };
        let controller = controller.to_ascii_uppercase();
        if !(b'A'..=b'D').contains(&controller) {
            return Err("expected a VMU slot from A1 through D2");
        }
        Ok(Self {
            controller: controller - b'A',
            number: number - b'0',
        })
    }
}

impl fmt::Display for Slot {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}{}", char::from(b'A' + self.controller), self.number)
    }
}

fn validate_name(name: &str) -> Result<(), String> {
    if name.is_empty()
        || name.len() > 12
        || name.ends_with(' ')
        || matches!(name, "." | "..")
        || !name.bytes().all(|byte| byte == b' ' || name_byte(byte))
    {
        return Err(
            "expected 1–12 ASCII letters, digits, spaces, '.', '_' or '-' with no trailing space as the VMU name"
                .into(),
        );
    }
    Ok(())
}

fn parse_upload_name(name: &str) -> Result<String, String> {
    validate_name(name)?;
    Ok(name.to_owned())
}

fn name_byte(byte: u8) -> bool {
    byte.is_ascii_alphanumeric() || b"_.-".contains(&byte)
}

fn default_upload_name(path: &Path) -> String {
    let stem = path.file_stem().unwrap_or_default().to_string_lossy();
    let name: String = stem
        .chars()
        .map(|c| {
            if c.is_ascii() && name_byte(c as u8) {
                c
            } else {
                '_'
            }
        })
        .take(files::NAME_SIZE)
        .collect();
    if validate_name(&name).is_ok() {
        name
    } else {
        "VMUFILE".into()
    }
}

fn validate_unique_slots(files: &[FileTarget]) -> Result<(), String> {
    for (index, file) in files.iter().enumerate() {
        if let Some(slot) = file.slot {
            if files[..index].iter().any(|other| other.slot == Some(slot)) {
                return Err(format!("VMU slot {slot} was specified more than once"));
            }
        }
    }
    Ok(())
}

fn read_upload(path: &Path, data: bool) -> Result<Vec<u8>, String> {
    let mut bytes = Vec::new();
    let (minimum, maximum, description) = if data {
        (BLOCK_SIZE, MAX_FILE_SIZE, "data file of 1–254")
    } else {
        (2 * BLOCK_SIZE, MAX_GAME_SIZE, "game of 2–128")
    };
    File::open(path)
        .and_then(|file| file.take((maximum + 1) as u64).read_to_end(&mut bytes))
        .map_err(|error| format!("{}: {error}", path.display()))?;
    if !(minimum..=maximum).contains(&bytes.len()) || bytes.len() % BLOCK_SIZE != 0 {
        return Err(format!(
            "{}: expected a raw VMS {description} complete 512-byte blocks",
            path.display()
        ));
    }
    Ok(bytes)
}

fn crc32(data: &[u8]) -> u32 {
    let mut crc = u32::MAX;
    for byte in data {
        crc ^= u32::from(*byte);
        for _ in 0..8 {
            crc = if crc & 1 != 0 {
                (crc >> 1) ^ 0xedb8_8320
            } else {
                crc >> 1
            };
        }
    }
    !crc
}

fn request_header(
    slot: Slot,
    name: &str,
    replace: bool,
    data: bool,
    bytes: &[u8],
) -> [u8; HEADER_SIZE] {
    let mut header = [0; HEADER_SIZE];
    header[..4].copy_from_slice(b"VMUP");
    header[4..8].copy_from_slice(&[
        PROTOCOL_VERSION,
        slot.controller,
        slot.number,
        u8::from(replace) | (u8::from(data) << 1),
    ]);
    header[8..12].copy_from_slice(&(bytes.len() as u32).to_be_bytes());
    header[12..16].copy_from_slice(&crc32(bytes).to_be_bytes());
    header[16..16 + name.len()].copy_from_slice(name.as_bytes());
    header
}

struct Selection {
    item: &'static str,
    noninteractive_message: &'static str,
    empty_message: &'static str,
}

const RECEIVER: Selection = Selection {
    item: "Dreamcast",
    noninteractive_message: "specify --host or --serial to choose a Dreamcast without a terminal",
    empty_message:
        "no Dreamcast receivers found on the local network or USB serial. Start the receiver or pass --host or --serial.",
};

const VMU: Selection = Selection {
    item: "VMU",
    noninteractive_message:
        "specify a VMU slot without a terminal, for example game.vms:A1 or list A1",
    empty_message: "no VMUs connected. Insert a VMU and retry.",
};

fn choose<T: Clone + fmt::Display>(
    choices: &[T],
    selection: &Selection,
    interactive: bool,
    mut input: impl BufRead,
    mut output: impl Write,
) -> io::Result<T> {
    match choices {
        [] => return Err(io::Error::other(selection.empty_message)),
        [only] => return Ok(only.clone()),
        _ => {}
    }

    writeln!(output, "Found multiple {}s", selection.item)?;
    for (index, choice) in choices.iter().enumerate() {
        writeln!(output, "  {}) {choice}", index + 1)?;
    }
    if !interactive {
        return Err(io::Error::other(selection.noninteractive_message));
    }

    let mut line = String::new();
    loop {
        write!(
            output,
            "Choose a {} (1–{}, q to cancel): ",
            selection.item,
            choices.len()
        )?;
        output.flush()?;
        line.clear();
        if input.read_line(&mut line)? == 0 || line.trim().eq_ignore_ascii_case("q") {
            return Err(io::Error::other("selection cancelled"));
        }
        if let Ok(choice) = line.trim().parse::<usize>() {
            if (1..=choices.len()).contains(&choice) {
                return Ok(choices[choice - 1].clone());
            }
        }
        writeln!(output, "Enter one of the listed numbers.")?;
    }
}

fn pick<T: Clone + fmt::Display>(choices: &[T], selection: &Selection) -> Result<T, String> {
    let input = io::stdin();
    choose(
        choices,
        selection,
        input.is_terminal(),
        input.lock(),
        io::stderr().lock(),
    )
    .map_err(|error| error.to_string())
}

fn read_reply(input: impl BufRead) -> Result<String, String> {
    let mut bytes = Vec::new();
    input
        .take(MAX_REPLY_SIZE as u64)
        .read_until(b'\n', &mut bytes)
        .map_err(|error| format!("receiving reply: {error}"))?;
    if bytes.pop() != Some(b'\n') {
        return Err(String::from(
            "Dreamcast returned a missing, incomplete, or oversized response",
        ));
    }
    let line = String::from_utf8(bytes).map_err(|_| "Dreamcast returned invalid UTF-8")?;
    match line.split_once(' ') {
        Some(("OK", message)) if !message.is_empty() => Ok(message.to_owned()),
        Some(("ERR", message)) if !message.is_empty() => Err(message.to_owned()),
        _ => Err(String::from("Dreamcast returned an invalid status line")),
    }
}

fn parse_slot_mask(reply: &str) -> Result<Vec<Slot>, String> {
    if reply.len() != 2 || !reply.bytes().all(|digit| digit.is_ascii_hexdigit()) {
        return Err("Dreamcast returned an invalid VMU slot list".into());
    }
    let mask = u8::from_str_radix(reply, 16).map_err(|error| error.to_string())?;
    Ok((0..MAX_VMUS as u8)
        .filter(|index| mask & (1 << index) != 0)
        .map(|index| Slot {
            controller: index / 2,
            number: index % 2 + 1,
        })
        .collect())
}

fn query_slots(receiver: &mut Endpoint, help: &str) -> Result<Vec<Slot>, String> {
    let mut connection = receiver.connect()?;
    connection
        .configure(CONNECT_TIMEOUT)
        .and_then(|()| connection.write_all(b"VMUS"))
        // An older network receiver expects a full upload header. Close the write
        // half so it can reply immediately instead of waiting for more bytes.
        .and_then(|()| connection.finish_request())
        .map_err(|error| format!("requesting VMU slots: {error}"))?;
    let reply = read_reply(BufReader::new(connection))
        .map_err(|error| format!("could not list VMUs: {error}. {help}"))?;
    parse_slot_mask(&reply)
}

fn send_file(
    mut connection: Link,
    slot: Slot,
    name: &str,
    replace: bool,
    data: bool,
    bytes: &[u8],
) -> Result<String, String> {
    connection
        .configure(TRANSFER_TIMEOUT)
        .map_err(|error| format!("configuring timeouts: {error}"))?;
    connection
        .write_all(&request_header(slot, name, replace, data, bytes))
        .and_then(|()| connection.write_all(bytes))
        .map_err(|error| format!("sending upload: {error}"))?;
    read_reply(BufReader::new(connection))
}

fn connect_to_slot(
    connection: &ConnectionOptions,
    slot: Option<Slot>,
) -> Result<(Link, Slot), String> {
    let mut receiver = connection::select(connection)?;
    if let Some(slot) = slot {
        return Ok((receiver.connect()?, slot));
    }
    let slots = query_slots(
        &mut receiver,
        "Boot the updated transfer image or specify a VMU slot.",
    )?;
    let slot = pick(&slots, &VMU)?;
    eprintln!("Using VMU in slot {slot}");
    Ok((receiver.connect()?, slot))
}

fn assign_slots(files: &[FileTarget], occupied: &[Slot]) -> Result<Vec<Slot>, String> {
    let reserved: Vec<_> = files.iter().filter_map(|file| file.slot).collect();
    for slot in &reserved {
        if !occupied.contains(slot) {
            return Err(format!("no VMU in requested slot {slot}"));
        }
    }
    if files.len() > occupied.len() {
        return Err(format!(
            "{} files need VMU slots, but only {} are occupied",
            files.len(),
            occupied.len()
        ));
    }

    let mut available = occupied
        .iter()
        .copied()
        .filter(|slot| !reserved.contains(slot));
    files
        .iter()
        .map(|file| {
            file.slot
                .or_else(|| available.next())
                .ok_or_else(|| "no VMU slot available for this file".into())
        })
        .collect()
}

fn transfer_files(
    connection: &ConnectionOptions,
    files: &[FileTarget],
    mut transfer: impl FnMut(Link, Slot, usize) -> Result<(), String>,
) -> Result<ExitCode, String> {
    if files.len() <= 1 {
        let slot = files.first().and_then(|file| file.slot);
        let (connection, slot) = connect_to_slot(connection, slot)?;
        transfer(connection, slot, 0)?;
        return Ok(ExitCode::SUCCESS);
    }

    let mut receiver = connection::select(connection)?;
    let occupied = query_slots(&mut receiver, "Boot the updated transfer image.")?;
    let slots = assign_slots(files, &occupied)?;
    let mut failed = 0;
    for (index, (file, slot)) in files.iter().zip(slots).enumerate() {
        let path = file.path.display();
        eprintln!("{slot}: {path}");
        let result = receiver
            .connect()
            .and_then(|connection| transfer(connection, slot, index));
        if let Err(error) = result {
            eprintln!("dream-pilot: {slot}: {path}: {error}");
            failed += 1;
        }
    }
    println!(
        "Batch complete: {} succeeded, {failed} failed.",
        files.len() - failed
    );
    Ok(if failed == 0 {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    })
}

fn execute(transfer: &Transfer) -> Result<ExitCode, String> {
    match transfer {
        Transfer::Push {
            connection,
            replace,
            no_replace,
            data,
            name,
            files,
        } => {
            let replace = *replace || !*no_replace;
            let images = files
                .iter()
                .map(|file| read_upload(&file.path, *data))
                .collect::<Result<Vec<_>, _>>()?;
            transfer_files(connection, files, |connection, slot, index| {
                let derived;
                let name = match name {
                    Some(name) => name,
                    None => {
                        derived = default_upload_name(&files[index].path);
                        &derived
                    }
                };
                let message = send_file(connection, slot, name, replace, *data, &images[index])?;
                println!("{message}");
                Ok(())
            })
        }
        Transfer::Pull {
            connection,
            name,
            name_hex,
            files,
        } => {
            let name = name.or(*name_hex);
            transfer_files(connection, files, |connection, slot, index| {
                let output = files.get(index).map(|file| file.path.as_path());
                let path = files::read(connection, slot, name, output)?;
                println!("Saved {}", path.display());
                Ok(())
            })
        }
        Transfer::List {
            connection,
            long,
            slot,
        } => {
            if *long {
                let mut receiver = connection::select(connection)?;
                let slot = select_single_slot(&mut receiver, *slot)?;
                let catalog = vmu_ops::list_rich_or_legacy(&mut receiver, slot)?;
                let mut out = io::stdout().lock();
                if let (Some(free), Some(total)) = (catalog.free_blocks, catalog.total_blocks) {
                    writeln!(out, "{slot}: {free}/{total} blocks free ({} files)", catalog.files.len())
                        .map_err(|error| error.to_string())?;
                }
                for file in &catalog.files {
                    let prot = if file.protected { "PROT" } else { "COPY" };
                    let modified = if file.modified.is_empty() {
                        "-"
                    } else {
                        &file.modified
                    };
                    writeln!(
                        out,
                        "{}\t{}\t{}\t{}\t{}",
                        file.kind_label(),
                        file.blocks,
                        prot,
                        modified,
                        file.display_name
                    )
                    .map_err(|error| error.to_string())?;
                }
            } else {
                let (connection, slot) = connect_to_slot(connection, *slot)?;
                files::list(connection, slot, io::stdout().lock())?;
            }
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Inspect {
            connection,
            name,
            name_hex,
            slot,
        } => {
            let mut receiver = connection::select(connection)?;
            let slot = select_single_slot(&mut receiver, *slot)?;
            let details = vmu_ops::read_details(&mut receiver, slot, name.or(*name_hex))?;
            print_file_details(slot, &details);
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Copy {
            connection,
            destination_connection,
            all,
            replace,
            name,
            name_hex,
            source,
            destination,
        } => {
            let mut names = name.clone();
            names.extend_from_slice(name_hex);
            run_copy_or_move(
                connection,
                destination_connection,
                *source,
                *destination,
                *all,
                *replace,
                &names,
                false,
            )?;
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Move {
            connection,
            destination_connection,
            all,
            replace,
            name,
            name_hex,
            source,
            destination,
        } => {
            let mut names = name.clone();
            names.extend_from_slice(name_hex);
            run_copy_or_move(
                connection,
                destination_connection,
                *source,
                *destination,
                *all,
                *replace,
                &names,
                true,
            )?;
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Delete {
            connection,
            all,
            name,
            name_hex,
            slot,
        } => {
            let mut receiver = connection::select(connection)?;
            let mut names = name.clone();
            names.extend_from_slice(name_hex);
            let message = vmu_ops::manage_same_console(
                &mut receiver,
                *slot,
                None,
                vmu_ops::ManageOp::Delete,
                &names,
                *all,
                false,
            )?;
            println!("{message}");
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Format { connection, slot } => {
            let mut receiver = connection::select(connection)?;
            let message = vmu_ops::format_vmu(&mut receiver, *slot)?;
            println!("{message}");
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Games { command } => {
            games::execute(command, io::stdout().lock())?;
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Timezone {
            connection,
            list,
            zone,
        } => {
            let mut output = io::stdout().lock();
            if *list {
                for name in timezone::names() {
                    writeln!(output, "{name}").map_err(|error| error.to_string())?;
                }
            } else {
                let mut receiver = connection::select(connection)?;
                let name = timezone::receiver_zone(&mut receiver, zone.as_deref())?;
                writeln!(output, "{name}").map_err(|error| error.to_string())?;
            }
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Checkpoint {
            connection,
            setting,
        } => {
            let mut receiver = connection::select(connection)?;
            let enabled = timezone::receiver_checkpoint(
                &mut receiver,
                setting.map(|value| matches!(value, CheckpointSetting::On)),
            )?;
            println!("{}", if enabled { "on" } else { "off" });
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Icon {
            connection,
            list_shapes,
            image,
            lcd,
            description,
            mono_only,
            invert_lcd,
            shape,
            color,
            alpha,
            clear_custom,
            slot,
        } => {
            if *list_shapes {
                let mut output = io::stdout().lock();
                for (index, name) in vmu_icon::BIOS_ICON_NAMES.iter().enumerate() {
                    writeln!(output, "{index}\t{name}").map_err(|error| error.to_string())?;
                }
                return Ok(ExitCode::SUCCESS);
            }
            if matches!(color, Some(vmu_icon::ColorSpec::Default)) && alpha.is_some() {
                return Err("--alpha cannot be used with --color default".into());
            }

            let icondata = if let Some(image_path) = image {
                let lcd_image = match lcd {
                    Some(path) => {
                        Some(std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?)
                    }
                    None => None,
                };
                let options = vmu_icon::IconOptions {
                    description: description.clone(),
                    mono_only: *mono_only,
                    invert_lcd: *invert_lcd,
                    lcd_image,
                };
                Some(vmu_icon::load_icon_file(image_path, &options)?)
            } else {
                None
            };

            let mut receiver = connection::select(connection)?;
            let slot = match *slot {
                Some(slot) => slot,
                None => {
                    let slots = query_slots(
                        &mut receiver,
                        "Boot the updated transfer image or specify a VMU slot.",
                    )?;
                    let chosen = pick(&slots, &VMU)?;
                    eprintln!("Using VMU in slot {chosen}");
                    chosen
                }
            };

            if let Some(ref bytes) = icondata {
                let message = vmu_icon::push_custom_icon(&mut receiver, slot, bytes)?;
                println!("{message}");
            }

            let want_appearance_update =
                shape.is_some() || color.is_some() || alpha.is_some() || *clear_custom;
            if want_appearance_update {
                let mut app = vmu_icon::query_appearance(&mut receiver, slot)?;
                if let Some(s) = *shape {
                    app.icon_shape = s;
                }
                if let Some(spec) = *color {
                    match spec {
                        vmu_icon::ColorSpec::Default => {
                            app.use_custom_color = false;
                            app.red = 0;
                            app.green = 0;
                            app.blue = 0;
                            app.alpha = 0;
                        }
                        vmu_icon::ColorSpec::Rgba(r, g, b, parsed_alpha) => {
                            app.use_custom_color = true;
                            app.red = r;
                            app.green = g;
                            app.blue = b;
                            app.alpha = alpha
                                .or(parsed_alpha)
                                .unwrap_or(vmu_icon::DEFAULT_ALPHA);
                        }
                    }
                } else if let Some(a) = *alpha {
                    if !app.use_custom_color {
                        return Err(
                            "VMU uses the default color; specify --color with --alpha".into(),
                        );
                    }
                    app.alpha = a;
                }
                let updated = vmu_icon::set_appearance(&mut receiver, slot, &app, *clear_custom)?;
                print_appearance(slot, &updated);
            } else if icondata.is_none() {
                let app = vmu_icon::query_appearance(&mut receiver, slot)?;
                print_appearance(slot, &app);
            }
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Clock {
            connection,
            mode,
            set,
            now,
        } => {
            let mut receiver = connection::select(connection)?;
            let state = if *now {
                let local = system::LocalDateTime::host_local_now()?;
                system::set_manual_clock(&mut receiver, local)?
            } else if let Some(dt) = *set {
                system::set_manual_clock(&mut receiver, dt)?
            } else if let Some(mode) = *mode {
                system::set_ntp(&mut receiver, mode == ClockSyncSetting::Ntp)?
            } else {
                system::query(&mut receiver)?
            };
            print_clock_state(&state);
            Ok(ExitCode::SUCCESS)
        }
        Transfer::System {
            connection,
            name,
            clear_name,
            hostname,
            clear_hostname,
            language,
            audio,
            autostart,
            force_vga,
            fast_boot,
            games_view,
            command,
        } => {
            if let Some(SystemCommand::ExitBios {
                connection: sub_conn,
            }) = command
            {
                let conn = if sub_conn.host.is_some()
                    || sub_conn.serial.is_some()
                    || sub_conn.port != DEFAULT_PORT
                {
                    sub_conn
                } else {
                    connection
                };
                let mut receiver = connection::select(conn)?;
                let message = system::exit_bios(&mut receiver)?;
                println!("{message}");
                return Ok(ExitCode::SUCCESS);
            }
            let mut receiver = connection::select(connection)?;
            let mut state = None;
            if *clear_name {
                state = Some(system::set_name(&mut receiver, "")?);
            } else if let Some(new_name) = name {
                state = Some(system::set_name(&mut receiver, new_name)?);
            }
            if *clear_hostname {
                state = Some(system::set_hostname(&mut receiver, "")?);
            } else if let Some(new_host) = hostname {
                state = Some(system::set_hostname(&mut receiver, new_host)?);
            }
            if let Some(lang) = *language {
                state = Some(system::set_language(&mut receiver, lang)?);
            }
            if let Some(aud) = *audio {
                state = Some(system::set_audio(&mut receiver, aud == AudioSetting::Stereo)?);
            }
            if let Some(auto) = *autostart {
                state = Some(system::set_autostart(
                    &mut receiver,
                    auto == ToggleSetting::On,
                )?);
            }
            if let Some(vga) = *force_vga {
                state = Some(system::set_force_vga(
                    &mut receiver,
                    vga == ToggleSetting::On,
                )?);
            }
            if let Some(fast) = *fast_boot {
                state = Some(system::set_fast_boot(
                    &mut receiver,
                    fast == ToggleSetting::On,
                )?);
            }
            if let Some(view) = *games_view {
                state = Some(system::set_games_view(&mut receiver, view)?);
            }
            let state = match state {
                Some(s) => s,
                None => system::query(&mut receiver)?,
            };
            print_identity_state(&state);
            print_bios_state(&state);
            Ok(ExitCode::SUCCESS)
        }
        Transfer::Status { connection } => {
            let mut receiver = connection::select(connection)?;
            let state = system::query(&mut receiver)?;
            let slots = vmu_ops::query_slots_info(&mut receiver, false).ok();
            print_full_status(&receiver, &state, slots.as_ref());
            Ok(ExitCode::SUCCESS)
        }
    }
}

fn select_single_slot(receiver: &mut Endpoint, slot: Option<Slot>) -> Result<Slot, String> {
    if let Some(slot) = slot {
        return Ok(slot);
    }
    let slots = query_slots(
        receiver,
        "Boot the updated transfer image or specify a VMU slot.",
    )?;
    let chosen = pick(&slots, &VMU)?;
    eprintln!("Using VMU in slot {chosen}");
    Ok(chosen)
}

#[allow(clippy::too_many_arguments)]
fn run_copy_or_move(
    connection: &ConnectionOptions,
    dest_connection: &DestConnectionOptions,
    source: Slot,
    destination: Slot,
    all: bool,
    replace: bool,
    names: &[[u8; files::NAME_SIZE]],
    move_files: bool,
) -> Result<(), String> {
    let mut src_receiver = connection::select(connection)?;
    if let Some(mut dst_receiver) = dest_connection.endpoint() {
        let catalog = vmu_ops::list_rich_or_legacy(&mut src_receiver, source)?;
        let selected: Vec<vmu_ops::RichFile> = if all {
            if catalog.files.is_empty() {
                return Err(format!("{source}: VMU has no files."));
            }
            catalog.files
        } else {
            let mut out = Vec::with_capacity(names.len());
            for wanted in names {
                let wanted_label = files::list_name(wanted);
                let found = catalog
                    .files
                    .iter()
                    .find(|f| f.raw_name == *wanted)
                    .or_else(|| catalog.files.iter().find(|f| f.display_name == wanted_label))
                    .ok_or_else(|| format!("{wanted_label}: file not found on {source}"))?;
                out.push(found.clone());
            }
            out
        };
        let message = vmu_ops::transfer_cross_console(
            &mut src_receiver,
            source,
            &mut dst_receiver,
            destination,
            &selected,
            move_files,
            replace,
        )?;
        println!("{message}");
    } else {
        let op = if move_files {
            vmu_ops::ManageOp::Move
        } else {
            vmu_ops::ManageOp::Copy
        };
        let message = vmu_ops::manage_same_console(
            &mut src_receiver,
            source,
            Some(destination),
            op,
            names,
            all,
            replace,
        )?;
        println!("{message}");
    }
    Ok(())
}

fn print_file_details(slot: Slot, details: &vmu_ops::FileDetails) {
    println!("Slot: {slot}");
    println!("File: {}", details.file.display_name);
    println!("Type: {} ({} blocks)", details.file.kind_label(), details.file.blocks);
    println!(
        "Copy protection: {}",
        if details.file.protected { "Protected" } else { "Copyable" }
    );
    if !details.file.modified.is_empty() {
        println!("Modified: {}", details.file.modified);
    }
    if details.kind == vmu_ops::DetailsKind::IconData && !details.short_description.is_empty() {
        println!("Description: {}", details.short_description);
        println!("Format: ICONDATA_VMS");
    } else if details.has_header {
        println!("Short description: {}", details.short_description);
        println!("Long description: {}", details.long_description);
        println!("Application: {}", details.application);
        println!("Header offset: {} block(s)", details.header_offset);
        println!(
            "Icons: {} frame(s) (speed {})",
            details.icon_count, details.icon_anim_speed
        );
        let eye = match details.eyecatch_type {
            0 => "None",
            1 => "16-bit ARGB4444 (72x56)",
            2 => "256-color paletted (72x56)",
            3 => "16-color paletted (72x56)",
            _ => "Unknown",
        };
        println!("Eyecatch: {eye}");
        println!("CRC: 0x{:04X}", details.crc);
        println!("Data length: {} bytes", details.data_length);
        if details.artwork_truncated {
            println!("Note: VMS artwork is truncated or invalid.");
        }
    } else {
        println!("VMS header: None");
    }
}

fn print_clock_state(state: &system::SystemState) {
    println!("Clock sync: {}", state.clock_status);
    println!(
        "Date & time: {}",
        state
            .local_time
            .map_or_else(|| "Unknown".into(), |dt| dt.to_string())
    );
    println!("Time zone: {}", state.timezone);
    println!("BIOS checkpoint: {}", state.checkpoint_summary());
}

fn print_identity_state(state: &system::SystemState) {
    if let Some(name) = &state.name {
        println!("Console name: {name}");
    }
    if let Some(hostname) = &state.hostname {
        println!("Hostname: {hostname}");
    }
    if let Some(cid) = state.console_id {
        println!("Console ID: {}", connection::format_console_id(cid));
    }
    if let Some(mac) = &state.mac {
        println!("MAC address: {mac}");
    }
}

fn print_bios_state(state: &system::SystemState) {
    if state.bios_available {
        println!("Language: {}", state.language);
        println!("Audio output: {}", if state.stereo { "Stereo" } else { "Mono" });
        println!("Auto start: {}", if state.autostart { "On" } else { "Off" });
    } else {
        println!("BIOS settings: Unavailable");
    }
    if let Some(cable) = state.vga_cable {
        println!(
            "AV cable: {}",
            if cable { "VGA" } else { "Non-VGA (Composite / RGB)" }
        );
    }
    if let Some(vga) = state.force_vga {
        println!("Force VGA: {}", if vga { "On" } else { "Off" });
    }
    if let Some(fast) = state.fast_boot {
        println!(
            "Fast boot: {}",
            if fast {
                "On (skip intro)"
            } else {
                "Off (retail BIOS)"
            }
        );
    }
    if let Some(view) = state.games_view {
        println!("Default games view: {view}");
    }
}

fn print_full_status(
    endpoint: &Endpoint,
    state: &system::SystemState,
    slots: Option<&[vmu_ops::SlotInfo; MAX_VMUS]>,
) {
    println!(
        "Console: {}",
        connection::long_console_label(
            state.name.as_deref(),
            state.hostname.as_deref(),
            state.console_id,
            endpoint,
        )
    );
    print_identity_state(state);
    println!(
        "Network: {} ({})",
        state.network,
        if let Some(ip) = &state.ip {
            if state.net_ready {
                format!("Ready, {ip}")
            } else {
                format!("Connecting, {ip}")
            }
        } else if state.waiting_dial {
            "Ready to dial DreamPi".into()
        } else {
            "Unavailable".into()
        }
    );
    println!("Serial: {}", state.serial);
    println!(
        "GDEMU: {}",
        if state.gdemu { "Detected" } else { "Not detected" }
    );
    print_clock_state(state);
    print_bios_state(state);
    if let Some(slots) = slots {
        println!("VMUs:");
        for info in slots {
            let summary = match info.presence {
                vmu_ops::SlotPresence::NoController => "No controller".into(),
                vmu_ops::SlotPresence::Empty => "Empty".into(),
                vmu_ops::SlotPresence::Ready if !info.readable => "Unformatted / unreadable".into(),
                vmu_ops::SlotPresence::Ready => {
                    let cap = if info.capacity_known {
                        format!("{}/{} blocks free", info.free_blocks, info.total_blocks)
                    } else {
                        "Ready".into()
                    };
                    if !info.game_title.is_empty() {
                        format!("{cap} — {}", info.game_title)
                    } else if !info.game_name.is_empty() {
                        format!("{cap} — {}", info.game_name)
                    } else {
                        cap
                    }
                }
            };
            println!("  {}: {summary}", info.slot);
        }
    }
}

fn print_appearance(slot: Slot, app: &vmu_icon::VmuAppearance) {
    println!("Slot: {slot}");
    println!("Built-in icon: #{} ({})", app.icon_shape, app.shape_name());
    println!("Background color: {}", app.color_summary());
    println!(
        "Custom icon: {}",
        if app.has_icondata {
            "ICONDATA_VMS (overrides built-in icon)"
        } else {
            "None"
        }
    );
}

fn main() -> ExitCode {
    let args = std::env::args_os();
    if args.len() == 1 {
        return match gui::run() {
            Ok(()) => ExitCode::SUCCESS,
            Err(error) => {
                eprintln!("dream-pilot: {error}");
                ExitCode::FAILURE
            }
        };
    }

    let transfer = Cli::parse_from(args)
        .into_transfer()
        .unwrap_or_else(|error| error.exit());
    match execute(&transfer) {
        Ok(status) => status,
        Err(error) => {
            eprintln!("dream-pilot: {error}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::Ipv4Addr;

    fn parse(args: &[&str]) -> Result<Transfer, clap::Error> {
        Cli::try_parse_from(std::iter::once("dream-pilot").chain(args.iter().copied()))?
            .into_transfer()
    }

    #[test]
    fn generates_root_and_subcommand_help() {
        Cli::command().debug_assert();
        let help = parse(&["--help"]).unwrap_err();
        assert_eq!(help.kind(), ErrorKind::DisplayHelp);
        let help = help.to_string();
        for fragment in [
            "Usage: dream-pilot <COMMAND>",
            "push",
            "pull",
            "list",
            "inspect",
            "copy",
            "move",
            "delete",
            "format",
            "games",
            "timezone",
            "checkpoint",
            "icon",
            "clock",
            "system",
            "status",
        ] {
            assert!(help.contains(fragment), "{help}");
        }

        for (command, argument, option) in [
            ("push", "<FILE.vms[:SLOT]>...", "--no-replace"),
            ("pull", "[OUTPUT.vms[:SLOT]]...", "--name-hex"),
            ("list", "[SLOT]", "--long"),
            ("inspect", "[SLOT]", "--name-hex"),
            ("copy", "<SOURCE> <DESTINATION>", "--dest-host"),
            ("move", "<SOURCE> <DESTINATION>", "--replace"),
            ("delete", "<SLOT>", "--all"),
            ("format", "<SLOT>", "--port"),
            ("timezone", "[ZONE]", "--list"),
            ("checkpoint", "[SETTING]", "- on:"),
            ("icon", "[SLOT]", "--list-shapes"),
            ("clock", "[MODE]", "--now"),
            ("system", "exit-bios", "--autostart"),
            ("status", "--port", "--host"),
        ] {
            let help = parse(&[command, "--help"]).unwrap_err();
            assert_eq!(help.kind(), ErrorKind::DisplayHelp);
            let help = help.to_string();
            assert!(
                help.contains(&format!("Usage: dream-pilot {command}")),
                "{help}"
            );
            assert!(help.contains(argument), "{help}");
            assert!(help.contains(option), "{help}");
            assert!(help.contains("--host <HOST>"), "{help}");
            assert!(help.contains("--serial <DEVICE>"), "{help}");
        }
    }

    #[test]
    fn parses_timezone_options() {
        assert!(matches!(
            parse(&["timezone"]).unwrap(),
            Transfer::Timezone {
                zone: None,
                list: false,
                ..
            }
        ));
        assert!(matches!(
            parse(&["timezone", "--list"]).unwrap(),
            Transfer::Timezone {
                zone: None,
                list: true,
                ..
            }
        ));
        let Transfer::Timezone {
            connection,
            zone,
            list,
        } = parse(&["timezone", "--serial", "COM3", "Asia/Tokyo"]).unwrap()
        else {
            panic!("expected timezone")
        };
        assert_eq!(connection.serial.as_deref(), Some("COM3"));
        assert_eq!(zone.as_deref(), Some("Asia/Tokyo"));
        assert!(!list);
        for (args, expected) in [
            (&["timezone", "+05:30"][..], "UTC+05:30"),
            (&["timezone", "--", "-8"][..], "UTC-08:00"),
            (&["timezone", "-8"][..], "UTC-08:00"),
            (
                &["timezone", "UTC-08:00", "--host", "dc.local"][..],
                "UTC-08:00",
            ),
            (
                &["timezone", "--host", "dc.local", "--", "-08:17"][..],
                "UTC-08:17",
            ),
        ] {
            let Transfer::Timezone { zone, .. } = parse(args).unwrap() else {
                panic!("expected timezone")
            };
            assert_eq!(zone.as_deref(), Some(expected));
        }
        assert!(parse(&["timezone", "+14:01"]).is_err());
        assert!(parse(&["timezone", "--list", "UTC"]).is_err());
        assert!(parse(&["timezone", "Unknown/City"]).is_err());
    }

    #[test]
    fn parses_checkpoint_options() {
        assert!(matches!(
            parse(&["checkpoint"]).unwrap(),
            Transfer::Checkpoint { setting: None, .. }
        ));
        for (value, expected) in [
            ("on", CheckpointSetting::On),
            ("off", CheckpointSetting::Off),
        ] {
            let Transfer::Checkpoint {
                connection,
                setting,
            } = parse(&["checkpoint", "--host", "dc.local", value]).unwrap()
            else {
                panic!("expected checkpoint");
            };
            assert_eq!(connection.host.as_deref(), Some("dc.local"));
            assert_eq!(setting, Some(expected));
        }
        assert!(parse(&["checkpoint", "skip"]).is_err());
        assert!(parse(&["checkpoint", "yes"]).is_err());
    }

    #[test]
    fn parses_vmu_manage_clock_and_system_options() {
        assert!(parse(&["copy", "A1", "B1"]).is_err()); // needs --all or --name
        assert!(parse(&["copy", "A1", "A1", "--all"]).is_err()); // same slot on same console
        assert!(matches!(
            parse(&["copy", "A1", "A1", "--all", "--dest-host", "dc2.local"]).unwrap(),
            Transfer::Copy { all: true, .. }
        ));
        assert!(matches!(
            parse(&["move", "A1", "B2", "--name", "SONIC", "--replace"]).unwrap(),
            Transfer::Move { replace: true, .. }
        ));
        assert!(matches!(
            parse(&["delete", "A1", "--name", "SONIC", "--name", "CHAO"]).unwrap(),
            Transfer::Delete { name, .. } if name.len() == 2
        ));
        assert!(matches!(
            parse(&["format", "B1"]).unwrap(),
            Transfer::Format { slot, .. } if slot == Slot { controller: 1, number: 1 }
        ));
        assert!(matches!(
            parse(&["inspect", "--name", "ICONDATA_VMS", "A1"]).unwrap(),
            Transfer::Inspect { name: Some(_), slot: Some(_), .. }
        ));
        assert!(matches!(
            parse(&["clock", "ntp"]).unwrap(),
            Transfer::Clock { mode: Some(ClockSyncSetting::Ntp), .. }
        ));
        assert!(matches!(
            parse(&["clock", "--set", "2026-12-23 14:45"]).unwrap(),
            Transfer::Clock { set: Some(_), .. }
        ));
        assert!(matches!(
            parse(&["clock", "--now"]).unwrap(),
            Transfer::Clock { now: true, .. }
        ));
        assert!(parse(&["clock", "manual", "--now"]).is_err());
        assert!(matches!(
            parse(&[
                "system",
                "--name",
                "Living Room",
                "--hostname",
                "dc-living",
                "--language",
                "japanese",
                "--audio",
                "mono",
                "--autostart",
                "off"
            ])
            .unwrap(),
            Transfer::System {
                name: Some(_),
                hostname: Some(_),
                language: Some(system::BiosLanguage::Japanese),
                audio: Some(AudioSetting::Mono),
                autostart: Some(ToggleSetting::Off),
                ..
            }
        ));
        assert!(parse(&["system", "--name", "DC", "--clear-name"]).is_err());
        assert!(parse(&["system", "--hostname", "bad host"]).is_err());
        assert!(matches!(
            parse(&["system", "exit-bios", "--host", "dc.local"]).unwrap(),
            Transfer::System { command: Some(SystemCommand::ExitBios { .. }), .. }
        ));
        assert!(matches!(
            parse(&["status", "--host", "dc.local"]).unwrap(),
            Transfer::Status { .. }
        ));
    }

    #[test]
    fn parses_icon_options() {
        assert!(matches!(
            parse(&["icon", "--list-shapes"]).unwrap(),
            Transfer::Icon { list_shapes: true, .. }
        ));
        let Transfer::Icon {
            image,
            shape,
            color,
            alpha,
            slot,
            ..
        } = parse(&[
            "icon",
            "--image",
            "logo.png",
            "--shape",
            "cat",
            "--color",
            "#1e90ff",
            "--alpha",
            "200",
            "B2",
        ])
        .unwrap()
        else {
            panic!("expected icon");
        };
        assert_eq!(image.as_deref(), Some(Path::new("logo.png")));
        assert_eq!(shape, Some(11));
        assert_eq!(color, Some(vmu_icon::ColorSpec::Rgba(0x1e, 0x90, 0xff, None)));
        assert_eq!(alpha, Some(200));
        assert_eq!(slot, Some(Slot { controller: 1, number: 2 }));
        assert!(parse(&["icon", "--image", "a.png", "--clear-custom"]).is_err());
        assert!(parse(&["icon", "--invert-lcd"]).is_err());
        assert!(parse(&["icon", "--list-shapes", "A1"]).is_err());
    }

    #[test]
    fn parses_gdemu_subcommands_and_connection_options() {
        let Transfer::Games {
            command:
                games::Command::List {
                    connection,
                    filter,
                    sort,
                },
        } = parse(&[
            "games",
            "list",
            "--host",
            "dc.local",
            "--port",
            "17422",
            "--filter",
            "non-vga",
            "--sort",
            "non-vga",
        ])
        .unwrap()
        else {
            panic!("expected a network game list");
        };
        assert_eq!(connection.host.as_deref(), Some("dc.local"));
        assert_eq!(connection.port, 17422);
        assert_eq!(filter, games::CliGameFilter::NonVga);
        assert_eq!(sort, games::CliGameSort::NonVga);

        let Transfer::Games {
            command:
                games::Command::Launch {
                    connection,
                    disc,
                    force_vga,
                    no_force_vga,
                    fast_boot,
                    no_fast_boot,
                    target,
                },
        } = parse(&[
            "games",
            "launch",
            "--serial",
            "COM3",
            "--disc",
            "2",
            "--force-vga",
            "--fast-boot",
            "Soulcalibur",
        ])
        .unwrap()
        else {
            panic!("expected a serial game launch");
        };
        assert_eq!(connection.serial.as_deref(), Some("COM3"));
        assert_eq!(disc, Some(2));
        assert!(force_vga && !no_force_vga);
        assert!(fast_boot && !no_fast_boot);
        assert_eq!(target, games::LaunchTarget::Title("Soulcalibur".into()));
        assert!(matches!(
            parse(&["games", "launch", "--no-force-vga", "--no-fast-boot", "0012"]).unwrap(),
            Transfer::Games {
                command: games::Command::Launch {
                    target: games::LaunchTarget::Slot(12),
                    force_vga: false,
                    no_force_vga: true,
                    fast_boot: false,
                    no_fast_boot: true,
                    ..
                },
            }
        ));
        for invalid in [
            &["games", "launch"][..],
            &["games", "launch", "0"][..],
            &["games", "launch", "10000"][..],
            &["games", "launch", "--force-vga", "--no-force-vga", "2"][..],
            &["games", "launch", "--fast-boot", "--no-fast-boot", "2"][..],
            &["games", "list", "--serial", "COM3", "--host", "dc.local"][..],
            &[
                "games", "launch", "--serial", "COM3", "--port", "17422", "2",
            ][..],
        ] {
            assert!(parse(invalid).is_err(), "accepted {invalid:?}");
        }
        let help = parse(&["games", "launch", "--help"])
            .unwrap_err()
            .to_string();
        assert!(help.contains("<SLOT|TITLE>"), "{help}");
        assert!(help.contains("--host <HOST>"), "{help}");
        assert!(help.contains("--serial <DEVICE>"), "{help}");

        let Transfer::System {
            force_vga,
            fast_boot,
            games_view,
            ..
        } = parse(&[
            "system",
            "--force-vga",
            "on",
            "--fast-boot",
            "on",
            "--games-view",
            "grid",
        ])
        .unwrap()
        else {
            panic!("expected system command");
        };
        assert_eq!(force_vga, Some(ToggleSetting::On));
        assert_eq!(fast_boot, Some(ToggleSetting::On));
        assert_eq!(games_view, Some(system::GamesLayout::Grid));
    }

    #[test]
    fn parses_serial_as_an_explicit_transport() {
        let Transfer::List { connection, .. } =
            parse(&["list", "--serial", "/dev/cu.usbserial-VMB1", "A1"]).unwrap()
        else {
            panic!("expected a list over serial");
        };
        assert_eq!(connection.serial.as_deref(), Some("/dev/cu.usbserial-VMB1"));
        assert!(connection.host.is_none());
        for invalid in [
            &["list", "--serial", ""][..],
            &["list", "--serial", "COM3", "--host", "dc.local"][..],
            &["list", "--serial", "COM3", "--port", "17422"][..],
        ] {
            assert!(parse(invalid).is_err(), "accepted {invalid:?}");
        }
    }

    #[test]
    fn parses_list_and_pull_options() {
        let transfer = parse(&[
            "pull",
            "--host",
            "dc.local",
            "--port=17422",
            "--name",
            "Maple Save",
            "my save.vms:d2",
        ])
        .unwrap();
        let Transfer::Pull {
            connection,
            files,
            name: Some(name),
            name_hex: None,
        } = transfer
        else {
            panic!("expected a named pull for an explicit slot");
        };
        assert_eq!(connection.host.as_deref(), Some("dc.local"));
        assert_eq!(connection.port, 17422);
        assert_eq!(files[0].slot.unwrap().to_string(), "D2");
        assert_eq!(files[0].path, Path::new("my save.vms"));
        assert_eq!(&name, b"Maple Save\0\0");

        let Transfer::Pull {
            files,
            name,
            name_hex,
            ..
        } = parse(&["pull"]).unwrap()
        else {
            panic!("expected a pull with defaults");
        };
        assert!(files.is_empty());
        assert!(name.is_none());
        assert!(name_hex.is_none());
        assert!(matches!(
            parse(&["pull", "--name-hex", "580000000000000000000000"]).unwrap(),
            Transfer::Pull {
                name: None,
                name_hex: Some(_),
                ..
            }
        ));
        assert!(matches!(
            parse(&["list", "A1"]).unwrap(),
            Transfer::List {
                slot: Some(Slot {
                    controller: 0,
                    number: 1
                }),
                ..
            }
        ));
        for invalid in [
            &["pull", "--replace"][..],
            &["pull", "--no-replace"][..],
            &["pull", "--output=ignored"][..],
            &["pull", "--name-hex", "invalid"][..],
            &[
                "pull",
                "--name",
                "X",
                "--name-hex",
                "580000000000000000000000",
            ][..],
            &["list", "--name", "X"][..],
        ] {
            assert!(parse(invalid).is_err(), "accepted {invalid:?}");
        }
    }

    #[test]
    fn exact_request_header() {
        let upload = parse(&[
            "push",
            "--host",
            "192.0.2.42",
            "game.vms:d2",
            "--name",
            "TEST 01",
            "--port=17422",
        ])
        .unwrap();
        let Transfer::Push {
            connection,
            files,
            name: Some(name),
            replace,
            no_replace,
            data,
        } = upload
        else {
            panic!("expected a named upload");
        };
        assert_eq!(connection.port, 17422);
        let game: Vec<u8> = (0..1024).map(|i| i as u8).collect();
        let expected = b"VMUP\x02\x03\x02\x01\0\0\x04\0\xb7\x0b\x4c\x26TEST 01\0\0\0\0\0";
        assert_eq!(
            &request_header(
                files[0].slot.unwrap(),
                &name,
                replace || !no_replace,
                data,
                &game
            ),
            expected
        );
    }

    #[test]
    fn replacement_can_be_disabled_and_reenabled() {
        for (flags, should_replace) in [
            (&[][..], true),
            (&["--no-replace"][..], false),
            (&["--replace"][..], true),
            (&["--no-replace", "--replace"][..], true),
            (&["--replace", "--no-replace"][..], false),
        ] {
            let mut argv = vec!["push", "game.vms:A1"];
            argv.extend(flags);
            let Transfer::Push {
                files,
                name: None,
                replace,
                no_replace,
                data,
                ..
            } = parse(&argv).unwrap()
            else {
                panic!("expected an upload using its filename");
            };
            let file = &files[0];
            let header = request_header(
                file.slot.unwrap(),
                &default_upload_name(&file.path),
                replace || !no_replace,
                data,
                &[0; 1024],
            );
            assert_eq!(header[7], u8::from(should_replace));
            assert_eq!(&header[16..], b"game\0\0\0\0\0\0\0\0");
        }
    }

    #[test]
    fn host_and_slot_are_optional() {
        for (args, host, slot) in [
            (&["push", "game.vms"][..], None, None),
            (
                &["push", "--host", "dc.local", "--", "game.vms"][..],
                Some("dc.local"),
                None,
            ),
            (&["push", "game.vms:b2"][..], None, Some("B2")),
        ] {
            let Transfer::Push {
                files, connection, ..
            } = parse(args).unwrap()
            else {
                panic!("expected an upload");
            };
            assert_eq!(connection.host.as_deref(), host);
            assert_eq!(files[0].slot.map(|slot| slot.to_string()).as_deref(), slot);
        }
    }

    #[test]
    fn strips_only_a_terminal_slot_suffix() {
        for (arg, path, slot) in [
            (r"C:\games\exp.vms:D2", r"C:\games\exp.vms", Some("D2")),
            (r"C:\games\exp.vms", r"C:\games\exp.vms", None),
            ("folder:name/save.vms", "folder:name/save.vms", None),
            ("save.vms:notes", "save.vms:notes", None),
            ("game:A1.vms", "game:A1.vms", None),
        ] {
            let file = FileTarget::parse(arg.into()).unwrap();
            assert_eq!(file.path, Path::new(path));
            assert_eq!(file.slot.map(|slot| slot.to_string()).as_deref(), slot);
        }
        #[cfg(windows)]
        {
            let file = FileTarget::parse("C:A1".into()).unwrap();
            assert_eq!(file.path, Path::new("C:A1"));
            assert!(file.slot.is_none());
        }
        #[cfg(unix)]
        {
            use std::os::unix::ffi::OsStringExt;
            let arg = OsString::from_vec(b"save\xff.vms:B2".to_vec());
            let cli = Cli::try_parse_from(["dream-pilot".into(), "push".into(), arg]).unwrap();
            let Transfer::Push { files, .. } = cli.into_transfer().unwrap() else {
                panic!("expected upload to preserve its non-UTF-8 filename");
            };
            let file = &files[0];
            assert_eq!(file.path.as_os_str().as_encoded_bytes(), b"save\xff.vms");
            assert_eq!(file.slot.unwrap().to_string(), "B2");
        }
    }

    #[test]
    fn batch_push_and_pull_reserve_explicit_slots_before_assigning_others() {
        let upload = parse(&[
            "push",
            "--data",
            "--",
            "downloads/Maple Save.vms",
            "clock-experiment.vms:A1",
            "third.vms",
        ])
        .unwrap();
        let Transfer::Push {
            files,
            name: None,
            data: true,
            ..
        } = upload
        else {
            panic!("expected a batch with derived names");
        };
        assert_eq!(files.len(), 3);
        assert_eq!(default_upload_name(&files[0].path), "Maple_Save");
        assert_eq!(default_upload_name(&files[1].path), "clock-experi");
        assert_eq!(files[1].path, Path::new("clock-experiment.vms"));

        let occupied = parse_slot_mask("a9").unwrap();
        let slots = assign_slots(&files, &occupied).unwrap();
        assert_eq!(
            slots.iter().map(Slot::to_string).collect::<Vec<_>>(),
            ["B2", "A1", "C2"]
        );
        let pull = parse(&["pull", "first.vms:B2", "second.vms", "third.vms:A1"]).unwrap();
        let Transfer::Pull { files, .. } = pull else {
            panic!("expected a batch pull");
        };
        let slots = assign_slots(&files, &occupied).unwrap();
        assert_eq!(
            slots.iter().map(Slot::to_string).collect::<Vec<_>>(),
            ["B2", "C2", "A1"]
        );
        assert_eq!(
            assign_slots(&files, &parse_slot_mask("a1").unwrap()).unwrap_err(),
            "no VMU in requested slot B2"
        );
        assert!(assign_slots(&files, &parse_slot_mask("09").unwrap())
            .unwrap_err()
            .contains("only 2 are occupied"));
    }

    #[test]
    fn data_upload_sets_the_type_bit_and_keeps_bytes_unchanged() {
        let upload = parse(&["push", "--data", "game.vms:A1"]).unwrap();
        let Transfer::Push {
            files,
            replace,
            no_replace,
            data,
            ..
        } = upload
        else {
            panic!("expected an upload");
        };
        let file = &files[0];
        let header = request_header(
            file.slot.unwrap(),
            &default_upload_name(&file.path),
            replace || !no_replace,
            data,
            &[0; BLOCK_SIZE],
        );
        assert_eq!(&header[..12], b"VMUP\x02\x00\x01\x03\0\0\x02\0");

        let path =
            std::env::temp_dir().join(format!("dream-pilot-upload-test-{}.vms", std::process::id()));
        let vms: Vec<_> = (0..3 * BLOCK_SIZE)
            .map(|offset| (offset * 17 + offset / BLOCK_SIZE) as u8)
            .collect();
        let mut fixture = File::options()
            .create_new(true)
            .write(true)
            .open(&path)
            .unwrap();
        fixture.write_all(&vms).unwrap();
        drop(fixture);
        let bytes = read_upload(&path, false);
        std::fs::remove_file(&path).unwrap();
        assert_eq!(bytes.unwrap(), vms);
    }

    #[test]
    fn a_single_receiver_needs_no_input() {
        let address = Ipv4Addr::new(192, 0, 2, 42);
        assert_eq!(
            choose(&[address], &RECEIVER, false, io::empty(), io::sink()).unwrap(),
            address
        );
        assert!(choose::<Ipv4Addr>(&[], &RECEIVER, false, io::empty(), io::sink()).is_err());
    }

    #[test]
    fn multiple_receivers_require_a_choice() {
        let addresses = [Ipv4Addr::new(192, 0, 2, 1), Ipv4Addr::new(192, 0, 2, 42)];
        let mut menu = Vec::new();
        let chosen = choose(&addresses, &RECEIVER, true, &b"0\n2\n"[..], &mut menu).unwrap();
        assert_eq!(chosen, addresses[1]);
        let menu = String::from_utf8(menu).unwrap();
        assert!(menu.contains("1) 192.0.2.1\n  2) 192.0.2.42"));
        assert!(menu.contains("Enter one of the listed numbers."));

        assert!(choose(&addresses, &RECEIVER, false, &b"2\n"[..], io::sink()).is_err());
        assert!(choose(&addresses, &RECEIVER, true, &b"q\n"[..], io::sink()).is_err());
        assert!(choose(&addresses, &RECEIVER, true, io::empty(), io::sink()).is_err());
    }

    #[test]
    fn maps_inventory_bits_to_physical_slots() {
        let slots = parse_slot_mask("FF").unwrap();
        let names: Vec<_> = slots.iter().map(Slot::to_string).collect();
        assert_eq!(names, ["A1", "A2", "B1", "B2", "C1", "C2", "D1", "D2"]);
        assert!(parse_slot_mask("00").unwrap().is_empty());
        for invalid in ["", "8", "GG", "+1", "100", "FF "] {
            assert!(parse_slot_mask(invalid).is_err());
        }
    }

    #[test]
    fn picks_only_from_connected_vmus() {
        let slots = parse_slot_mask("81").unwrap();
        let mut menu = Vec::new();
        let chosen = choose(&slots, &VMU, true, &b"2\n"[..], &mut menu).unwrap();
        assert_eq!(chosen.to_string(), "D2");
        assert!(String::from_utf8(menu).unwrap().contains("1) A1\n  2) D2"));
        assert!(choose(&slots, &VMU, false, io::empty(), io::sink())
            .unwrap_err()
            .to_string()
            .contains("game.vms:A1"));
        let only_slot = parse_slot_mask("08").unwrap();
        assert_eq!(
            choose(&only_slot, &VMU, false, io::empty(), io::sink())
                .unwrap()
                .to_string(),
            "B2"
        );
    }

    #[test]
    fn rejects_invalid_arguments() {
        for slot in ["A0", "A3", "E1", "AA1", "Ｄ2"] {
            assert!(parse(&["list", slot]).is_err());
        }
        for name in [".", "..", "A/B", "name-too-long", "mémoire"] {
            assert!(parse(&["push", "game.vms:A1", "--name", name]).is_err());
        }
        for port in ["0", "65536", "not-a-port"] {
            assert!(parse(&["push", "game.vms:A1", "--port", port]).is_err());
        }
        for invalid in [
            &["game.vms"][..],
            &["push"][..],
            &["push", ":A1"][..],
            &["push", "game.vms", "other.vms", "--name", "MYGAME"][..],
            &["push", "game.vms:A1", "other.vms:a1"][..],
            &["pull", "game.vms:B2", "other.vms:b2"][..],
            &["list", "A1", "B2"][..],
            &["list", "--host", ""][..],
            &["push", "1", "2", "3", "4", "5", "6", "7", "8", "9"][..],
            &["pull", "1", "2", "3", "4", "5", "6", "7", "8", "9"][..],
        ] {
            assert!(parse(invalid).is_err(), "accepted {invalid:?}");
        }
    }

    #[test]
    fn returns_the_first_complete_status_line() {
        assert_eq!(
            read_reply(&b"OK installed D2\nignored"[..]).unwrap(),
            "installed D2"
        );
        assert_eq!(
            read_reply(&b"ERR D2: No VMU in that slot.\n"[..]).unwrap_err(),
            "D2: No VMU in that slot."
        );
    }

    #[test]
    fn rejects_incomplete_or_invalid_replies() {
        for response in [
            &b""[..],
            b"OK incomplete",
            b"OK \n",
            b"unexpected\n",
            b"OK \xff\n",
        ] {
            assert!(read_reply(response).is_err());
        }
        let oversized = format!("OK {}\n", "a".repeat(MAX_REPLY_SIZE));
        assert!(read_reply(oversized.as_bytes()).is_err());
    }
}
