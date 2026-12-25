use crate::{
    discovery, pick, serial, ConnectionOptions, CONNECT_TIMEOUT, RECEIVER, TRANSFER_TIMEOUT,
};
use std::collections::HashMap;
use std::fmt;
use std::io::{self, Read, Write};
use std::net::{Shutdown, SocketAddr, TcpStream, ToSocketAddrs};
use std::sync::{Arc, Condvar, Mutex, OnceLock};
use std::thread;
use std::time::{Duration, Instant};

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
enum PeerKey {
    Network(SocketAddr),
    Serial(String),
}

struct PeerLock {
    busy: Mutex<bool>,
    ready: Condvar,
}

/// Serializes connections to the same Dreamcast peer. KOS defers TCP SYN-ACK
/// until the single-threaded receiver calls accept(), so overlapping client
/// connections (e.g. background prefetch + user click over a 56k DreamPi link)
/// would otherwise pile up and time out in the kernel listen queue.
pub(super) struct PeerGuard(Arc<PeerLock>);

impl PeerLock {
    fn lock(self: &Arc<Self>) -> PeerGuard {
        let mut busy = self.busy.lock().unwrap_or_else(|e| e.into_inner());
        while *busy {
            busy = self.ready.wait(busy).unwrap_or_else(|e| e.into_inner());
        }
        *busy = true;
        PeerGuard(Arc::clone(self))
    }
}

impl Drop for PeerGuard {
    fn drop(&mut self) {
        let mut busy = self.0.busy.lock().unwrap_or_else(|e| e.into_inner());
        *busy = false;
        self.0.ready.notify_one();
    }
}

fn lock_peer(key: PeerKey) -> PeerGuard {
    static PEER_LOCKS: OnceLock<Mutex<HashMap<PeerKey, Arc<PeerLock>>>> = OnceLock::new();
    let map = PEER_LOCKS.get_or_init(|| Mutex::new(HashMap::new()));
    let lock = {
        let mut table = map.lock().unwrap_or_else(|e| e.into_inner());
        Arc::clone(table.entry(key).or_insert_with(|| {
            Arc::new(PeerLock {
                busy: Mutex::new(false),
                ready: Condvar::new(),
            })
        }))
    };
    lock.lock()
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) enum Endpoint {
    Host(String, u16),
    Network(SocketAddr),
    Serial { path: String, id: Option<[u8; 8]> },
}

impl fmt::Display for Endpoint {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Host(host, port) => write!(f, "{host}:{port}"),
            Self::Network(address) => write!(f, "{address}"),
            Self::Serial { path, .. } => write!(f, "{path} (serial)"),
        }
    }
}

impl Endpoint {
    pub fn connect(&mut self) -> Result<Link, String> {
        match self {
            Self::Host(host, port) => {
                let port = *port;
                match (host.as_str(), port).to_socket_addrs() {
                    Ok(addresses) => {
                        let (connection, guard) = connect_addresses(host, port, addresses)?;
                        // A hostname can resolve to multiple consoles. Keep the peer
                        // that supplies the slot list for the subsequent transfers.
                        let peer = connection
                            .peer_addr()
                            .map_err(|error| format!("getting the Dreamcast address: {error}"))?;
                        *self = Self::Network(peer);
                        Ok(Link::Network(connection, guard))
                    }
                    Err(dns_error) => {
                        if host.parse::<std::net::IpAddr>().is_err() {
                            if let Ok(discovered) = discover_detailed(port) {
                                if let Some(mut resolved) =
                                    match_discovered_console(host, &discovered)?
                                {
                                    let link = resolved.connect()?;
                                    *self = resolved;
                                    return Ok(link);
                                }
                            }
                        }
                        Err(format!("could not resolve {host}: {dns_error}"))
                    }
                }
            }
            Self::Network(peer) => {
                let guard = lock_peer(PeerKey::Network(*peer));
                connect_addr(peer, Instant::now() + CONNECT_TIMEOUT)
                    .map(|stream| Link::Network(stream, guard))
                    .map_err(|error| format!("could not connect to {peer}: {error}"))
            }
            Self::Serial { path, id } => {
                let guard = lock_peer(PeerKey::Serial(path.clone()));
                serial::open(path, *id)
                    .map(|link| Link::Serial(Box::new(link), guard))
            }
        }
    }
}

