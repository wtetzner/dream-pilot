use crate::connection::Endpoint;
use crate::{files, read_reply, HEADER_SIZE};
use std::fmt;
use std::io::BufRead;

pub(super) const MIN_YEAR: u16 = 1970;
pub(super) const MAX_YEAR: u16 = 2085;
pub(super) const MAX_NAME_LEN: usize = 32;
pub(super) const MAX_HOSTNAME_LEN: usize = 23;

pub(super) fn validate_console_name(raw: &str) -> Result<String, String> {
    let trimmed = raw.trim();
    if trimmed.len() > MAX_NAME_LEN {
        return Err(format!(
            "console name must be at most {MAX_NAME_LEN} characters"
        ));
    }
    if !trimmed.bytes().all(|b| (0x20..=0x7e).contains(&b)) {
        return Err("console name must contain printable ASCII characters only".into());
    }
    Ok(trimmed.to_owned())
}

pub(super) fn validate_hostname(raw: &str) -> Result<String, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Ok(String::new());
    }
    if trimmed.len() > MAX_HOSTNAME_LEN {
        return Err(format!(
            "hostname must be at most {MAX_HOSTNAME_LEN} characters"
        ));
    }
    if trimmed.starts_with(['-', '.']) || trimmed.ends_with(['-', '.']) {
        return Err("hostname cannot start or end with '-' or '.'".into());
    }
    if !trimmed
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'.' | b'_'))
    {
        return Err("hostname may contain only letters, digits, '-', '.', and '_'".into());
    }
    Ok(trimmed.to_owned())
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum NetworkKind {
    Ethernet,
    Modem,
    None,
}

impl fmt::Display for NetworkKind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Ethernet => f.write_str("Ethernet adapter"),
            Self::Modem => f.write_str("DreamPi modem"),
            Self::None => f.write_str("None"),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum SerialKind {
    Ready,
    InUse,
    None,
}

impl fmt::Display for SerialKind {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Ready => f.write_str("Ready (57600 baud 8N1)"),
            Self::InUse => f.write_str("Reserved by dcload-serial"),
            Self::None => f.write_str("Unavailable"),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum ClockStatus {
    Manual,
    Offline,
    Syncing,
    Retrying,
    Synced,
}

impl fmt::Display for ClockStatus {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Manual => f.write_str("Manual"),
            Self::Offline => f.write_str("NTP / Offline"),
            Self::Syncing => f.write_str("NTP / Syncing"),
            Self::Retrying => f.write_str("NTP / Retrying"),
            Self::Synced => f.write_str("NTP / Synchronized"),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum CheckpointFlashStatus {
    Ok,
    Missing,
    Full,
    Error,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum BiosLanguage {
    Japanese = 0,
    English = 1,
    German = 2,
    French = 3,
    Spanish = 4,
    Italian = 5,
}

impl BiosLanguage {
    pub(super) const ALL: [Self; 6] = [
        Self::Japanese,
        Self::English,
        Self::German,
        Self::French,
        Self::Spanish,
        Self::Italian,
    ];

    pub(super) fn from_index(value: u8) -> Option<Self> {
        Self::ALL.get(value as usize).copied()
    }

    pub(super) fn as_str(self) -> &'static str {
        match self {
            Self::Japanese => "Japanese",
            Self::English => "English",
            Self::German => "German",
            Self::French => "French",
            Self::Spanish => "Spanish",
            Self::Italian => "Italian",
        }
    }

    pub(super) fn parse(value: &str) -> Result<Self, String> {
        let lower = value.trim().to_ascii_lowercase();
        for lang in Self::ALL {
            if lang.as_str().to_ascii_lowercase() == lower {
                return Ok(lang);
            }
        }
        Err(format!(
            "unknown BIOS language {value:?} (expected japanese, english, german, french, spanish, or italian)"
        ))
    }
}

impl fmt::Display for BiosLanguage {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct LocalDateTime {
    pub year: u16,
    pub month: u8,
    pub day: u8,
    pub hour: u8,
    pub minute: u8,
}

pub(super) fn days_in_month(year: u16, month: u8) -> u8 {
    match month {
        1 | 3 | 5 | 7 | 8 | 10 | 12 => 31,
        4 | 6 | 9 | 11 => 30,
        2 => {
            if (year % 4 == 0 && year % 100 != 0) || year % 400 == 0 {
                29
            } else {
                28
            }
        }
        _ => 0,
    }
}

impl LocalDateTime {
    pub(super) fn validate(self) -> Result<Self, String> {
        if !(MIN_YEAR..=MAX_YEAR).contains(&self.year) {
            return Err(format!("year must be between {MIN_YEAR} and {MAX_YEAR}"));
        }
        if !(1..=12).contains(&self.month) {
            return Err("month must be between 1 and 12".into());
        }
        let max_day = days_in_month(self.year, self.month);
        if self.day == 0 || self.day > max_day {
            return Err(format!(
                "day must be between 1 and {max_day} for {:04}-{:02}",
                self.year, self.month
            ));
        }
        if self.hour > 23 {
            return Err("hour must be between 0 and 23".into());
        }
        if self.minute > 59 {
            return Err("minute must be between 0 and 59".into());
        }
        Ok(self)
    }

