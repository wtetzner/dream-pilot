use std::collections::{BTreeMap, BTreeSet};
use std::hash::{BuildHasher, RandomState};
use std::io;
use std::net::{Ipv4Addr, SocketAddr, UdpSocket};
use std::time::{Duration, Instant};

const REPLY_WINDOW: Duration = Duration::from_millis(900);
const PACKET_SIZE: usize = 16;
const V4_UNICAST_PACKET_SIZE: usize = PACKET_SIZE + 4;
const ID_REPLY_SIZE: usize = PACKET_SIZE + 8;
const V4_HEADER_SIZE: usize = ID_REPLY_SIZE + 8 + 2;
const MAX_NAME_LEN: usize = 32;
const MAX_HOSTNAME_LEN: usize = 23;
const V4_MAX_REPLY_SIZE: usize = V4_HEADER_SIZE + MAX_NAME_LEN + MAX_HOSTNAME_LEN;
/// DreamPi's `find_next_unused_ip` scans downward from `.100` (default `.98`).
/// Probing this small band discovers both DreamPi 1.x (`proxyarp`) and
/// DreamPi 2.x (1:1 NAT) consoles whose rules only match unicast traffic.
const DREAMPI_HOST_OCTETS: [u8; 12] = [98, 97, 96, 95, 94, 93, 92, 91, 90, 99, 100, 101];

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct Receiver {
    pub address: Ipv4Addr,
    pub id: Option<[u8; 8]>,
    pub console_id: Option<u64>,
    pub name: Option<String>,
    pub hostname: Option<String>,
}