const NO_ROUTE_BACKOFFS: [Duration; 4] = [
    Duration::from_millis(150),
    Duration::from_millis(300),
    Duration::from_millis(500),
    Duration::from_millis(750),
];
const FINAL_NO_ROUTE_RETRY_TIMEOUT: Duration = Duration::from_secs(2);

fn is_transient_no_route(error: &io::Error) -> bool {
    if matches!(
        error.kind(),
        io::ErrorKind::HostUnreachable | io::ErrorKind::NetworkUnreachable
    ) {
        return true;
    }
    #[cfg(target_os = "macos")]
    if matches!(error.raw_os_error(), Some(65) | Some(51)) {
        return true;
    }
    false
}

fn connect_with_retry<T>(
    deadline: Instant,
    mut attempt: impl FnMut(Duration) -> io::Result<T>,
    mut sleep: impl FnMut(Duration),
) -> io::Result<T> {
    let initial_timeout = deadline
        .saturating_duration_since(Instant::now())
        .max(Duration::from_millis(1));
    let mut last_error = match attempt(initial_timeout) {
        Ok(conn) => return Ok(conn),
        Err(error) if is_transient_no_route(&error) => error,
        Err(error) => return Err(error),
    };

    // macOS can return EHOSTUNREACH (os error 65) on the very first LAN connect while
    // ARP resolution or Local Network privacy checks finish initializing. Retry briefly
    // with backoff, plus one short final attempt if the first attempt consumed the budget.
    for (idx, &delay) in NO_ROUTE_BACKOFFS.iter().enumerate() {
        sleep(delay);
        let remaining = deadline.saturating_duration_since(Instant::now());
        let timeout = if !remaining.is_zero() {
            remaining
        } else if idx == 0 {
            FINAL_NO_ROUTE_RETRY_TIMEOUT
        } else {
            break;
        };
        match attempt(timeout) {
            Ok(conn) => return Ok(conn),
            Err(error) if is_transient_no_route(&error) => {
                last_error = error;
                if remaining.is_zero() {
                    break;
                }
            }
            Err(error) => return Err(error),
        }
    }
    Err(last_error)
}

fn connect_addr(address: &SocketAddr, deadline: Instant) -> io::Result<TcpStream> {
    connect_with_retry(
        deadline,
        |timeout| TcpStream::connect_timeout(address, timeout),
        thread::sleep,
    )
}

fn connect_addresses(
    host: &str,
    port: u16,
    addresses: impl Iterator<Item = SocketAddr>,
) -> Result<(TcpStream, PeerGuard), String> {
    let deadline = Instant::now() + CONNECT_TIMEOUT;
    let mut last_error = None;
    for address in addresses.filter(SocketAddr::is_ipv4) {
        let guard = lock_peer(PeerKey::Network(address));
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            break;
        }
        match connect_addr(&address, Instant::now() + remaining) {
            Ok(stream) => return Ok((stream, guard)),
            Err(error) => last_error = Some(error),
        }
    }
    let reason = last_error.map_or_else(
        || String::from("no usable IPv4 address"),
        |error| error.to_string(),
    );
    Err(format!("could not connect to {host}:{port}: {reason}"))
}