    pub(super) fn parse(value: &str) -> Result<Self, String> {
        let trimmed = value.trim();
        let (date, time) = trimmed
            .split_once('T')
            .or_else(|| trimmed.split_once(' '))
            .ok_or_else(|| "expected date and time as YYYY-MM-DD HH:MM".to_owned())?;
        let mut date_parts = date.split('-');
        let year = date_parts
            .next()
            .and_then(|s| s.parse::<u16>().ok())
            .ok_or_else(|| "invalid year (expected YYYY-MM-DD HH:MM)".to_owned())?;
        let month = date_parts
            .next()
            .and_then(|s| s.parse::<u8>().ok())
            .ok_or_else(|| "invalid month (expected YYYY-MM-DD HH:MM)".to_owned())?;
        let day = date_parts
            .next()
            .and_then(|s| s.parse::<u8>().ok())
            .ok_or_else(|| "invalid day (expected YYYY-MM-DD HH:MM)".to_owned())?;
        if date_parts.next().is_some() {
            return Err("expected date and time as YYYY-MM-DD HH:MM".into());
        }
        let mut time_parts = time.trim().split(':');
        let hour = time_parts
            .next()
            .and_then(|s| s.parse::<u8>().ok())
            .ok_or_else(|| "invalid hour (expected HH:MM)".to_owned())?;
        let minute = time_parts
            .next()
            .and_then(|s| s.parse::<u8>().ok())
            .ok_or_else(|| "invalid minute (expected HH:MM)".to_owned())?;
        if let Some(sec) = time_parts.next() {
            // Allow an optional :SS suffix (Dreamcast manual set rounds to :00).
            if sec.parse::<u8>().ok().is_none_or(|s| s > 59) || time_parts.next().is_some() {
                return Err("expected time as HH:MM".into());
            }
        }
        Self {
            year,
            month,
            day,
            hour,
            minute,
        }
        .validate()
    }

    pub(super) fn host_local_now() -> Result<Self, String> {
        #[cfg(unix)]
        {
            #[repr(C)]
            struct TmPrefix {
                tm_sec: i32,
                tm_min: i32,
                tm_hour: i32,
                tm_mday: i32,
                tm_mon: i32,
                tm_year: i32,
            }
            unsafe extern "C" {
                fn time(tloc: *mut i64) -> i64;
                fn localtime_r(timep: *const i64, result: *mut u8) -> *mut u8;
            }
            let now = unsafe { time(std::ptr::null_mut()) };
            if now < 0 {
                return Err("could not read host system clock".into());
            }
            let mut buf = [0u64; 16];
            let ptr = unsafe { localtime_r(&now, buf.as_mut_ptr().cast::<u8>()) };
            if ptr.is_null() {
                return Err("could not convert host local time".into());
            }
            let tm = unsafe { &*buf.as_ptr().cast::<TmPrefix>() };
            return Self {
                year: (tm.tm_year + 1900) as u16,
                month: (tm.tm_mon + 1) as u8,
                day: tm.tm_mday as u8,
                hour: tm.tm_hour as u8,
                minute: tm.tm_min as u8,
            }
            .validate();
        }
        #[cfg(windows)]
        {
            #[repr(C)]
            struct SystemTimeWin {
                year: u16,
                month: u16,
                day_of_week: u16,
                day: u16,
                hour: u16,
                minute: u16,
                second: u16,
                milliseconds: u16,
            }
            unsafe extern "system" {
                fn GetLocalTime(st: *mut SystemTimeWin);
            }
            let mut st = SystemTimeWin {
                year: 0,
                month: 0,
                day_of_week: 0,
                day: 0,
                hour: 0,
                minute: 0,
                second: 0,
                milliseconds: 0,
            };
            unsafe { GetLocalTime(&mut st) };
            return Self {
                year: st.year,
                month: st.month as u8,
                day: st.day as u8,
                hour: st.hour as u8,
                minute: st.minute as u8,
            }
            .validate();
        }
        #[cfg(not(any(unix, windows)))]
        {
            Err("reading host local time is not supported on this platform".into())
        }
    }
}

impl fmt::Display for LocalDateTime {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "{:04}-{:02}-{:02} {:02}:{:02}",
            self.year, self.month, self.day, self.hour, self.minute
        )
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum GamesLayout {
    List = 0,
    Grid = 1,
    Compact = 2,
    Carousel = 3,
    Large = 4,
}

impl GamesLayout {
    pub(super) const ALL: [Self; 5] = [
        Self::List,
        Self::Grid,
        Self::Compact,
        Self::Carousel,
        Self::Large,
    ];

