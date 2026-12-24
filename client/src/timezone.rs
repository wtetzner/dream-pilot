use crate::connection::Endpoint;
use crate::{files, read_reply};
use std::io::BufRead;

const MAX_ZONE_LENGTH: usize = 63;

pub(super) fn names() -> impl Iterator<Item = &'static str> {
    include_str!("../assets/timezones.txt").lines()
}

pub(super) fn parse_offset(value: &str) -> Result<String, String> {
    let error = || "expected a UTC offset from -12:00 through +14:00, such as +05:30".to_owned();
    let value = value.trim();
    let signed = value.strip_prefix("UTC").unwrap_or(value);
    let (negative, magnitude) = if let Some(value) = signed.strip_prefix('-') {
        (true, value)
    } else if let Some(value) = signed.strip_prefix('+') {
        (false, value)
    } else {
        return Err(error());
    };
    let (hours, minutes) = magnitude.split_once(':').unwrap_or((magnitude, "00"));
    if hours.is_empty()
        || hours.len() > 2
        || minutes.len() != 2
        || !hours.bytes().all(|byte| byte.is_ascii_digit())
        || !minutes.bytes().all(|byte| byte.is_ascii_digit())
    {
        return Err(error());
    }
    let hours: u16 = hours.parse().map_err(|_| error())?;
    let minutes: u16 = minutes.parse().map_err(|_| error())?;
    let limit = if negative { 12 * 60 } else { 14 * 60 };
    if minutes >= 60 || hours * 60 + minutes > limit {
        return Err(error());
    }
    let sign = if negative && (hours != 0 || minutes != 0) {
        '-'
    } else {
        '+'
    };
    Ok(format!("UTC{sign}{hours:02}:{minutes:02}"))
}

pub(super) fn parse_zone(value: &str) -> Result<String, String> {
    if names().any(|zone| zone == value) {
        return Ok(value.to_owned());
    }
    if value.starts_with(['+', '-']) || value.starts_with("UTC+") || value.starts_with("UTC-") {
        return parse_offset(value);
    }
    Err(format!(
        "unknown time zone {value:?}. Use timezone --list to see available zones."
    ))
}

fn request(zone: Option<&str>) -> Result<Vec<u8>, String> {
    let name = match zone {
        Some(zone) => parse_zone(zone)?,
        None => String::new(),
    };
    if name.len() > MAX_ZONE_LENGTH {
        return Err("time zone name is too long".into());
    }
    // Older receivers interpret unrecognized requests as VMU uploads. Pad
    // shorter requests to the upload header length so they can reject them.
    let mut bytes = vec![0; (5 + name.len()).max(crate::HEADER_SIZE)];
    bytes[..4].copy_from_slice(b"TZON");
    bytes[4] = name.len() as u8;
    bytes[5..5 + name.len()].copy_from_slice(name.as_bytes());
    Ok(bytes)
}

fn read_zone(input: impl BufRead) -> Result<String, String> {
    match read_reply(input) {
        Ok(name) if name.contains(':') => parse_offset(&name)
            .ok()
            .filter(|canonical| canonical == &name)
            .ok_or_else(|| "Dreamcast returned an invalid UTC offset".to_owned()),
        Ok(name)
            if !name.is_empty() && name.len() <= MAX_ZONE_LENGTH
                && name
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || b"_-+./".contains(&byte)) =>
        {
            Ok(name)
        }
        Ok(_) => Err("Dreamcast returned an invalid time zone name".into()),
        Err(error)
            if error == "Unsupported upload protocol. Update the receiver and uploader together."
                || error == "Upload header incomplete or timed out" =>
        {
            Err("The receiver does not support time-zone settings. Boot the current DreamPilot receiver.".into())
        }
        Err(error) => Err(error),
    }
}

pub(super) fn receiver_zone(receiver: &mut Endpoint, zone: Option<&str>) -> Result<String, String> {
    let request = request(zone)?;
    let input = files::send_request(receiver.connect()?, &request)?;
    read_zone(input)
}

fn checkpoint_request(enabled: Option<bool>) -> [u8; crate::HEADER_SIZE] {
    // Use the upload header length so older receivers reject the command.
    let mut bytes = [0; crate::HEADER_SIZE];
    bytes[..4].copy_from_slice(b"CPNT");
    bytes[4] = match enabled {
        None => 0,
        Some(false) => 1,
        Some(true) => 2,
    };
    bytes
}

fn read_checkpoint(input: impl BufRead) -> Result<bool, String> {
    match read_reply(input) {
        Ok(value) if value == "on" => Ok(true),
        Ok(value) if value == "off" || value == "skip" => Ok(false),
        Ok(_) => Err("Dreamcast returned an invalid checkpoint setting".into()),
        Err(error)
            if error == "Unsupported upload protocol. Update the receiver and uploader together."
                || error == "Upload header incomplete or timed out" =>
        {
            Err("The receiver does not support clock checkpoint settings. Boot the current DreamPilot receiver.".into())
        }
        Err(error) => Err(error),
    }
}