fn match_discovered_console(
    query: &str,
    consoles: &[DiscoveredConsole],
) -> Result<Option<Endpoint>, String> {
    let query = query.trim();
    if query.is_empty() {
        return Ok(None);
    }
    let no_local = if query.len() > 6 && query[query.len() - 6..].eq_ignore_ascii_case(".local") {
        Some(&query[..query.len() - 6])
    } else {
        None
    };

    let unique = |matches: Vec<&DiscoveredConsole>| -> Result<Option<Endpoint>, String> {
        match matches.as_slice() {
            [] => Ok(None),
            [only] => Ok(Some(only.endpoint.clone())),
            many => Err(format!(
                "multiple Dreamcast consoles match {query:?}: {}",
                many.iter()
                    .map(ToString::to_string)
                    .collect::<Vec<_>>()
                    .join(", ")
            )),
        }
    };

    let by_host: Vec<_> = consoles
        .iter()
        .filter(|c| {
            c.hostname.as_deref().is_some_and(|h| {
                h.eq_ignore_ascii_case(query)
                    || no_local.is_some_and(|stripped| h.eq_ignore_ascii_case(stripped))
            })
        })
        .collect();
    if let Some(ep) = unique(by_host)? {
        return Ok(Some(ep));
    }

    let by_name: Vec<_> = consoles
        .iter()
        .filter(|c| c.name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(query)))
        .collect();
    if let Some(ep) = unique(by_name)? {
        return Ok(Some(ep));
    }

    let by_cid: Vec<_> = consoles
        .iter()
        .filter(|c| {
            c.console_id
                .map(format_console_id)
                .is_some_and(|cid| cid.eq_ignore_ascii_case(query))
        })
        .collect();
    unique(by_cid)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct DiscoveredConsole {
    pub endpoint: Endpoint,
    pub receiver_id: Option<[u8; 8]>,
    pub console_id: Option<u64>,
    pub name: Option<String>,
    pub hostname: Option<String>,
}

pub(super) fn format_console_id(id: u64) -> String {
    format!("{id:016X}")
}

pub(super) fn primary_console_name(
    name: Option<&str>,
    hostname: Option<&str>,
    console_id: Option<u64>,
) -> Option<String> {
    if let Some(name) = name.filter(|s| !s.is_empty()) {
        return Some(name.to_owned());
    }
    if let Some(hostname) = hostname.filter(|s| !s.is_empty()) {
        return Some(hostname.to_owned());
    }
    console_id
        .filter(|&id| id != 0 && id != u64::MAX)
        .map(format_console_id)
}

pub(super) fn long_console_label(
    name: Option<&str>,
    hostname: Option<&str>,
    console_id: Option<u64>,
    endpoint: &Endpoint,
) -> String {
    match primary_console_name(name, hostname, console_id) {
        Some(primary) => format!("{primary} - {endpoint}"),
        None => endpoint.to_string(),
    }
}

impl fmt::Display for DiscoveredConsole {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&long_console_label(
            self.name.as_deref(),
            self.hostname.as_deref(),
            self.console_id,
            &self.endpoint,
        ))
    }
}

pub(super) fn select(options: &ConnectionOptions) -> Result<Endpoint, String> {
    if let Some(host) = &options.host {
        return Ok(Endpoint::Host(host.clone(), options.port));
    }
    if let Some(path) = &options.serial {
        return Ok(Endpoint::Serial {
            path: path.clone(),
            id: None,
        });
    }

    let choices = discover_detailed(options.port)?;
    let chosen = pick(&choices, &RECEIVER)?;
    eprintln!("Using Dreamcast at {chosen}");
    Ok(chosen.endpoint)
}

pub(super) fn discover_detailed(port: u16) -> Result<Vec<DiscoveredConsole>, String> {
    let (network, serial) = thread::scope(|scope| {
        let network = scope.spawn(|| discovery::discover(port));
        let serial = serial::discover();
        (network.join().expect("network discovery panicked"), serial)
    });
    let choices = merge_receivers(
        network.as_deref().unwrap_or_default(),
        serial.as_deref().unwrap_or_default(),
        port,
    );
    if choices.is_empty() {
        let errors: Vec<_> = [network.err(), serial.err()]
            .into_iter()
            .flatten()
            .collect();
        if !errors.is_empty() {
            return Err(format!(
                "{} ({})",
                RECEIVER.empty_message,
                errors.join(". ")
            ));
        }
    }
    Ok(choices)
}