    pub(super) fn from_index(value: u8) -> Option<Self> {
        Self::ALL.get(value as usize).copied()
    }

    pub(super) fn as_str(self) -> &'static str {
        match self {
            Self::List => "List",
            Self::Grid => "Cover Grid",
            Self::Compact => "Compact",
            Self::Carousel => "Carousel",
            Self::Large => "Large Covers",
        }
    }

    pub(super) fn parse(value: &str) -> Result<Self, String> {
        match value.trim().to_ascii_lowercase().as_str() {
            "list" => Ok(Self::List),
            "grid" | "cover-grid" | "cover_grid" | "covers" => Ok(Self::Grid),
            "compact" | "table" => Ok(Self::Compact),
            "carousel" | "hero" => Ok(Self::Carousel),
            "large" | "large-covers" | "large_covers" | "wide" => Ok(Self::Large),
            _ => Err(format!(
                "unknown games view {value:?} (expected list, grid, compact, carousel, or large)"
            )),
        }
    }
}

impl fmt::Display for GamesLayout {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct SystemState {
    pub receiver_id: Option<[u8; 8]>,
    pub console_id: Option<u64>,
    pub mac: Option<String>,
    pub name: Option<String>,
    pub hostname: Option<String>,
    pub network: NetworkKind,
    pub net_ready: bool,
    pub waiting_dial: bool,
    pub modem_connected: bool,
    pub ip: Option<String>,
    pub serial: SerialKind,
    pub gdemu: bool,
    pub ntp_enabled: bool,
    pub clock_status: ClockStatus,
    pub local_time: Option<LocalDateTime>,
    pub timezone: String,
    pub checkpoint: bool,
    pub checkpoint_status: CheckpointFlashStatus,
    pub bios_available: bool,
    pub language: BiosLanguage,
    pub stereo: bool,
    pub autostart: bool,
    pub vga_cable: Option<bool>,
    pub force_vga: Option<bool>,
    pub fast_boot: Option<bool>,
    pub games_view: Option<GamesLayout>,
}

impl SystemState {
    pub(super) fn checkpoint_summary(&self) -> &'static str {
        if !self.checkpoint {
            return "Off";
        }
        match self.checkpoint_status {
            CheckpointFlashStatus::Ok => "On / Current",
            CheckpointFlashStatus::Missing if self.clock_status == ClockStatus::Synced => {
                "On / No BIOS record"
            }
            CheckpointFlashStatus::Missing => "On",
            CheckpointFlashStatus::Full => "On / Flash full",
            CheckpointFlashStatus::Error => "On / Update failed",
        }
    }
}

fn system_request(sub: u8, payload: &[u8]) -> [u8; HEADER_SIZE] {
    let mut bytes = [0u8; HEADER_SIZE];
    bytes[..4].copy_from_slice(b"SYST");
    bytes[4] = sub;
    bytes[5..5 + payload.len()].copy_from_slice(payload);
    bytes
}

fn decode_hex_id(hex: &str) -> Option<[u8; 8]> {
    if hex.len() != 16 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
        return None;
    }
    let mut out = [0u8; 8];
    for (i, slot) in out.iter_mut().enumerate() {
        *slot = u8::from_str_radix(&hex[2 * i..2 * i + 2], 16).ok()?;
    }
    Some(out)
}

fn percent_decode(value: &str) -> Result<String, String> {
    let bytes = value.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' {
            if i + 2 >= bytes.len() {
                return Err("Dreamcast returned an invalid percent-encoded field".into());
            }
            let hex = std::str::from_utf8(&bytes[i + 1..i + 3])
                .map_err(|_| "Dreamcast returned invalid UTF-8")?;
            let byte = u8::from_str_radix(hex, 16)
                .map_err(|_| "Dreamcast returned an invalid percent-encoded field")?;
            out.push(byte);
            i += 3;
        } else {
            out.push(bytes[i]);
            i += 1;
        }
    }
    String::from_utf8(out).map_err(|_| "Dreamcast returned invalid UTF-8".into())
}

