//! Install a catalog into the reserved file of DreamPilot's own CDI template.
//! mkdcdisc writes CD-XA Mode 2 Form 1 sectors without the 16-byte sync/header.
//! Patching user data requires regenerating the sector's EDC and P/Q parity.
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

const SECTOR: usize = 2336;
const DATA: usize = 2048;
const SUBHEADER: usize = 8;
const RESERVE: usize = 4 * 1024 * 1024;
const TEMPLATE_MARKER: &[u8] = b"# DreamPilot empty template";
const LEGACY_TEMPLATE_MARKER: &[u8] = b"# VMU Bridge empty template";
const CATALOG_NAME: &[u8] = b"CATALOG.TOM;1";
const IP_HEADER: &[u8] = b"SEGA SEGAKATANA ";

pub(super) fn default_template() -> Option<PathBuf> {
    let executable = std::env::current_exe().ok()?;
    let directory = executable.parent()?;
    let mut candidates = vec![
        directory.join("disc.cdi"),
        directory.join("build/gdemu/disc.cdi"),
    ];
    if directory.ends_with("Contents/MacOS") {
        // A source-built bundle should use the latest CDI even if make disc
        // was run after make client. Release bundles carry their own copy.
        if let Some(build) = directory
            .ancestors()
            .nth(3)
            .filter(|path| path.ends_with("build"))
        {
            candidates.push(build.join("gdemu/disc.cdi"));
        }
        candidates.push(directory.join("../Resources/disc.cdi"));
    }
    candidates.into_iter().find(|path| path.is_file())
}

fn sector_data(image: &[u8], session: usize, block: usize) -> Option<&[u8]> {
    let start = session.checked_add(block.checked_mul(SECTOR)?)?;
    let sector = image.get(start..start.checked_add(SECTOR)?)?;
    if sector[..4] != sector[4..8] || sector[2] & 0x20 != 0 {
        return None;
    }
    Some(&sector[SUBHEADER..SUBHEADER + DATA])
}

fn number(bytes: &[u8]) -> Option<u32> {
    let value = u32::from_le_bytes(bytes.get(..4)?.try_into().ok()?);
    (u32::from_be_bytes(bytes.get(4..8)?.try_into().ok()?) == value).then_some(value)
}

struct CatalogExtent {
    session: usize,
    directory_entries: Vec<(usize, usize)>,
    first_block: usize,
}

fn locate_catalog(image: &[u8]) -> Option<CatalogExtent> {
    for (offset, _) in image
        .windows(IP_HEADER.len())
        .enumerate()
        .filter(|(_, s)| *s == IP_HEADER)
    {
        let Some(session) = offset.checked_sub(SUBHEADER) else {
            continue;
        };
        let Some(pvd) = sector_data(image, session, 16) else {
            continue;
        };
        if !pvd.starts_with(b"\x01CD001\x01") {
            continue;
        }
        let Some(root_lba) = number(&pvd[158..166]).map(|v| v as usize) else {
            continue;
        };
        let Some(root_size) = number(&pvd[166..174]).map(|v| v as usize) else {
            continue;
        };
        if root_size == 0 || root_size > RESERVE {
            continue;
        }
        // Find the root's self-reference to determine the absolute LBA of the
        // data session. This also works when mkdcdisc changes its audio pregap.
        let root_block = (17..512).find(|&block| {
            sector_data(image, session, block).is_some_and(|data| {
                data[0] >= 34
                    && data[25] & 2 != 0
                    && data[32..34] == [1, 0]
                    && number(&data[2..10]) == Some(root_lba as u32)
                    && number(&data[10..18]) == Some(root_size as u32)
            })
        });
        let Some(root_block) = root_block else {
            continue;
        };
        let Some(session_lba) = root_lba.checked_sub(root_block) else {
            continue;
        };
        for directory_block in root_block..root_block + root_size.div_ceil(DATA) {
            let data = sector_data(image, session, directory_block)?;
            let mut pos = 0;
            while pos < DATA && data[pos] != 0 {
                let len = data[pos] as usize;
                let entry = data.get(pos..pos + len)?;
                if len < 34 {
                    return None;
                }
                let name_len = entry[32] as usize;
                if entry.get(33..33 + name_len) == Some(CATALOG_NAME)
                    && number(&entry[10..18]) == Some(RESERVE as u32)
                {
                    let first_block = (number(&entry[2..10])? as usize).checked_sub(session_lba)?;
                    let first = sector_data(image, session, first_block)?;
                    sector_data(image, session, first_block + RESERVE / DATA - 1)?;
                    if first.starts_with(TEMPLATE_MARKER)
                        || first.starts_with(LEGACY_TEMPLATE_MARKER)
                    {
                        let mut directory_entries = vec![(directory_block, pos)];
                        // mkdcdisc also emits a Joliet tree. The two directory
                        // records point to the same data; keep their lengths equal.
                        if let Some(entry) = joliet_entry(image, session, session_lba, first_block)
                        {
                            directory_entries.push(entry);
                        }
                        return Some(CatalogExtent {
                            session,
                            directory_entries,
                            first_block,
                        });
                    }
                }
                pos += len;
            }
        }
    }
    None
}

