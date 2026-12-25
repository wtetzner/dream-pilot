use crate::{crc32, discovery, TRANSFER_TIMEOUT};
use serialport::{ClearBuffer, FlowControl, SerialPort, SerialPortType};
use std::collections::BTreeSet;
use std::hash::{BuildHasher, RandomState};
use std::io::{self, Read, Write};
use std::mem::size_of;
use std::thread;
use std::time::{Duration, Instant};

const BAUD: u32 = 57_600;
const DISCOVERY_V4_TIMEOUT: Duration = Duration::from_millis(200);
const DISCOVERY_TIMEOUT: Duration = Duration::from_millis(250);
const OPEN_TIMEOUT: Duration = Duration::from_millis(800);
const FRAME_TIMEOUT: Duration = Duration::from_secs(2);
const FRAME_CAPACITY: usize = 512;
const FINAL_FRAME: u16 = 1 << 15;
const ACK: u8 = 0x06;

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) struct Receiver {
    pub path: String,
    pub id: [u8; 8],
    pub console_id: Option<u64>,
    pub name: Option<String>,
    pub hostname: Option<String>,
}

fn supported_adapter(vid: u16, pid: u16) -> bool {
    matches!((vid, pid), (0x0403, 0x6001 | 0x6015) | (0x10c4, 0xea60))
}

fn candidate_ports() -> Result<BTreeSet<String>, serialport::Error> {
    if cfg!(target_os = "linux") {
        // serialport's libudev-free enumeration expects sysfs to be mounted.
        std::fs::read_dir("/sys/class/tty")?;
    }
    Ok(serialport::available_ports()?
        .into_iter()
        // macOS lists paired dial-in and callout devices for one adapter.
        .filter(|port| !cfg!(target_os = "macos") || port.port_name.starts_with("/dev/cu."))
        .filter(|port| {
            matches!(&port.port_type, SerialPortType::UsbPort(info) if supported_adapter(info.vid, info.pid))
        })
        .map(|port| port.port_name)
        .collect())
}

fn open_port(path: &str, timeout: Duration) -> Result<Box<dyn SerialPort>, String> {
    // Darwin pseudo-terminals (including Flycast's serial port) have no
    // physical baud rate and do not support the baud-rate ioctl.
    let is_darwin_pty = cfg!(target_os = "macos")
        && path.strip_prefix("/dev/ttys").is_some_and(|suffix| {
            !suffix.is_empty() && suffix.bytes().all(|byte| byte.is_ascii_digit())
        });
    let baud = if is_darwin_pty { 0 } else { BAUD };
    let port = serialport::new(path, baud)
        .flow_control(FlowControl::None)
        .timeout(timeout)
        .open()
        .map_err(|error| format!("opening serial port {path}: {error}"))?;
    port.clear(ClearBuffer::Input)
        .map_err(|error| format!("clearing serial input on {path}: {error}"))?;
    Ok(port)
}

fn handshake(
    path: &str,
    tag: &[u8; 8],
    timeout: Duration,
) -> Result<(Box<dyn SerialPort>, [u8; 8]), String> {
    let mut port = open_port(path, timeout)?;
    let nonce = RandomState::new().hash_one(0u8).to_be_bytes();
    let mut request = [0; 16];
    request[..8].copy_from_slice(tag);
    request[8..].copy_from_slice(&nonce);
    let mut reply = [0; 24];
    port.write_all(&request)
        .and_then(|()| read_handshake_reply(port.as_mut(), &mut reply, timeout))
        .map_err(|error| format!("waiting for DreamPilot on {path}: {error}"))?;
    if &reply[..8] != b"VMU3HERE" || reply[8..16] != nonce {
        return Err(format!("unexpected reply from serial port {path}"));
    }
    Ok((port, reply[16..].try_into().unwrap()))
}

