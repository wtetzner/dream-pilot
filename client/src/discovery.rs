use std::collections::{BTreeMap, BTreeSet};
use std::hash::{BuildHasher, RandomState};
use std::io;
use std::net::{Ipv4Addr, SocketAddr, UdpSocket};
use std::time::{Duration, Instant};

const REPLY_WINDOW: Duration = Duration::from_millis(600);
const PACKET_SIZE: usize = 16;
const ID_REPLY_SIZE: usize = PACKET_SIZE + 8;

pub(super) struct Receiver {
    pub address: Ipv4Addr,
    pub id: Option<[u8; 8]>,
}

pub(super) fn discover(port: u16) -> Result<Vec<Receiver>, String> {
    let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0))
        .map_err(|error| format!("opening the discovery socket: {error}"))?;
    socket
        .set_broadcast(true)
        .map_err(|error| format!("enabling UDP broadcast: {error}"))?;

    // The receiver echoes this nonce so stale replies are ignored.
    let nonce = RandomState::new().hash_one(0u8).to_be_bytes();
    let queries = [packet(b"VMU3FIND", &nonce), packet(b"VMU2FIND", &nonce)];

    let destinations = broadcast_addresses();
    let mut receivers = BTreeMap::new();
    // Query both protocol versions so older receivers still show up.
    for _ in 0..2 {
        let mut sent = false;
        let mut send_error = None;
        for &address in &destinations {
            for query in &queries {
                match socket.send_to(query, (address, port)) {
                    Ok(_) => sent = true,
                    Err(error) => send_error = Some(error),
                }
            }
        }
        if !sent {
            if let Some(error) = send_error.filter(|_| receivers.is_empty()) {
                return Err(format!(
                    "sending the discovery broadcast: {error}. Supply HOST explicitly."
                ));
            }
            break;
        }

        let deadline = Instant::now() + REPLY_WINDOW;
        loop {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                break;
            }
            socket
                .set_read_timeout(Some(remaining))
                .map_err(|error| format!("setting the discovery timeout: {error}"))?;
            // Include one extra byte to detect oversized datagrams.
            let mut packet = [0; ID_REPLY_SIZE + 1];
            match socket.recv_from(&mut packet) {
                Ok((size, source)) => {
                    if let Some(receiver) = parse_reply(&packet[..size], &nonce, source, port) {
                        record_reply(&mut receivers, receiver);
                    }
                }
                Err(error) if error.kind() == io::ErrorKind::Interrupted => continue,
                Err(error)
                    if matches!(
                        error.kind(),
                        io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut
                    ) =>
                {
                    break;
                }
                Err(error) => return Err(format!("receiving discovery replies: {error}")),
            }
        }
    }
    Ok(receivers
        .into_iter()
        .map(|(address, id)| Receiver { address, id })
        .collect())
}

fn packet(tag: &[u8; 8], nonce: &[u8; 8]) -> [u8; PACKET_SIZE] {
    let mut packet = [0; PACKET_SIZE];
    packet[..8].copy_from_slice(tag);
    packet[8..].copy_from_slice(nonce);
    packet
}

fn parse_reply(bytes: &[u8], nonce: &[u8; 8], source: SocketAddr, port: u16) -> Option<Receiver> {
    let SocketAddr::V4(source) = source else {
        return None;
    };
    if source.port() != port {
        return None;
    }
    let id = match bytes.len() {
        PACKET_SIZE if bytes == packet(b"VMU2HERE", nonce) => None,
        ID_REPLY_SIZE if bytes[..PACKET_SIZE] == packet(b"VMU3HERE", nonce) => {
            Some(bytes[PACKET_SIZE..].try_into().unwrap())
        }
        _ => return None,
    };
    Some(Receiver {
        address: *source.ip(),
        id,
    })
}

fn record_reply(receivers: &mut BTreeMap<Ipv4Addr, Option<[u8; 8]>>, reply: Receiver) {
    let id = receivers.entry(reply.address).or_default();
    if reply.id.is_some() {
        *id = reply.id;
    }
}

fn broadcast_addresses() -> BTreeSet<Ipv4Addr> {
    #[cfg(target_os = "macos")]
    {
        // macOS can reject 255.255.255.255 even when a subnet broadcast works.
        if let Ok(output) = std::process::Command::new("/sbin/ifconfig")
            .arg("-a")
            .output()
        {
            if output.status.success() {
                let addresses = parse_broadcast_addresses(&String::from_utf8_lossy(&output.stdout));
                if !addresses.is_empty() {
                    return addresses;
                }
            }
        }
    }
    BTreeSet::from([Ipv4Addr::BROADCAST])
}

#[cfg(any(target_os = "macos", test))]
fn parse_broadcast_addresses(interfaces: &str) -> BTreeSet<Ipv4Addr> {
    interfaces
        .lines()
        .filter_map(|line| {
            let mut fields = line.split_ascii_whitespace();
            if fields.next() != Some("inet") {
                return None;
            }
            fields.find(|&field| field == "broadcast")?;
            fields.next()?.parse().ok()
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_macos_ipv4_broadcasts() {
        let interfaces = "\
            lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST>
              inet 127.0.0.1 netmask 0xff000000
            en0: flags=8863<UP,BROADCAST,SMART,RUNNING,SIMPLEX,MULTICAST>
              inet6 fe80::1234%en0 prefixlen 64
              inet 192.0.2.10 netmask 0xffffff00 broadcast 192.0.2.255
              inet 192.0.2.11 netmask 0xffffff00 broadcast 192.0.2.255
            en1: flags=8863<UP,BROADCAST,SMART,RUNNING,SIMPLEX,MULTICAST>
              inet 198.51.100.5 netmask 0xffffffe0 broadcast 198.51.100.31";
        assert_eq!(
            parse_broadcast_addresses(interfaces),
            BTreeSet::from([
                Ipv4Addr::new(192, 0, 2, 255),
                Ipv4Addr::new(198, 51, 100, 31)
            ])
        );
    }

    #[test]
    fn only_accepts_matching_discovery_replies() {
        let nonce = b"12345678";
        let address = Ipv4Addr::new(192, 0, 2, 42);
        let port = 17421;
        let source = (address, port).into();
        let legacy = b"VMU2HERE12345678";
        let reply = parse_reply(legacy, nonce, source, port).unwrap();
        assert_eq!(reply.address, address);
        assert_eq!(reply.id, None);
        let identified = parse_reply(b"VMU3HERE12345678bootid12", nonce, source, port).unwrap();
        assert_eq!(identified.id, Some(*b"bootid12"));
        assert_eq!(identified.address, address);
        for invalid in [
            &b"VMU2HERE1234567"[..],
            b"VMU2HERE123456789",
            b"VMU2FIND12345678",
            b"VMU2HERE12345679",
            b"VMU3HERE12345678",
            b"VMU3HERE12345678bootid123",
            b"VMU3HERE12345679bootid12",
        ] {
            assert!(parse_reply(invalid, nonce, source, port).is_none());
        }
        assert!(parse_reply(legacy, nonce, source, port + 1).is_none());

        let mut receivers = BTreeMap::new();
        record_reply(&mut receivers, identified);
        record_reply(&mut receivers, reply);
        assert_eq!(receivers[&address], Some(*b"bootid12"));
    }
}