fn joliet_entry(
    image: &[u8],
    session: usize,
    session_lba: usize,
    first_block: usize,
) -> Option<(usize, usize)> {
    let name: Vec<u8> = "CATALOG.TOM"
        .encode_utf16()
        .flat_map(u16::to_be_bytes)
        .collect();
    for block in 17..48 {
        let descriptor = sector_data(image, session, block)?;
        if descriptor.starts_with(b"\xffCD001") {
            break;
        }
        if !descriptor.starts_with(b"\x02CD001\x01") {
            continue;
        }
        let root_block = (number(&descriptor[158..166])? as usize).checked_sub(session_lba)?;
        let root_size = number(&descriptor[166..174])? as usize;
        if root_size == 0 || root_size > RESERVE {
            return None;
        }
        for dir_block in root_block..root_block + root_size.div_ceil(DATA) {
            let sector = sector_data(image, session, dir_block)?;
            let mut pos = 0;
            while pos < DATA && sector[pos] != 0 {
                let len = sector[pos] as usize;
                let entry = sector.get(pos..pos + len)?;
                if len < 34 {
                    return None;
                }
                let name_len = entry[32] as usize;
                let entry_name = entry.get(33..33 + name_len)?;
                if (entry_name == name
                    || entry_name.strip_suffix(&[0, b';', 0, b'1']) == Some(name.as_slice()))
                    && number(&entry[10..18]) == Some(RESERVE as u32)
                    && (number(&entry[2..10])? as usize).checked_sub(session_lba)
                        == Some(first_block)
                {
                    return Some((dir_block, pos));
                }
                pos += len;
            }
        }
    }
    None
}

struct Tables {
    edc: [u32; 256],
    forward: [u8; 256],
    backward: [u8; 256],
}

impl Tables {
    fn new() -> Self {
        let mut tables = Self {
            edc: [0; 256],
            forward: [0; 256],
            backward: [0; 256],
        };
        for i in 0..256 {
            let mut edc = i as u32;
            for _ in 0..8 {
                edc = (edc >> 1) ^ if edc & 1 != 0 { 0xd8018001 } else { 0 };
            }
            tables.edc[i] = edc;
            let j = ((i << 1) ^ if i & 0x80 != 0 { 0x11d } else { 0 }) as u8;
            tables.forward[i] = j;
            tables.backward[i ^ j as usize] = i as u8;
        }
        tables
    }

    fn parity(
        &self,
        sector: &mut [u8],
        major: usize,
        minor: usize,
        major_step: usize,
        minor_step: usize,
    ) {
        let length = major * minor;
        for m in 0..major {
            let mut index = (m >> 1) * major_step + (m & 1);
            let mut a = 0;
            let mut b = 0;
            for _ in 0..minor {
                let value = sector[index];
                index = (index + minor_step) % length;
                a ^= value;
                b ^= value;
                a = self.forward[a as usize];
            }
            a = self.backward[(self.forward[a as usize] ^ b) as usize];
            sector[length + m] = a;
            sector[length + major + m] = a ^ b;
        }
    }

    fn encode(&self, sector: &mut [u8]) {
        let mut edc = 0;
        for byte in &sector[..SUBHEADER + DATA] {
            edc = (edc >> 8) ^ self.edc[((edc ^ u32::from(*byte)) & 255) as usize];
        }
        sector[SUBHEADER + DATA..SUBHEADER + DATA + 4].copy_from_slice(&edc.to_le_bytes());
        // Mode 2 parity is calculated with a zero address/mode header.
        let mut raw = [0u8; SECTOR + 4];
        raw[4..].copy_from_slice(sector);
        self.parity(&mut raw, 86, 24, 2, 86);
        self.parity(&mut raw, 52, 43, 86, 88);
        sector.copy_from_slice(&raw[4..]);
    }
}