fn discover_port(path: &str) -> Option<Receiver> {
    let mut port = open_port(path, DISCOVERY_V4_TIMEOUT).ok()?;
    let nonce = RandomState::new().hash_one(0u8).to_be_bytes();

    // Try VMU4FIND first so current receivers return Console ID, Name, and Hostname.
    let mut request = [0; 16];
    request[..8].copy_from_slice(b"VMU4FIND");
    request[8..].copy_from_slice(&nonce);
    let mut header = [0u8; 34];
    if port.write_all(&request).is_ok()
        && read_handshake_reply(port.as_mut(), &mut header, DISCOVERY_V4_TIMEOUT).is_ok()
        && &header[..8] == b"VMU4HERE"
        && header[8..16] == nonce
    {
        let name_len = usize::from(header[32]);
        let host_len = usize::from(header[33]);
        if name_len <= 32 && host_len <= 23 {
            let mut body = vec![0u8; 18 + name_len + host_len];
            body[..18].copy_from_slice(&header[16..34]);
            if name_len + host_len == 0
                || read_handshake_reply(port.as_mut(), &mut body[18..], DISCOVERY_V4_TIMEOUT)
                    .is_ok()
            {
                if let Some((id, console_id, name, hostname)) = discovery::parse_v4_metadata(&body) {
                    return Some(Receiver {
                        path: path.to_owned(),
                        id,
                        console_id,
                        name,
                        hostname,
                    });
                }
            }
        }
    }

    // Fall back to VMU3FIND for older receivers that ignore VMU4FIND.
    let _ = port.clear(ClearBuffer::Input);
    request[..8].copy_from_slice(b"VMU3FIND");
    let mut reply = [0u8; 24];
    if port.write_all(&request).is_ok()
        && read_handshake_reply(port.as_mut(), &mut reply, DISCOVERY_TIMEOUT).is_ok()
        && &reply[..8] == b"VMU3HERE"
        && reply[8..16] == nonce
    {
        return Some(Receiver {
            path: path.to_owned(),
            id: reply[16..24].try_into().unwrap(),
            console_id: None,
            name: None,
            hostname: None,
        });
    }
    None
}

fn read_handshake_reply(
    port: &mut dyn SerialPort,
    mut reply: &mut [u8],
    timeout: Duration,
) -> io::Result<()> {
    let deadline = Instant::now() + timeout;
    while !reply.is_empty() {
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Err(io::ErrorKind::TimedOut.into());
        }
        port.set_timeout(remaining)?;
        match port.read(reply) {
            Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
            Ok(count) => reply = &mut reply[count..],
            Err(error) if error.kind() == io::ErrorKind::Interrupted => continue,
            Err(error) => return Err(error),
        }
    }
    Ok(())
}

pub(super) fn discover() -> Result<Vec<Receiver>, String> {
    let paths = candidate_ports().map_err(|error| format!("listing USB serial ports: {error}"))?;
    thread::scope(|scope| {
        let probes: Vec<_> = paths
            .into_iter()
            .map(|path| scope.spawn(move || discover_port(&path)))
            .collect();
        Ok(probes
            .into_iter()
            .filter_map(|probe| probe.join().unwrap())
            .collect())
    })
}

pub(super) fn open(path: &str, expected_id: Option<[u8; 8]>) -> Result<Link, String> {
    let (port, id) = handshake(path, b"VMU3OPEN", OPEN_TIMEOUT)?;
    if expected_id.is_some_and(|expected| expected != id) {
        return Err(format!(
            "the receiver on {path} changed. Run discovery again."
        ));
    }
    Ok(Link {
        port,
        received: [0; FRAME_CAPACITY],
        offset: 0,
        length: 0,
        first_frame: true,
        last_frame: false,
    })
}

pub(super) struct Link {
    port: Box<dyn SerialPort>,
    received: [u8; FRAME_CAPACITY],
    offset: usize,
    length: usize,
    first_frame: bool,
    last_frame: bool,
}

// Each frame includes a length/last-frame flag, payload and CRC-32. Waiting
// for an acknowledgement keeps bursts within the Dreamcast's receive buffer.
const HEADER_SIZE: usize = size_of::<u16>();
const CHECKSUM_SIZE: usize = size_of::<u32>();