fn parse_system_state(line: &str) -> Result<SystemState, String> {
    let mut receiver_id = None;
    let mut console_id = None;
    let mut mac = None;
    let mut name = None;
    let mut hostname = None;
    let mut network = None;
    let mut net_ready = false;
    let mut waiting_dial = false;
    let mut modem_connected = false;
    let mut ip = None;
    let mut serial = SerialKind::None;
    let mut gdemu = false;
    let mut ntp_enabled = true;
    let mut clock_status = None;
    let mut local_time = None;
    let mut timezone = None;
    let mut checkpoint = None;
    let mut checkpoint_status = CheckpointFlashStatus::Missing;
    let mut bios_available = false;
    let mut language = BiosLanguage::English;
    let mut stereo = true;
    let mut autostart = true;
    let mut vga_cable = None;
    let mut force_vga = None;
    let mut fast_boot = None;
    let mut games_view = None;

    for token in line.split_ascii_whitespace() {
        let Some((key, value)) = token.split_once('=') else {
            return Err("Dreamcast returned an invalid system status field".into());
        };
        match key {
            "id" => receiver_id = decode_hex_id(value),
            "cid" => {
                if value.len() == 16 && value.bytes().all(|b| b.is_ascii_hexdigit()) {
                    if let Ok(parsed) = u64::from_str_radix(value, 16) {
                        if parsed != 0 && parsed != u64::MAX {
                            console_id = Some(parsed);
                        }
                    }
                }
            }
            "mac" => {
                if !value.is_empty() && value != "none" {
                    mac = Some(value.to_ascii_uppercase());
                }
            }
            "name" => {
                let decoded = percent_decode(value)?;
                if !decoded.is_empty() {
                    name = Some(decoded);
                }
            }
            "host" => {
                let decoded = percent_decode(value)?;
                if !decoded.is_empty() {
                    hostname = Some(decoded);
                }
            }
            "net" => {
                network = Some(match value {
                    "ethernet" => NetworkKind::Ethernet,
                    "modem" => NetworkKind::Modem,
                    "none" => NetworkKind::None,
                    _ => return Err("Dreamcast returned an invalid network type".into()),
                });
            }
            "net_ready" => net_ready = value == "1",
            "waiting_dial" => waiting_dial = value == "1",
            "modem_conn" => modem_connected = value == "1",
            "ip" => {
                ip = if value == "none" {
                    None
                } else {
                    Some(value.to_owned())
                };
            }
            "serial" => {
                serial = match value {
                    "ready" => SerialKind::Ready,
                    "in_use" => SerialKind::InUse,
                    "none" => SerialKind::None,
                    _ => return Err("Dreamcast returned an invalid serial status".into()),
                };
            }
            "gdemu" => gdemu = value == "1",
            "ntp" => ntp_enabled = value == "1",
            "clock" => {
                clock_status = Some(match value {
                    "manual" => ClockStatus::Manual,
                    "offline" => ClockStatus::Offline,
                    "syncing" => ClockStatus::Syncing,
                    "retrying" => ClockStatus::Retrying,
                    "synced" => ClockStatus::Synced,
                    _ => return Err("Dreamcast returned an invalid clock status".into()),
                });
            }
            "time" => {
                local_time = if value == "unknown" {
                    None
                } else {
                    Some(LocalDateTime::parse(value)?)
                };
            }
            "zone" => timezone = Some(value.to_owned()),
            "cp" => {
                checkpoint = Some(match value {
                    "off" | "skip" => false,
                    "on" => true,
                    _ => return Err("Dreamcast returned an invalid checkpoint setting".into()),
                });
            }
            "cp_status" => {
                checkpoint_status = match value {
                    "ok" => CheckpointFlashStatus::Ok,
                    "missing" => CheckpointFlashStatus::Missing,
                    "full" => CheckpointFlashStatus::Full,
                    "error" => CheckpointFlashStatus::Error,
                    _ => return Err("Dreamcast returned an invalid checkpoint status".into()),
                };
            }
            "bios" => bios_available = value == "1",
            "lang" => {
                let raw = value
                    .parse::<u8>()
                    .map_err(|_| "Dreamcast returned an invalid BIOS language")?;
                language = BiosLanguage::from_index(raw)
                    .ok_or("Dreamcast returned an out-of-range BIOS language")?;
            }
            "stereo" => stereo = value == "1",
            "autostart" => autostart = value == "1",
            "vga_cable" => vga_cable = Some(value == "1"),
            "force_vga" => force_vga = Some(value == "1"),
            "fast_boot" => fast_boot = Some(value == "1"),
            "games_view" => {
                if let Ok(idx) = value.parse::<u8>() {
                    games_view = GamesLayout::from_index(idx);
                }
            }
            _ => {}
        }
    }

    Ok(SystemState {
        receiver_id,
        console_id,
        mac,
        name,
        hostname,
        network: network.ok_or("Dreamcast returned an incomplete system status")?,
        net_ready,
        waiting_dial,
        modem_connected,
        ip,
        serial,
        gdemu,
        ntp_enabled,
        clock_status: clock_status.ok_or("Dreamcast returned an incomplete clock status")?,
        local_time,
        timezone: timezone.ok_or("Dreamcast returned no time zone")?,
        checkpoint: checkpoint.ok_or("Dreamcast returned no checkpoint setting")?,
        checkpoint_status,
        bios_available,
        language,
        stereo,
        autostart,
        vga_cable,
        force_vga,
        fast_boot,
        games_view,
    })
}

