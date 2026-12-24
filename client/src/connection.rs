use crate::{
    discovery, pick, serial, ConnectionOptions, CONNECT_TIMEOUT, RECEIVER, TRANSFER_TIMEOUT,
};
use std::fmt;
use std::io::{self, Read, Write};
use std::net::{Shutdown, SocketAddr, TcpStream, ToSocketAddrs};
use std::thread;
use std::time::{Duration, Instant};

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
                let connection = connect_host(host, *port)?;
                // A hostname can resolve to multiple consoles. Keep the peer
                // that supplies the slot list for the subsequent transfers.
                let peer = connection
                    .peer_addr()
                    .map_err(|error| format!("getting the Dreamcast address: {error}"))?;
                *self = Self::Network(peer);
                Ok(Link::Network(connection))
            }
            Self::Network(peer) => connect_addr(peer, Instant::now() + CONNECT_TIMEOUT)
                .map(Link::Network)
                .map_err(|error| format!("could not connect to {peer}: {error}")),
            Self::Serial { path, id } => serial::open(path, *id).map(Box::new).map(Link::Serial),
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

fn connect_host(host: &str, port: u16) -> Result<TcpStream, String> {
    let addresses = (host, port)
        .to_socket_addrs()
        .map_err(|error| format!("could not resolve {host}: {error}"))?;
    let deadline = Instant::now() + CONNECT_TIMEOUT;
    let mut last_error = None;
    for address in addresses.filter(SocketAddr::is_ipv4) {
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            break;
        }
        match connect_addr(&address, deadline) {
            Ok(stream) => return Ok(stream),
            Err(error) => last_error = Some(error),
        }
    }
    let reason = last_error.map_or_else(
        || String::from("no usable IPv4 address"),
        |error| error.to_string(),
    );
    Err(format!("could not connect to {host}:{port}: {reason}"))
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

    let choices = discover(options.port)?;
    let endpoint = pick(&choices, &RECEIVER)?;
    eprintln!("Using Dreamcast at {endpoint}");
    Ok(endpoint)
}

pub(super) fn discover(port: u16) -> Result<Vec<Endpoint>, String> {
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
) -> Vec<Endpoint> {
    let mut endpoints: Vec<_> = network
        .iter()
        .map(|receiver| Endpoint::Network((receiver.address, port).into()))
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
            endpoints.push(Endpoint::Serial {
                path: receiver.path.clone(),
                id: Some(receiver.id),
            });
        }
    }
    endpoints
}

pub(super) enum Link {
    Network(TcpStream),
    Serial(Box<serial::Link>),
}

impl Link {
    pub fn configure(&self, write_timeout: Duration) -> io::Result<()> {
        match self {
            Self::Network(stream) => stream
                .set_read_timeout(Some(TRANSFER_TIMEOUT))
                .and_then(|()| stream.set_write_timeout(Some(write_timeout))),
            Self::Serial(_) => Ok(()),
        }
    }

    pub fn finish_request(&self) -> io::Result<()> {
        match self {
            Self::Network(stream) => stream.shutdown(Shutdown::Write),
            Self::Serial(_) => Ok(()),
        }
    }
}

impl Read for Link {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        match self {
            Self::Network(stream) => stream.read(buf),
            Self::Serial(stream) => stream.read(buf),
        }
    }
}

impl Write for Link {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        match self {
            Self::Network(stream) => stream.write(buf),
            Self::Serial(stream) => stream.write(buf),
        }
    }

    fn flush(&mut self) -> io::Result<()> {
        match self {
            Self::Network(stream) => stream.flush(),
            Self::Serial(stream) => stream.flush(),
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
        }
    }

    #[test]
    fn chooses_network_when_both_links_report_the_same_receiver() {
        let id = *b"console1";
        let selected = merge_receivers(
            &[discovery::Receiver {
                address: IP,
                id: Some(id),
            }],
            &[usb(id)],
            PORT,
        );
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
            let selected = merge_receivers(
                &[discovery::Receiver {
                    address: IP,
                    id: network_id,
                }],
                &[usb(id)],
                PORT,
            );
            assert_eq!(
                selected,
                [Endpoint::Network((IP, PORT).into()), serial.clone()]
            );
        }
        assert_eq!(merge_receivers(&[], &[usb(id)], PORT), [serial]);
    }

    #[test]
    fn retains_distinct_ports_if_receiver_ids_collide() {
        let id = *b"console1";
        let serial = [
            usb(id),
            serial::Receiver {
                path: "/dev/cu.usbserial2".into(),
                id,
            },
        ];
        assert_eq!(merge_receivers(&[], &serial, PORT).len(), 2);
        assert_eq!(
            merge_receivers(
                &[discovery::Receiver {
                    address: IP,
                    id: Some(id)
                }],
                &serial,
                PORT
            )
            .len(),
            3
        );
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
}