impl Read for Link {
    fn read(&mut self, output: &mut [u8]) -> io::Result<usize> {
        if output.is_empty() {
            return Ok(0);
        }
        if self.offset == self.length {
            if self.last_frame {
                return Ok(0);
            }
            self.port.set_timeout(if self.first_frame {
                TRANSFER_TIMEOUT
            } else {
                FRAME_TIMEOUT
            })?;
            let mut header = [0; HEADER_SIZE];
            self.port.read_exact(&mut header)?;
            self.port.set_timeout(FRAME_TIMEOUT)?;
            (self.length, self.last_frame) =
                read_frame(&mut self.port, header, &mut self.received)?;
            self.port.write_all(&[ACK])?;
            if self.last_frame {
                self.port.flush()?;
            }
            self.first_frame = false;
            self.offset = 0;
        }
        let size = output.len().min(self.length - self.offset);
        output[..size].copy_from_slice(&self.received[self.offset..][..size]);
        self.offset += size;
        Ok(size)
    }
}

fn read_frame(
    mut input: impl Read,
    header: [u8; HEADER_SIZE],
    output: &mut [u8; FRAME_CAPACITY],
) -> io::Result<(usize, bool)> {
    let word = u16::from_be_bytes(header);
    let size = usize::from(word & !FINAL_FRAME);
    if !(1..=FRAME_CAPACITY).contains(&size) {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid serial frame length",
        ));
    }
    let mut frame = [0; HEADER_SIZE + FRAME_CAPACITY + CHECKSUM_SIZE];
    let end = HEADER_SIZE + size;
    frame[..HEADER_SIZE].copy_from_slice(&header);
    input.read_exact(&mut frame[HEADER_SIZE..end + CHECKSUM_SIZE])?;
    let checksum = u32::from_be_bytes(frame[end..end + CHECKSUM_SIZE].try_into().unwrap());
    if crc32(&frame[..end]) != checksum {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "serial frame checksum did not match",
        ));
    }
    output[..size].copy_from_slice(&frame[HEADER_SIZE..end]);
    Ok((size, word & FINAL_FRAME != 0))
}

impl Write for Link {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        if bytes.is_empty() {
            return Ok(0);
        }
        let size = bytes.len().min(FRAME_CAPACITY);
        let mut frame = [0; HEADER_SIZE + FRAME_CAPACITY + CHECKSUM_SIZE];
        frame[..HEADER_SIZE].copy_from_slice(&(size as u16).to_be_bytes());
        let end = HEADER_SIZE + size;
        frame[HEADER_SIZE..end].copy_from_slice(&bytes[..size]);
        let checksum = crc32(&frame[..end]);
        frame[end..end + CHECKSUM_SIZE].copy_from_slice(&checksum.to_be_bytes());
        self.port.set_timeout(FRAME_TIMEOUT)?;
        self.port.write_all(&frame[..end + CHECKSUM_SIZE])?;
        let mut ack = [0];
        self.port.read_exact(&mut ack)?;
        if ack != [ACK] {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "invalid serial frame acknowledgement",
            ));
        }
        Ok(size)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.port.flush()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checks_serial_frame_length_and_crc() {
        let header = (FINAL_FRAME | 3).to_be_bytes();
        let mut bytes = b"abc".to_vec();
        let checksum = crc32(&[header.as_slice(), &bytes].concat());
        bytes.extend_from_slice(&checksum.to_be_bytes());
        let mut output = [0; FRAME_CAPACITY];
        assert_eq!(
            read_frame(&bytes[..], header, &mut output).unwrap(),
            (3, true)
        );
        assert_eq!(&output[..3], b"abc");
        bytes[1] ^= 1;
        assert!(read_frame(&bytes[..], header, &mut output).is_err());
        assert!(read_frame(&[][..], [0, 0], &mut output).is_err());
        assert!(read_frame(&[][..], [2, 1], &mut output).is_err());
    }
}