pub(super) fn receiver_checkpoint(
    receiver: &mut Endpoint,
    enabled: Option<bool>,
) -> Result<bool, String> {
    let input = files::send_request(receiver.connect()?, &checkpoint_request(enabled))?;
    read_checkpoint(input)
}

pub(super) fn matches_search(zone: &str, query: &str) -> bool {
    let zone = zone.to_ascii_lowercase().replace('_', " ");
    let query = query.trim().to_ascii_lowercase().replace('_', " ");
    query.split_whitespace().all(|word| zone.contains(word))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn validates_named_zones_and_encodes_requests() {
        assert_eq!(parse_zone("America/New_York").unwrap(), "America/New_York");
        assert!(parse_zone("Etc/Not_A_Zone").is_err());
        assert!(parse_zone("").is_err());
        assert!(parse_zone("America/New York").is_err());
        let query = request(None).unwrap();
        assert_eq!(query.len(), crate::HEADER_SIZE);
        assert_eq!(&query[..5], b"TZON\0");
        assert!(query[5..].iter().all(|byte| *byte == 0));
        let set = request(Some("America/New_York")).unwrap();
        assert_eq!(set.len(), crate::HEADER_SIZE);
        assert_eq!(&set[..21], b"TZON\x10America/New_York");
        assert!(set[21..].iter().all(|byte| *byte == 0));
        let long = "America/Argentina/Buenos_Aires";
        let set = request(Some(long)).unwrap();
        assert_eq!(set.len(), 5 + long.len());
        assert_eq!(set[4] as usize, long.len());
        assert_eq!(&set[5..], long.as_bytes());
    }

    #[test]
    fn validates_and_formats_fixed_offsets() {
        for (input, expected) in [
            ("+05:30", "UTC+05:30"),
            ("-8", "UTC-08:00"),
            ("UTC-08:00", "UTC-08:00"),
            ("+5:47", "UTC+05:47"),
            ("-0:01", "UTC-00:01"),
            ("-12", "UTC-12:00"),
            ("+14:00", "UTC+14:00"),
            ("-0", "UTC+00:00"),
        ] {
            assert_eq!(parse_zone(input).unwrap(), expected);
            let packet = request(Some(input)).unwrap();
            assert_eq!(&packet[..5], b"TZON\x09");
            assert_eq!(&packet[5..14], expected.as_bytes());
            assert!(packet[14..].iter().all(|byte| *byte == 0));
        }
        for invalid in [
            "+14:01",
            "-12:01",
            "+03:60",
            "+00:01:05",
            "+5.5",
            "+",
            "UTC++1",
            "+001",
            "+1:2",
            "+99",
            "3",
        ] {
            assert!(parse_offset(invalid).is_err(), "accepted {invalid}");
        }
        assert_eq!(read_zone(&b"OK UTC-08:00\n"[..]).unwrap(), "UTC-08:00");
        assert!(read_zone(&b"OK UTC-08:60\n"[..]).is_err());
        assert!(read_zone(&b"OK UTC-8:00\n"[..]).is_err());
    }

    #[test]
    fn checks_replies_and_old_receivers() {
        assert_eq!(read_zone(&b"OK UTC\n"[..]).unwrap(), "UTC");
        assert_eq!(
            read_zone(&b"ERR Invalid time zone.\n"[..]).unwrap_err(),
            "Invalid time zone."
        );
        let legacy = read_zone(
            &b"ERR Unsupported upload protocol. Update the receiver and uploader together.\n"[..],
        )
        .unwrap_err();
        assert!(legacy.contains("does not support"));
        assert!(read_zone(&b"OK America/New York\n"[..]).is_err());
        assert!(read_zone(&b"OK \n"[..]).is_err());
    }

    #[test]
    fn checkpoint_requests_and_replies() {
        for (setting, operation) in [(None, 0), (Some(false), 1), (Some(true), 2)] {
            let bytes = checkpoint_request(setting);
            assert_eq!(&bytes[..4], b"CPNT");
            assert_eq!(bytes[4], operation);
            assert!(bytes[5..].iter().all(|byte| *byte == 0));
        }
        assert!(read_checkpoint(&b"OK on\n"[..]).unwrap());
        assert!(!read_checkpoint(&b"OK off\n"[..]).unwrap());
        assert!(!read_checkpoint(&b"OK skip\n"[..]).unwrap());
        assert!(read_checkpoint(&b"OK maybe\n"[..]).is_err());
        assert_eq!(
            read_checkpoint(&b"ERR Flash full.\n"[..]).unwrap_err(),
            "Flash full."
        );
        let legacy = read_checkpoint(
            &b"ERR Unsupported upload protocol. Update the receiver and uploader together.\n"[..],
        )
        .unwrap_err();
        assert!(legacy.contains("does not support"));
    }

    #[test]
    fn finds_cities_with_spaces_or_mixed_case() {
        assert!(matches_search("America/New_York", "new YORK"));
        assert!(matches_search("America/New_York", "America york"));
        assert!(!matches_search("America/New_York", "Tokyo"));
        assert!(matches_search("Etc/UTC", ""));
    }
}