fn read_system_reply(input: impl BufRead) -> Result<SystemState, String> {
    match read_reply(input) {
        Ok(line) => parse_system_state(&line),
        Err(error)
            if error == "Unsupported upload protocol. Update the receiver and uploader together."
                || error == "Upload header incomplete or timed out" =>
        {
            Err("The receiver does not support system settings. Boot the current DreamPilot receiver.".into())
        }
        Err(error) => Err(error),
    }
}

pub(super) fn query(receiver: &mut Endpoint) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(0, &[]))?;
    read_system_reply(input)
}

pub(super) fn set_ntp(receiver: &mut Endpoint, enabled: bool) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(1, &[u8::from(enabled)]))?;
    read_system_reply(input)
}

pub(super) fn set_manual_clock(
    receiver: &mut Endpoint,
    dt: LocalDateTime,
) -> Result<SystemState, String> {
    let dt = dt.validate()?;
    let y = dt.year.to_be_bytes();
    let payload = [y[0], y[1], dt.month, dt.day, dt.hour, dt.minute];
    let input = files::send_request(receiver.connect()?, &system_request(2, &payload))?;
    read_system_reply(input)
}

pub(super) fn set_language(
    receiver: &mut Endpoint,
    language: BiosLanguage,
) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(3, &[language as u8]))?;
    read_system_reply(input)
}

pub(super) fn set_audio(receiver: &mut Endpoint, stereo: bool) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(4, &[u8::from(stereo)]))?;
    read_system_reply(input)
}

pub(super) fn set_autostart(
    receiver: &mut Endpoint,
    autostart: bool,
) -> Result<SystemState, String> {
    let input = files::send_request(
        receiver.connect()?,
        &system_request(5, &[u8::from(autostart)]),
    )?;
    read_system_reply(input)
}