pub(super) fn discover(port: u16) -> Result<Vec<Receiver>, String> {
    let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0))
        .map_err(|error| format!("opening the discovery socket: {error}"))?;
    socket
        .set_broadcast(true)
        .map_err(|error| format!("enabling UDP broadcast: {error}"))?;

    // The receiver echoes this nonce so stale replies are ignored.
    let nonce = RandomState::new().hash_one(0u8).to_be_bytes();
    let queries = [
        packet(b"VMU4FIND", &nonce),
        packet(b"VMU3FIND", &nonce),
        packet(b"VMU2FIND", &nonce),
    ];

    let interfaces = local_ipv4_interfaces();
    let destinations = broadcast_addresses_from(&interfaces);
    let dreampi_targets = dreampi_probe_addresses(&interfaces);
    let mut receivers: BTreeMap<Ipv4Addr, Receiver> = BTreeMap::new();
    // Query all protocol versions on LAN broadcasts so older receivers still show up,
    // and send unicast v4 probes to DreamPi's standard LAN allocation range.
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
        for &address in &dreampi_targets {
            let query = v4_unicast_packet(&nonce, address);
            match socket.send_to(&query, (address, port)) {
                Ok(_) => sent = true,
                Err(error) => send_error = Some(error),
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
            let mut packet = [0; V4_MAX_REPLY_SIZE + 1];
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
    Ok(receivers.into_values().collect())
}

fn packet(tag: &[u8; 8], nonce: &[u8; 8]) -> [u8; PACKET_SIZE] {
    let mut packet = [0; PACKET_SIZE];
    packet[..8].copy_from_slice(tag);
    packet[8..].copy_from_slice(nonce);
    packet
}

fn v4_unicast_packet(nonce: &[u8; 8], target: Ipv4Addr) -> [u8; V4_UNICAST_PACKET_SIZE] {
    let mut packet = [0; V4_UNICAST_PACKET_SIZE];
    packet[..8].copy_from_slice(b"VMU4FIND");
    packet[8..16].copy_from_slice(nonce);
    packet[16..20].copy_from_slice(&target.octets());
    packet
}

pub(super) fn parse_v4_metadata(
    bytes: &[u8],
) -> Option<([u8; 8], Option<u64>, Option<String>, Option<String>)> {
    if bytes.len() < V4_HEADER_SIZE - PACKET_SIZE {
        return None;
    }
    let id: [u8; 8] = bytes[0..8].try_into().ok()?;
    let raw_cid = u64::from_be_bytes(bytes[8..16].try_into().ok()?);
    let console_id = (raw_cid != 0 && raw_cid != u64::MAX).then_some(raw_cid);
    let name_len = usize::from(bytes[16]);
    let host_len = usize::from(bytes[17]);
    if name_len > MAX_NAME_LEN || host_len > MAX_HOSTNAME_LEN {
        return None;
    }
    let body = &bytes[18..];
    if body.len() != name_len + host_len {
        return None;
    }
    let name_raw = std::str::from_utf8(&body[..name_len]).ok()?;
    let host_raw = std::str::from_utf8(&body[name_len..]).ok()?;
    let name = (!name_raw.is_empty()).then(|| name_raw.to_owned());
    let hostname = (!host_raw.is_empty()).then(|| host_raw.to_owned());
    Some((id, console_id, name, hostname))
}

fn parse_reply(bytes: &[u8], nonce: &[u8; 8], source: SocketAddr, port: u16) -> Option<Receiver> {
    let SocketAddr::V4(source) = source else {
        return None;
    };
    if source.port() != port {
        return None;
    }
    if bytes.len() == PACKET_SIZE && bytes == packet(b"VMU2HERE", nonce) {
        return Some(Receiver {
            address: *source.ip(),
            id: None,
            console_id: None,
            name: None,
            hostname: None,
        });
    }
    if bytes.len() == ID_REPLY_SIZE && bytes[..PACKET_SIZE] == packet(b"VMU3HERE", nonce) {
        return Some(Receiver {
            address: *source.ip(),
            id: Some(bytes[PACKET_SIZE..].try_into().unwrap()),
            console_id: None,
            name: None,
            hostname: None,
        });
    }
    if bytes.len() >= V4_HEADER_SIZE && bytes[..PACKET_SIZE] == packet(b"VMU4HERE", nonce) {
        let (id, console_id, name, hostname) = parse_v4_metadata(&bytes[PACKET_SIZE..])?;
        return Some(Receiver {
            address: *source.ip(),
            id: Some(id),
            console_id,
            name,
            hostname,
        });
    }
    None
}

fn record_reply(receivers: &mut BTreeMap<Ipv4Addr, Receiver>, reply: Receiver) {
    let entry = receivers.entry(reply.address).or_insert_with(|| Receiver {
        address: reply.address,
        id: None,
        console_id: None,
        name: None,
        hostname: None,
    });
    if reply.id.is_some() {
        entry.id = reply.id;
    }
    if reply.console_id.is_some() {
        entry.console_id = reply.console_id;
    }
    if reply.name.is_some() {
        entry.name = reply.name;
    }
    if reply.hostname.is_some() {
        entry.hostname = reply.hostname;
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct LocalIpv4 {
    address: Ipv4Addr,
    netmask: Option<Ipv4Addr>,
    broadcast: Option<Ipv4Addr>,
}

fn is_private_lan(ip: Ipv4Addr) -> bool {
    ip.is_private() && !ip.is_loopback() && !ip.is_link_local()
}

fn local_ipv4_interfaces() -> Vec<LocalIpv4> {
    #[cfg(target_os = "macos")]
    {
        // macOS can reject 255.255.255.255 even when a subnet broadcast works.
        if let Ok(output) = std::process::Command::new("/sbin/ifconfig")
            .arg("-a")
            .output()
        {
            if output.status.success() {
                let parsed = parse_macos_interfaces(&String::from_utf8_lossy(&output.stdout));
                if !parsed.is_empty() {
                    return parsed;
                }
            }
        }
    }
    #[cfg(target_os = "linux")]
    {
        if let Ok(output) = std::process::Command::new("ip")
            .args(["-4", "-o", "addr", "show", "scope", "global"])
            .output()
        {
            if output.status.success() {
                let parsed = parse_linux_ip_addr(&String::from_utf8_lossy(&output.stdout));
                if !parsed.is_empty() {
                    return parsed;
                }
            }
        }
    }
    probe_routed_local_ipv4s()
}

fn probe_routed_local_ipv4s() -> Vec<LocalIpv4> {
    const PROBE_DESTS: [Ipv4Addr; 6] = [
        Ipv4Addr::new(1, 1, 1, 1),
        Ipv4Addr::new(192, 168, 0, 1),
        Ipv4Addr::new(192, 168, 1, 1),
        Ipv4Addr::new(192, 168, 2, 1),
        Ipv4Addr::new(10, 0, 0, 1),
        Ipv4Addr::new(172, 16, 0, 1),
    ];
    let mut seen = BTreeSet::new();
    let mut out = Vec::new();
    for dest in PROBE_DESTS {
        let Ok(sock) = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0)) else {
            continue;
        };
        if sock.connect((dest, 9)).is_err() {
            continue;
        }
        if let Ok(SocketAddr::V4(local)) = sock.local_addr() {
            let ip = *local.ip();
            if is_private_lan(ip) && seen.insert(ip) {
                out.push(LocalIpv4 {
                    address: ip,
                    netmask: Some(Ipv4Addr::new(255, 255, 255, 0)),
                    broadcast: None,
                });
            }
        }
    }
    out
}

fn broadcast_addresses_from(interfaces: &[LocalIpv4]) -> BTreeSet<Ipv4Addr> {
    let mut broadcasts: BTreeSet<Ipv4Addr> =
        interfaces.iter().filter_map(|i| i.broadcast).collect();
    #[cfg(not(target_os = "macos"))]
    broadcasts.insert(Ipv4Addr::BROADCAST);
    if broadcasts.is_empty() {
        broadcasts.insert(Ipv4Addr::BROADCAST);
    }
    broadcasts
}

fn dreampi_probe_addresses(interfaces: &[LocalIpv4]) -> Vec<Ipv4Addr> {
    let mut seen = BTreeSet::new();
    let mut targets = Vec::new();
    let local_ips: BTreeSet<Ipv4Addr> = interfaces.iter().map(|i| i.address).collect();
    for iface in interfaces {
        if !is_private_lan(iface.address) {
            continue;
        }
        let [a, b, c, _] = iface.address.octets();
        let local_u32 = u32::from(iface.address);
        let mask_u32 = iface.netmask.map(u32::from);
        for &host in &DREAMPI_HOST_OCTETS {
            let candidate = Ipv4Addr::new(a, b, c, host);
            if local_ips.contains(&candidate) || iface.broadcast == Some(candidate) {
                continue;
            }
            if let Some(mask) = mask_u32 {
                let cand_u32 = u32::from(candidate);
                if (cand_u32 & mask) != (local_u32 & mask) {
                    continue;
                }
                let host_bits = cand_u32 & !mask;
                if host_bits == 0 || host_bits == !mask {
                    continue;
                }
            }
            if seen.insert(candidate) {
                targets.push(candidate);
            }
        }
    }
    targets
}

#[cfg(any(target_os = "macos", test))]
fn parse_macos_interfaces(interfaces: &str) -> Vec<LocalIpv4> {
    interfaces
        .lines()
        .filter_map(|line| {
            let mut fields = line.split_ascii_whitespace();
            if fields.next() != Some("inet") {
                return None;
            }
            let address: Ipv4Addr = fields.next()?.parse().ok()?;
            let mut netmask = None;
            let mut broadcast = None;
            while let Some(field) = fields.next() {
                match field {
                    "netmask" => {
                        if let Some(hex) = fields.next().and_then(|s| s.strip_prefix("0x")) {
                            if let Ok(bits) = u32::from_str_radix(hex, 16) {
                                netmask = Some(Ipv4Addr::from(bits));
                            }
                        }
                    }
                    "broadcast" => {
                        broadcast = fields.next().and_then(|s| s.parse().ok());
                    }
                    _ => {}
                }
            }
            broadcast?;
            Some(LocalIpv4 {
                address,
                netmask,
                broadcast,
            })
        })
        .collect()
}

#[cfg(any(target_os = "linux", test))]
fn parse_linux_ip_addr(output: &str) -> Vec<LocalIpv4> {
    output
        .lines()
        .filter_map(|line| {
            let mut fields = line.split_ascii_whitespace();
            fields.find(|&field| field == "inet")?;
            let cidr = fields.next()?;
            let (ip_str, prefix_str) = cidr.split_once('/')?;
            let address: Ipv4Addr = ip_str.parse().ok()?;
            let prefix: u32 = prefix_str.parse().ok()?;
            let mask_bits = if prefix == 0 {
                0
            } else if prefix <= 32 {
                !0u32 << (32 - prefix)
            } else {
                return None;
            };
            let mut broadcast = None;
            while let Some(field) = fields.next() {
                if field == "brd" {
                    broadcast = fields.next().and_then(|s| s.parse().ok());
                    break;
                }
            }
            broadcast?;
            Some(LocalIpv4 {
                address,
                netmask: Some(Ipv4Addr::from(mask_bits)),
                broadcast,
            })
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_macos_ipv4_broadcasts_and_dreampi_targets() {
        let interfaces = "\
            lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST>
              inet 127.0.0.1 netmask 0xff000000
            utun4: flags=8051<UP,POINTOPOINT,RUNNING,MULTICAST>
              inet 10.5.0.2 --> 10.5.0.2 netmask 0xffff0000
            en0: flags=8863<UP,BROADCAST,SMART,RUNNING,SIMPLEX,MULTICAST>
              inet6 fe80::1234%en0 prefixlen 64
              inet 192.168.2.99 netmask 0xffffff00 broadcast 192.168.2.255
              inet 192.168.2.142 netmask 0xffffff00 broadcast 192.168.2.255
            en1: flags=8863<UP,BROADCAST,SMART,RUNNING,SIMPLEX,MULTICAST>
              inet 198.51.100.5 netmask 0xffffffe0 broadcast 198.51.100.31
            en2: flags=8863<UP,BROADCAST,SMART,RUNNING,SIMPLEX,MULTICAST>
              inet 10.0.0.5 netmask 0xffffffe0 broadcast 10.0.0.31";
        let parsed = parse_macos_interfaces(interfaces);
        assert_eq!(
            parsed
                .iter()
                .filter_map(|i| i.broadcast)
                .collect::<BTreeSet<_>>(),
            BTreeSet::from([
                Ipv4Addr::new(192, 168, 2, 255),
                Ipv4Addr::new(198, 51, 100, 31),
                Ipv4Addr::new(10, 0, 0, 31),
            ])
        );
        // Only the private /24 generates DreamPi candidates; self (.99), public IPs,
        // VPN point-to-point interfaces (utun4), and out-of-subnet /27 hosts are excluded.
        let targets = dreampi_probe_addresses(&parsed);
        assert_eq!(targets[0], Ipv4Addr::new(192, 168, 2, 98));
        assert!(!targets.contains(&Ipv4Addr::new(192, 168, 2, 99)));
        assert!(targets.contains(&Ipv4Addr::new(192, 168, 2, 90)));
        assert!(targets.contains(&Ipv4Addr::new(192, 168, 2, 100)));
        assert!(!targets.iter().any(|ip| ip.octets()[0] == 10));
        assert!(!targets.iter().any(|ip| ip.octets()[0] == 198));
    }

    #[test]
    fn reads_linux_ipv4_interfaces_and_builds_unicast_hint_packet() {
        let output = "\
            2: eth0    inet 192.168.2.45/24 brd 192.168.2.255 scope global dynamic eth0
            3: wg0     inet 10.8.0.2/32 scope global wg0";
        let parsed = parse_linux_ip_addr(output);
        assert_eq!(parsed.len(), 1);
        assert_eq!(parsed[0].address, Ipv4Addr::new(192, 168, 2, 45));
        assert_eq!(parsed[0].netmask, Some(Ipv4Addr::new(255, 255, 255, 0)));
        assert_eq!(parsed[0].broadcast, Some(Ipv4Addr::new(192, 168, 2, 255)));

        let pkt = v4_unicast_packet(b"12345678", Ipv4Addr::new(192, 168, 2, 98));
        assert_eq!(&pkt[..8], b"VMU4FIND");
        assert_eq!(&pkt[8..16], b"12345678");
        assert_eq!(&pkt[16..20], &[192, 168, 2, 98]);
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
        assert_eq!(receivers[&address].id, Some(*b"bootid12"));

        let mut v4 = Vec::new();
        v4.extend_from_slice(b"VMU4HERE");
        v4.extend_from_slice(nonce);
        v4.extend_from_slice(b"bootid12");
        v4.extend_from_slice(&0x0123_4567_89ab_cdefu64.to_be_bytes());
        v4.push(11);
        v4.push(9);
        v4.extend_from_slice(b"Living Room");
        v4.extend_from_slice(b"dc-living");
        let parsed_v4 = parse_reply(&v4, nonce, source, port).unwrap();
        assert_eq!(parsed_v4.id, Some(*b"bootid12"));
        assert_eq!(parsed_v4.console_id, Some(0x0123_4567_89ab_cdef));
        assert_eq!(parsed_v4.name.as_deref(), Some("Living Room"));
        assert_eq!(parsed_v4.hostname.as_deref(), Some("dc-living"));
        record_reply(&mut receivers, parsed_v4);
        assert_eq!(receivers[&address].name.as_deref(), Some("Living Room"));
        assert_eq!(receivers[&address].hostname.as_deref(), Some("dc-living"));
        assert_eq!(receivers[&address].console_id, Some(0x0123_4567_89ab_cdef));
    }
}