fn merge_receivers(
    network: &[discovery::Receiver],
    serial: &[serial::Receiver],
    port: u16,
) -> Vec<DiscoveredConsole> {
    let mut consoles: Vec<DiscoveredConsole> = network
        .iter()
        .map(|receiver| DiscoveredConsole {
            endpoint: Endpoint::Network((receiver.address, port).into()),
            receiver_id: receiver.id,
            console_id: receiver.console_id,
            name: receiver.name.clone(),
            hostname: receiver.hostname.clone(),
        })
        .collect();
    // Prefer the network for a unique pair. If multiple ports share an ID,
    // keep the choices visible rather than guessing which connection matches.
    for receiver in serial {
        let network_matches = network
            .iter()
            .filter(|candidate| candidate.id == Some(receiver.id))
            .count();
        let serial_matches = serial
            .iter()
            .filter(|candidate| candidate.id == receiver.id)
            .count();
        if network_matches != 1 || serial_matches != 1 {
            consoles.push(DiscoveredConsole {
                endpoint: Endpoint::Serial {
                    path: receiver.path.clone(),
                    id: Some(receiver.id),
                },
                receiver_id: Some(receiver.id),
                console_id: receiver.console_id,
                name: receiver.name.clone(),
                hostname: receiver.hostname.clone(),
            });
        }
    }
    consoles
}

pub(super) enum Link {
    Network(TcpStream, #[allow(dead_code)] PeerGuard),
    Serial(Box<serial::Link>, #[allow(dead_code)] PeerGuard),
}

impl Link {
    pub fn configure(&self, write_timeout: Duration) -> io::Result<()> {
        match self {
            Self::Network(stream, _) => stream
                .set_read_timeout(Some(TRANSFER_TIMEOUT))
                .and_then(|()| stream.set_write_timeout(Some(write_timeout))),
            Self::Serial(_, _) => Ok(()),
        }
    }

    pub fn finish_request(&self) -> io::Result<()> {
        match self {
            Self::Network(stream, _) => stream.shutdown(Shutdown::Write),
            Self::Serial(_, _) => Ok(()),
        }
    }
}

impl Read for Link {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        match self {
            Self::Network(stream, _) => stream.read(buf),
            Self::Serial(stream, _) => stream.read(buf),
        }
    }
}

impl Write for Link {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        match self {
            Self::Network(stream, _) => stream.write(buf),
            Self::Serial(stream, _) => stream.write(buf),
        }
    }