pub(super) fn set_name(receiver: &mut Endpoint, raw: &str) -> Result<SystemState, String> {
    let name = validate_console_name(raw)?;
    let mut req = Vec::with_capacity(HEADER_SIZE + name.len());
    req.extend_from_slice(&system_request(7, &[name.len() as u8]));
    req.extend_from_slice(name.as_bytes());
    let input = files::send_request(receiver.connect()?, &req)?;
    read_system_reply(input)
}

pub(super) fn set_hostname(receiver: &mut Endpoint, raw: &str) -> Result<SystemState, String> {
    let host = validate_hostname(raw)?;
    let mut req = Vec::with_capacity(HEADER_SIZE + host.len());
    req.extend_from_slice(&system_request(8, &[host.len() as u8]));
    req.extend_from_slice(host.as_bytes());
    let input = files::send_request(receiver.connect()?, &req)?;
    read_system_reply(input)
}

pub(super) fn set_force_vga(
    receiver: &mut Endpoint,
    enabled: bool,
) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(9, &[u8::from(enabled)]))?;
    read_system_reply(input)
}

pub(super) fn set_fast_boot(
    receiver: &mut Endpoint,
    enabled: bool,
) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(11, &[u8::from(enabled)]))?;
    read_system_reply(input)
}

pub(super) fn set_games_view(
    receiver: &mut Endpoint,
    layout: GamesLayout,
) -> Result<SystemState, String> {
    let input = files::send_request(receiver.connect()?, &system_request(10, &[layout as u8]))?;
    read_system_reply(input)
}