fn patch_catalog(image: &mut [u8], catalog: &str) -> Result<(), String> {
    if catalog.is_empty() || catalog.len() > RESERVE {
        return Err(format!(
            "Catalog must contain between 1 and {RESERVE} bytes."
        ));
    }
    let extent = locate_catalog(image)
        .ok_or("Choose the DreamPilot disc.cdi template built with catalog support.")?;
    let tables = Tables::new();
    // Verify that this is the XA sector layout we know how to regenerate.
    for &(directory_block, _) in &extent.directory_entries {
        let offset = extent.session + directory_block * SECTOR;
        let mut encoded = image[offset..offset + SECTOR].to_vec();
        tables.encode(&mut encoded);
        if encoded != image[offset..offset + SECTOR] {
            return Err("The menu image has an unsupported or damaged sector format.".into());
        }
    }
    for (index, bytes) in catalog.as_bytes().chunks(DATA).enumerate() {
        let offset = extent.session + (extent.first_block + index) * SECTOR;
        let sector = &mut image[offset..offset + SECTOR];
        sector[SUBHEADER..SUBHEADER + DATA].fill(b' ');
        sector[SUBHEADER..SUBHEADER + bytes.len()].copy_from_slice(bytes);
        tables.encode(sector);
    }
    // Adjust both endian representations of the ISO directory file length;
    // the reserved sectors remain allocated in the CDI.
    for &(directory_block, directory_offset) in &extent.directory_entries {
        let offset = extent.session + directory_block * SECTOR;
        let sector = &mut image[offset..offset + SECTOR];
        let size_offset = SUBHEADER + directory_offset + 10;
        let size = catalog.len() as u32;
        sector[size_offset..size_offset + 4].copy_from_slice(&size.to_le_bytes());
        sector[size_offset + 4..size_offset + 8].copy_from_slice(&size.to_be_bytes());
        tables.encode(sector);
    }
    Ok(())
}

pub(super) fn build_menu_image(
    template: &Path,
    destination: &Path,
    catalog: &str,
) -> Result<(), String> {
    let metadata = fs::metadata(template).map_err(|e| format!("{}: {e}", template.display()))?;
    if !metadata.is_file() || metadata.len() > 64 * 1024 * 1024 {
        return Err("Choose the DreamPilot menu template, a regular CDI file under 64 MiB.".into());
    }
    let mut image = fs::read(template).map_err(|e| format!("{}: {e}", template.display()))?;
    patch_catalog(&mut image, catalog)?;
    let mut output = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(destination)
        .map_err(|e| format!("{}: {e}", destination.display()))?;
    if let Err(error) = output.write_all(&image).and_then(|_| output.sync_all()) {
        drop(output);
        let _ = fs::remove_file(destination);
        return Err(format!("{}: {error}", destination.display()));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn patch_preserves_other_sectors_and_sets_both_file_lengths() {
        for marker in [TEMPLATE_MARKER, LEGACY_TEMPLATE_MARKER] {
            check_patch(marker);
        }
    }

    fn check_patch(marker: &[u8]) {
        let root_block = 19;
        let file_block = 24;
        let mut image = vec![0; (file_block + RESERVE / DATA) * SECTOR];
        let write_number = |area: &mut [u8], value: u32| {
            area[..4].copy_from_slice(&value.to_le_bytes());
            area[4..8].copy_from_slice(&value.to_be_bytes());
        };
        image[SUBHEADER..SUBHEADER + IP_HEADER.len()].copy_from_slice(IP_HEADER);
        let pvd = 16 * SECTOR + SUBHEADER;
        image[pvd..pvd + 7].copy_from_slice(b"\x01CD001\x01");
        write_number(&mut image[pvd + 158..pvd + 166], root_block as u32);
        write_number(&mut image[pvd + 166..pvd + 174], DATA as u32);
        let root = root_block * SECTOR + SUBHEADER;
        image[root] = 34;
        image[root + 25] = 2;
        image[root + 32] = 1;
        write_number(&mut image[root + 2..root + 10], root_block as u32);
        write_number(&mut image[root + 10..root + 18], DATA as u32);
        let entry = root + 34;
        let length = 33 + CATALOG_NAME.len();
        image[entry] = length as u8;
        image[entry + 32] = CATALOG_NAME.len() as u8;
        image[entry + 33..entry + length].copy_from_slice(CATALOG_NAME);
        write_number(&mut image[entry + 2..entry + 10], file_block as u32);
        write_number(&mut image[entry + 10..entry + 18], RESERVE as u32);
        let file = file_block * SECTOR + SUBHEADER;
        image[file..file + marker.len()].copy_from_slice(marker);
        Tables::new().encode(&mut image[root_block * SECTOR..(root_block + 1) * SECTOR]);

        let catalog = format!("version = 1\n# {}\n", "x".repeat(DATA));
        patch_catalog(&mut image, &catalog).unwrap();
        assert_eq!(
            number(&image[entry + 10..entry + 18]),
            Some(catalog.len() as u32)
        );
        assert_eq!(&image[file..file + DATA], &catalog.as_bytes()[..DATA]);
        assert_eq!(
            &image[file + SECTOR..file + SECTOR + catalog.len() - DATA],
            &catalog.as_bytes()[DATA..]
        );
        assert!(image[(file_block + 2) * SECTOR..]
            .iter()
            .all(|&byte| byte == 0));
        assert!(locate_catalog(&image).is_none());
    }

    #[test]
    fn refuses_unknown_images_without_modifying_them() {
        let mut image = vec![0; 100_000];
        let before = image.clone();
        assert!(patch_catalog(&mut image, "version = 1").is_err());
        assert_eq!(image, before);
    }
}