    fn flush(&mut self) -> io::Result<()> {
        match self {
            Self::Network(stream, _) => stream.flush(),
            Self::Serial(stream, _) => stream.flush(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::Ipv4Addr;

    const IP: Ipv4Addr = Ipv4Addr::new(192, 0, 2, 42);
    const PORT: u16 = 17421;

    fn usb(id: [u8; 8]) -> serial::Receiver {
        serial::Receiver {
            path: "/dev/cu.usbserial".into(),
            id,
            console_id: None,
            name: None,
            hostname: None,
        }
    }

    fn net(id: Option<[u8; 8]>) -> discovery::Receiver {
        discovery::Receiver {
            address: IP,
            id,
            console_id: None,
            name: None,
            hostname: None,
        }
    }

    fn endpoints_of(consoles: Vec<DiscoveredConsole>) -> Vec<Endpoint> {
        consoles.into_iter().map(|c| c.endpoint).collect()
    }

    #[test]
    fn chooses_network_when_both_links_report_the_same_receiver() {
        let id = *b"console1";
        let selected = endpoints_of(merge_receivers(&[net(Some(id))], &[usb(id)], PORT));
        assert_eq!(selected, [Endpoint::Network((IP, PORT).into())]);
    }

    #[test]
    fn keeps_serial_separate_from_distinct_and_legacy_network_receivers() {
        let id = *b"console2";
        let serial = Endpoint::Serial {
            path: "/dev/cu.usbserial".into(),
            id: Some(id),
        };
        for network_id in [None, Some(*b"console1")] {
            let selected = endpoints_of(merge_receivers(&[net(network_id)], &[usb(id)], PORT));
            assert_eq!(
                selected,
                [Endpoint::Network((IP, PORT).into()), serial.clone()]
            );
        }
        assert_eq!(endpoints_of(merge_receivers(&[], &[usb(id)], PORT)), [serial]);
    }

    #[test]
    fn retains_distinct_ports_if_receiver_ids_collide() {
        let id = *b"console1";
        let serial = [
            usb(id),
            serial::Receiver {
                path: "/dev/cu.usbserial2".into(),
                id,
                console_id: None,
                name: None,
                hostname: None,
            },
        ];
        assert_eq!(merge_receivers(&[], &serial, PORT).len(), 2);
        assert_eq!(merge_receivers(&[net(Some(id))], &serial, PORT).len(), 3);
    }

    #[test]
    fn formats_console_labels_with_fallback_chain() {
        let ep = Endpoint::Network((IP, PORT).into());
        assert_eq!(
            long_console_label(
                Some("Living Room"),
                Some("dc-living"),
                Some(0x0123_4567_89ab_cdef),
                &ep
            ),
            "Living Room - 192.0.2.42:17421"
        );
        assert_eq!(
            long_console_label(None, Some("dc-living"), Some(0x0123_4567_89ab_cdef), &ep),
            "dc-living - 192.0.2.42:17421"
        );
        assert_eq!(
            long_console_label(None, None, Some(0x0123_4567_89ab_cdef), &ep),
            "0123456789ABCDEF - 192.0.2.42:17421"
        );
        assert_eq!(long_console_label(None, None, None, &ep), "192.0.2.42:17421");
    }

    #[test]
    fn resolves_discovered_consoles_by_hostname_name_and_console_id() {
        let ep1 = Endpoint::Network((IP, PORT).into());
        let ep2 = Endpoint::Network((Ipv4Addr::new(192, 0, 2, 43), PORT).into());
        let consoles = vec![
            DiscoveredConsole {
                endpoint: ep1.clone(),
                receiver_id: Some(*b"boot0001"),
                console_id: Some(0x0123_4567_89ab_cdef),
                name: Some("Living Room".into()),
                hostname: Some("dc-living".into()),
            },
            DiscoveredConsole {
                endpoint: ep2.clone(),
                receiver_id: Some(*b"boot0002"),
                console_id: Some(0xfedc_ba98_7654_3210),
                name: Some("Office DC".into()),
                hostname: Some("dc-office".into()),
            },
        ];

        assert_eq!(
            match_discovered_console("dc-living", &consoles).unwrap(),
            Some(ep1.clone())
        );
        assert_eq!(
            match_discovered_console("DC-LIVING.LOCAL", &consoles).unwrap(),
            Some(ep1.clone())
        );
        assert_eq!(
            match_discovered_console("office dc", &consoles).unwrap(),
            Some(ep2.clone())
        );
        assert_eq!(
            match_discovered_console("0123456789abcdef", &consoles).unwrap(),
            Some(ep1)
        );
        assert_eq!(
            match_discovered_console("unknown-dc", &consoles).unwrap(),
            None
        );

        let duplicate = vec![
            consoles[0].clone(),
            DiscoveredConsole {
                hostname: Some("dc-living".into()),
                ..consoles[1].clone()
            },
        ];
        assert!(match_discovered_console("dc-living", &duplicate)
            .unwrap_err()
            .contains("multiple Dreamcast consoles match"));
    }

    #[test]
    fn explicit_endpoints_bypass_discovery() {
        for (host, serial, expected) in [
            (
                Some("dc.local".into()),
                None,
                Endpoint::Host("dc.local".into(), PORT),
            ),
            (
                None,
                Some("COM3".into()),
                Endpoint::Serial {
                    path: "COM3".into(),
                    id: None,
                },
            ),
        ] {
            assert_eq!(
                select(&ConnectionOptions {
                    host,
                    serial,
                    port: PORT
                })
                .unwrap(),
                expected
            );
        }
    }

    #[test]
    fn retries_transient_no_route_errors_with_backoff() {
        let mut attempts = 0usize;
        let mut sleeps = Vec::new();
        let value = connect_with_retry(
            Instant::now() + CONNECT_TIMEOUT,
            |_| {
                attempts += 1;
                if attempts < 3 {
                    Err(io::Error::new(
                        io::ErrorKind::HostUnreachable,
                        "No route to host",
                    ))
                } else {
                    Ok(42)
                }
            },
            |d| sleeps.push(d),
        )
        .unwrap();
        assert_eq!(value, 42);
        assert_eq!(attempts, 3);
        assert_eq!(sleeps, &NO_ROUTE_BACKOFFS[..2]);

        // Non-transient errors fail immediately without sleeping.
        let mut refused_attempts = 0usize;
        let mut refused_sleeps = 0usize;
        let err = connect_with_retry(
            Instant::now() + CONNECT_TIMEOUT,
            |_| -> io::Result<()> {
                refused_attempts += 1;
                Err(io::Error::new(
                    io::ErrorKind::ConnectionRefused,
                    "Connection refused",
                ))
            },
            |_| refused_sleeps += 1,
        )
        .unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::ConnectionRefused);
        assert_eq!(refused_attempts, 1);
        assert_eq!(refused_sleeps, 0);

        // If the first attempt exhausts the deadline with HostUnreachable, one short retry still runs.
        let mut expired_timeouts = Vec::new();
        let res = connect_with_retry(
            Instant::now(),
            |timeout| {
                expired_timeouts.push(timeout);
                if expired_timeouts.len() == 1 {
                    Err(io::Error::new(
                        io::ErrorKind::HostUnreachable,
                        "No route to host",
                    ))
                } else {
                    Ok("ok")
                }
            },
            |_| {},
        )
        .unwrap();
        assert_eq!(res, "ok");
        assert_eq!(expired_timeouts.len(), 2);
        assert_eq!(expired_timeouts[1], FINAL_NO_ROUTE_RETRY_TIMEOUT);

        // Persistent HostUnreachable gives up after the bounded schedule.
        let mut persistent_attempts = 0usize;
        let err = connect_with_retry(
            Instant::now() + CONNECT_TIMEOUT,
            |_| -> io::Result<()> {
                persistent_attempts += 1;
                Err(io::Error::new(
                    io::ErrorKind::HostUnreachable,
                    "No route to host",
                ))
            },
            |_| {},
        )
        .unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::HostUnreachable);
        assert_eq!(persistent_attempts, 1 + NO_ROUTE_BACKOFFS.len());
    }

    #[test]
    fn serializes_concurrent_connections_to_the_same_peer() {
        use std::sync::atomic::{AtomicBool, Ordering};

        let peer = PeerKey::Network(([192, 0, 2, 98], 17421).into());
        let first_released = Arc::new(AtomicBool::new(false));
        let guard = lock_peer(peer.clone());

        let flag = Arc::clone(&first_released);
        let peer_for_thread = peer.clone();
        let handle = thread::spawn(move || {
            let _second = lock_peer(peer_for_thread);
            assert!(flag.load(Ordering::SeqCst));
        });

        thread::sleep(Duration::from_millis(40));
        first_released.store(true, Ordering::SeqCst);
        drop(guard);
        handle.join().unwrap();
    }
}