pub(super) fn exit_bios(receiver: &mut Endpoint) -> Result<String, String> {
    let input = files::send_request(receiver.connect()?, &system_request(6, &[]))?;
    match read_reply(input) {
        Ok(message) => Ok(message),
        Err(error)
            if error == "Unsupported upload protocol. Update the receiver and uploader together."
                || error == "Upload header incomplete or timed out" =>
        {
            Err("The receiver does not support exiting to the BIOS remotely. Boot the current DreamPilot receiver.".into())
        }
        Err(error) => Err(error),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_system_requests() {
        let q = system_request(0, &[]);
        assert_eq!(q.len(), HEADER_SIZE);
        assert_eq!(&q[..5], b"SYST\0");
        assert!(q[5..].iter().all(|&b| b == 0));

        let dt = LocalDateTime::parse("2026-12-23 14:45").unwrap();
        let y = dt.year.to_be_bytes();
        let m = system_request(2, &[y[0], y[1], dt.month, dt.day, dt.hour, dt.minute]);
        assert_eq!(&m[..11], &[b'S', b'Y', b'S', b'T', 2, 0x07, 0xEA, 12, 23, 14, 45]);
        assert!(m[11..].iter().all(|&b| b == 0));
    }

    #[test]
    fn validates_and_parses_local_dates() {
        assert_eq!(
            LocalDateTime::parse("2024-02-29T23:59").unwrap(),
            LocalDateTime {
                year: 2024,
                month: 2,
                day: 29,
                hour: 23,
                minute: 59
            }
        );
        assert_eq!(
            LocalDateTime::parse("2026-03-08 06:59:30").unwrap().to_string(),
            "2026-03-08 06:59"
        );
        assert!(LocalDateTime::parse("2025-02-29 12:00").is_err());
        assert!(LocalDateTime::parse("1969-12-31 23:59").is_err());
        assert!(LocalDateTime::parse("2086-01-01 00:00").is_err());
        assert!(LocalDateTime::parse("2026-12-23 24:00").is_err());
        assert!(LocalDateTime::host_local_now().is_ok());
    }

    #[test]
    fn parses_system_state_reply_and_handles_legacy() {
        let reply = b"OK id=0123456789abcdef net=ethernet net_ready=1 waiting_dial=0 modem_conn=0 ip=192.168.1.42 serial=ready gdemu=1 ntp=1 clock=synced time=2026-12-23T14:45 zone=America/New_York cp=on cp_status=ok bios=1 lang=1 stereo=1 autostart=0\n";
        let state = read_system_reply(&reply[..]).unwrap();
        assert_eq!(
            state.receiver_id,
            Some([0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef])
        );
        assert_eq!(state.network, NetworkKind::Ethernet);
        assert!(state.net_ready && !state.waiting_dial && !state.modem_connected);
        assert_eq!(state.ip.as_deref(), Some("192.168.1.42"));
        assert_eq!(state.serial, SerialKind::Ready);
        assert!(state.gdemu && state.ntp_enabled);
        assert_eq!(state.clock_status, ClockStatus::Synced);
        assert_eq!(state.local_time.unwrap().to_string(), "2026-12-23 14:45");
        assert_eq!(state.timezone, "America/New_York");
        assert!(state.checkpoint);
        assert_eq!(state.checkpoint_status, CheckpointFlashStatus::Ok);
        assert_eq!(state.checkpoint_summary(), "On / Current");
        assert!(state.bios_available && state.language == BiosLanguage::English);
        assert!(state.stereo && !state.autostart);

        let legacy = read_system_reply(
            &b"ERR Unsupported upload protocol. Update the receiver and uploader together.\n"[..],
        )
        .unwrap_err();
        assert!(legacy.contains("does not support system settings"));

        let reply_id = b"OK id=0123456789abcdef net=ethernet net_ready=1 waiting_dial=0 modem_conn=0 ip=192.168.1.42 serial=ready gdemu=1 ntp=1 clock=synced time=2026-12-23T14:45 zone=UTC cp=on cp_status=ok bios=1 lang=1 stereo=1 autostart=1 cid=0123456789ABCDEF mac=00:d0:f1:12:34:56 name=Living%20Room%20%251 host=dc-living vga_cable=1 force_vga=1 fast_boot=1 games_view=2\n";
        let with_id = read_system_reply(&reply_id[..]).unwrap();
        assert_eq!(with_id.console_id, Some(0x0123_4567_89ab_cdef));
        assert_eq!(with_id.mac.as_deref(), Some("00:D0:F1:12:34:56"));
        assert_eq!(with_id.name.as_deref(), Some("Living Room %1"));
        assert_eq!(with_id.hostname.as_deref(), Some("dc-living"));
        assert_eq!(with_id.vga_cable, Some(true));
        assert_eq!(with_id.force_vga, Some(true));
        assert_eq!(with_id.fast_boot, Some(true));
        assert_eq!(with_id.games_view, Some(GamesLayout::Compact));
        assert_eq!(state.vga_cable, None);
        assert_eq!(state.force_vga, None);
        assert_eq!(state.fast_boot, None);
        assert_eq!(state.games_view, None);

        assert_eq!(GamesLayout::parse("list").unwrap(), GamesLayout::List);
        assert_eq!(GamesLayout::parse("grid").unwrap(), GamesLayout::Grid);
        assert_eq!(GamesLayout::parse("compact").unwrap(), GamesLayout::Compact);
        assert_eq!(GamesLayout::parse("carousel").unwrap(), GamesLayout::Carousel);
        assert_eq!(GamesLayout::parse("large").unwrap(), GamesLayout::Large);
        assert!(GamesLayout::parse("bogus").is_err());

        let vga_req = system_request(9, &[1]);
        assert_eq!(&vga_req[..6], b"SYST\x09\x01");
        assert!(vga_req[6..].iter().all(|&b| b == 0));
        let view_req = system_request(10, &[GamesLayout::Grid as u8]);
        assert_eq!(&view_req[..6], b"SYST\x0a\x01");
        assert!(view_req[6..].iter().all(|&b| b == 0));
        let fast_req = system_request(11, &[1]);
        assert_eq!(&fast_req[..6], b"SYST\x0b\x01");
        assert!(fast_req[6..].iter().all(|&b| b == 0));
    }

    #[test]
    fn validates_console_name_and_hostname() {
        assert_eq!(validate_console_name("  Living Room DC  ").unwrap(), "Living Room DC");
        assert_eq!(validate_console_name("   ").unwrap(), "");
        assert!(validate_console_name(&"a".repeat(33)).is_err());
        assert!(validate_console_name("bad\tname").is_err());

        assert_eq!(validate_hostname("  dc-living  ").unwrap(), "dc-living");
        assert_eq!(validate_hostname("").unwrap(), "");
        assert!(validate_hostname("-bad").is_err());
        assert!(validate_hostname("bad.").is_err());
        assert!(validate_hostname("has space").is_err());
        assert!(validate_hostname(&"a".repeat(24)).is_err());
    }
}
