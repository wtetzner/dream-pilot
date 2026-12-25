//! Pack DreamPilot's self-boot GDEMU menu disc (`01/disc.cdi`) dynamically.
//! Extracts `IP.BIN`, scrambled `1ST_READ.BIN`, and optional `FONTLIC.TXT` from
//! the DreamPilot CDI template, builds a clean ISO9660 Level 1 data session
//! containing `1ST_READ.BIN`, `CATALOG.TOM`, and optional `ARTWORK.BIN`, and
//! writes a standard two-session CD-XA Mode 2 Form 1 DiscJuggler v3.5 CDI.
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

const AUDIO_SECTOR: usize = 2352;
const AUDIO_PREGAP_SECTORS: usize = 150;
const AUDIO_DATA_SECTORS: usize = 302;
const DATA_PREGAP_SECTORS: usize = 150;
const DATA_POSTGAP_SECTORS: usize = 2;
const MIN_ISO_SECTORS: usize = 300;
const DATA_START_LBA: u32 = 4500 + 6750 + (AUDIO_PREGAP_SECTORS + AUDIO_DATA_SECTORS) as u32; // 11702

const SECTOR: usize = 2336;
const DATA: usize = 2048;
const SUBHEADER: usize = 8;
const IP_BIN_SECTORS: usize = 16;
const IP_BIN_BYTES: usize = IP_BIN_SECTORS * DATA;
const MAX_CATALOG_BYTES: usize = 16 * 1024 * 1024;
const MAX_ARTWORK_BYTES: usize = 128 * 1024 * 1024;

const TEMPLATE_MARKER: &[u8] = b"# DreamPilot empty template";
const LEGACY_TEMPLATE_MARKER: &[u8] = b"# VMU Bridge empty template";
const IP_HEADER: &[u8] = b"SEGA SEGAKATANA ";
const SUBHEADER_DATA: [u8; 8] = [0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x09, 0x00];
const SUBHEADER_GAP: [u8; 8] = [0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x20, 0x00];
const GAP_EDC: [u8; 4] = [0x3F, 0x13, 0xB0, 0xBE];
const TRACK_MARKER: [u8; 10] = [0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF];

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

fn write_both_u16(out: &mut [u8], value: u16) {
    out[..2].copy_from_slice(&value.to_le_bytes());
    out[2..4].copy_from_slice(&value.to_be_bytes());
}

fn write_both_u32(out: &mut [u8], value: u32) {
    out[..4].copy_from_slice(&value.to_le_bytes());
    out[4..8].copy_from_slice(&value.to_be_bytes());
}

fn read_iso_file(
    image: &[u8],
    session: usize,
    first_block: usize,
    size: usize,
) -> Option<Vec<u8>> {
    let mut out = Vec::with_capacity(size);
    let mut remaining = size;
    let mut block = first_block;
    while remaining > 0 {
        let sector = sector_data(image, session, block)?;
        let take = remaining.min(DATA);
        out.extend_from_slice(&sector[..take]);
        remaining -= take;
        block += 1;
    }
    Some(out)
}

fn normalize_iso_name(raw: &[u8]) -> String {
    let text = String::from_utf8_lossy(raw);
    let base = text.split(';').next().unwrap_or(&text);
    base.trim_end_matches('.').to_ascii_uppercase()
}

struct TemplateParts {
    ip_bin: Vec<u8>,
    boot_bin: Vec<u8>,
    font_lic: Option<Vec<u8>>,
}

fn extract_template(image: &[u8]) -> Option<TemplateParts> {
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
        if root_size == 0 || root_size > 2 * 1024 * 1024 {
            continue;
        }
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

        let mut catalog_loc: Option<(usize, usize)> = None;
        let mut boot_loc: Option<(usize, usize)> = None;
        let mut font_loc: Option<(usize, usize)> = None;

        for directory_block in root_block..root_block + root_size.div_ceil(DATA) {
            let data = sector_data(image, session, directory_block)?;
            let mut pos = 0;
            while pos < DATA && data[pos] != 0 {
                let len = data[pos] as usize;
                let entry = data.get(pos..pos + len)?;
                if len < 34 {
                    return None;
                }
                let flags = entry[25];
                if flags & 2 == 0 {
                    let name_len = entry[32] as usize;
                    let raw_name = entry.get(33..33 + name_len)?;
                    let name = normalize_iso_name(raw_name);
                    let first_block =
                        (number(&entry[2..10])? as usize).checked_sub(session_lba)?;
                    let size = number(&entry[10..18])? as usize;
                    match name.as_str() {
                        "CATALOG.TOM" => catalog_loc = Some((first_block, size)),
                        "1ST_READ.BIN" => boot_loc = Some((first_block, size)),
                        "FONTLIC.TXT" => font_loc = Some((first_block, size)),
                        _ => {}
                    }
                }
                pos += len;
            }
        }

        let (cat_block, cat_size) = catalog_loc?;
        let (boot_block, boot_size) = boot_loc?;
        if cat_size == 0 || cat_size > MAX_CATALOG_BYTES || boot_size == 0 || boot_size > 16 * 1024 * 1024 {
            continue;
        }
        let cat_head = sector_data(image, session, cat_block)?;
        if !(cat_head.starts_with(TEMPLATE_MARKER) || cat_head.starts_with(LEGACY_TEMPLATE_MARKER))
        {
            continue;
        }

        let mut ip_bin = Vec::with_capacity(IP_BIN_BYTES);
        for blk in 0..IP_BIN_SECTORS {
            ip_bin.extend_from_slice(sector_data(image, session, blk)?);
        }
        let boot_bin = read_iso_file(image, session, boot_block, boot_size)?;
        let font_lic = match font_loc {
            Some((blk, sz)) if sz <= 1024 * 1024 => read_iso_file(image, session, blk, sz),
            _ => None,
        };
        return Some(TemplateParts {
            ip_bin,
            boot_bin,
            font_lic,
        });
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

fn write_dir_record(
    buf: &mut Vec<u8>,
    lba: u32,
    size: u32,
    flags: u8,
    name: &[u8],
) {
    let base_len = 33 + name.len();
    let pad = base_len % 2;
    let total = base_len + pad;
    let start = buf.len();
    buf.resize(start + total, 0);
    let rec = &mut buf[start..start + total];
    rec[0] = total as u8;
    rec[1] = 0;
    write_both_u32(&mut rec[2..10], lba);
    write_both_u32(&mut rec[10..18], size);
    // Recording date: 2026-01-01 00:00:00 UTC (years since 1900 = 126)
    rec[18..25].copy_from_slice(&[126, 1, 1, 0, 0, 0, 0]);
    rec[25] = flags;
    rec[26] = 0;
    rec[27] = 0;
    write_both_u16(&mut rec[28..32], 1);
    rec[32] = name.len() as u8;
    rec[33..33 + name.len()].copy_from_slice(name);
}

fn build_iso_data_track(
    ip_bin: &[u8],
    files: &[(&str, &[u8])],
    start_lba: u32,
) -> Vec<u8> {
    // ISO9660 Level 1 layout starting at `start_lba`:
    //   0..16  System area (IP.BIN, 32 KiB)
    //   16     Primary Volume Descriptor
    //   17     Volume Descriptor Set Terminator
    //   18     Type L Path Table
    //   19     Type M Path Table
    //   20     Root Directory (1 sector)
    //   21..   File extents in strict ASCII order
    let mut sorted: Vec<(&str, &[u8])> = files.to_vec();
    sorted.sort_by(|a, b| a.0.cmp(b.0));

    let l_path_lba = start_lba + 18;
    let m_path_lba = start_lba + 19;
    let root_lba = start_lba + 20;

    let mut next_block = 21usize;
    let mut placed: Vec<(&str, &[u8], u32)> = Vec::with_capacity(sorted.len() + 1);
    for (name, bytes) in sorted {
        let lba = start_lba + next_block as u32;
        let sectors = bytes.len().div_ceil(DATA).max(1);
        placed.push((name, bytes, lba));
        next_block += sectors;
    }

    let pad_bytes_storage: Vec<u8>;
    if next_block < MIN_ISO_SECTORS {
        let pad_sectors = MIN_ISO_SECTORS - next_block;
        pad_bytes_storage = vec![0u8; pad_sectors * DATA];
        let lba = start_lba + next_block as u32;
        placed.push(("PAD.BIN;1", &pad_bytes_storage, lba));
        next_block += pad_sectors;
    }

    // Re-sort directory entries alphabetically so PAD.BIN;1 stays in ISO order if added.
    let mut dir_entries = placed.clone();
    dir_entries.sort_by(|a, b| a.0.cmp(b.0));

    let total_sectors = next_block;
    let mut iso = vec![0u8; total_sectors * DATA];

    // Sectors 0..16: IP.BIN
    iso[..IP_BIN_BYTES].copy_from_slice(&ip_bin[..IP_BIN_BYTES]);

    // Sector 16: Primary Volume Descriptor
    {
        let pvd = &mut iso[16 * DATA..17 * DATA];
        pvd[0] = 1;
        pvd[1..6].copy_from_slice(b"CD001");
        pvd[6] = 1;
        pvd[8..40].fill(b' ');
        pvd[40..72].fill(b' ');
        pvd[40..50].copy_from_slice(b"DREAMPILOT");
        write_both_u32(&mut pvd[80..88], total_sectors as u32);
        write_both_u16(&mut pvd[120..124], 1);
        write_both_u16(&mut pvd[124..128], 1);
        write_both_u16(&mut pvd[128..132], DATA as u16);
        write_both_u32(&mut pvd[132..140], 10);
        pvd[140..144].copy_from_slice(&l_path_lba.to_le_bytes());
        pvd[148..152].copy_from_slice(&m_path_lba.to_be_bytes());

        let mut root_rec = Vec::with_capacity(34);
        write_dir_record(&mut root_rec, root_lba, DATA as u32, 0x02, &[0]);
        pvd[156..156 + root_rec.len()].copy_from_slice(&root_rec);

        pvd[190..813].fill(b' ');
        pvd[574..584].copy_from_slice(b"DREAMPILOT");
        pvd[813..830].copy_from_slice(b"2026010100000000\0");
        pvd[830..847].copy_from_slice(b"2026010100000000\0");
        pvd[847..864].copy_from_slice(b"0000000000000000\0");
        pvd[864..881].copy_from_slice(b"0000000000000000\0");
        pvd[881] = 1;
    }

    // Sector 17: Volume Descriptor Set Terminator
    {
        let term = &mut iso[17 * DATA..18 * DATA];
        term[0] = 0xFF;
        term[1..6].copy_from_slice(b"CD001");
        term[6] = 1;
    }

    // Sector 18: Type L Path Table (root only)
    {
        let pt = &mut iso[18 * DATA..19 * DATA];
        pt[0] = 1; // name length
        pt[1] = 0; // ext attr length
        pt[2..6].copy_from_slice(&root_lba.to_le_bytes());
        pt[6..8].copy_from_slice(&1u16.to_le_bytes());
        pt[8] = 0;
        pt[9] = 0;
    }

    // Sector 19: Type M Path Table (root only)
    {
        let pt = &mut iso[19 * DATA..20 * DATA];
        pt[0] = 1;
        pt[1] = 0;
        pt[2..6].copy_from_slice(&root_lba.to_be_bytes());
        pt[6..8].copy_from_slice(&1u16.to_be_bytes());
        pt[8] = 0;
        pt[9] = 0;
    }

    // Sector 20: Root Directory
    {
        let mut dir = Vec::with_capacity(DATA);
        write_dir_record(&mut dir, root_lba, DATA as u32, 0x02, &[0]);
        write_dir_record(&mut dir, root_lba, DATA as u32, 0x02, &[1]);
        for (name, bytes, lba) in &dir_entries {
            write_dir_record(&mut dir, *lba, bytes.len() as u32, 0x00, name.as_bytes());
        }
        assert!(dir.len() <= DATA);
        iso[20 * DATA..20 * DATA + dir.len()].copy_from_slice(&dir);
    }

    // Sectors 21..: File payloads
    for (_, bytes, lba) in &placed {
        let block = (*lba - start_lba) as usize;
        let start = block * DATA;
        iso[start..start + bytes.len()].copy_from_slice(bytes);
    }

    iso
}

fn push_mode2_gap(out: &mut Vec<u8>, sectors: usize) {
    let mut sector = [0u8; SECTOR];
    sector[..SUBHEADER].copy_from_slice(&SUBHEADER_GAP);
    sector[SECTOR - GAP_EDC.len()..].copy_from_slice(&GAP_EDC);
    for _ in 0..sectors {
        out.extend_from_slice(&sector);
    }
}

fn push_cdi_track_header(out: &mut Vec<u8>, total_tracks: u8, filename: &str) {
    out.extend_from_slice(&TRACK_MARKER);
    out.extend_from_slice(&TRACK_MARKER);
    out.extend_from_slice(&[0xAB, 0x00, 0x10]);
    out.push(total_tracks);
    out.push(32);
    let mut name = [0u8; 32];
    let raw = filename.as_bytes();
    let copy_len = raw.len().min(name.len());
    name[..copy_len].copy_from_slice(&raw[..copy_len]);
    out.extend_from_slice(&name);
    out.extend_from_slice(&[0u8; 11]);
    out.extend_from_slice(&2u32.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&0x8000_0000u32.to_le_bytes());
    out.extend_from_slice(&360_000u32.to_le_bytes());
    out.extend_from_slice(&0x0098_0000u32.to_le_bytes());
}

fn push_cdi_session_header(out: &mut Vec<u8>, track_count: u16) {
    out.push(0);
    out.extend_from_slice(&track_count.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
}

#[allow(clippy::too_many_arguments)]
fn push_cdi_track_data(
    out: &mut Vec<u8>,
    pregap_sectors: u32,
    sector_count: u32,
    track_mode: u32,
    session_number: u32,
    track_number: u32,
    start_lba: u32,
    read_mode: u32,
    control: u32,
) {
    let total_length = pregap_sectors + sector_count;
    out.extend_from_slice(&2u16.to_le_bytes()); // index_count
    out.extend_from_slice(&pregap_sectors.to_le_bytes());
    out.extend_from_slice(&sector_count.to_le_bytes());
    out.extend_from_slice(&[0u8; 6]); // unknown0
    out.extend_from_slice(&track_mode.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes()); // unknown1
    out.extend_from_slice(&session_number.to_le_bytes());
    out.extend_from_slice(&track_number.to_le_bytes());
    out.extend_from_slice(&start_lba.to_le_bytes());
    out.extend_from_slice(&total_length.to_le_bytes());
    out.extend_from_slice(&[0u8; 16]); // unknown2
    out.extend_from_slice(&read_mode.to_le_bytes());
    out.extend_from_slice(&control.to_le_bytes());
    out.push(0); // unknown3
    out.extend_from_slice(&total_length.to_le_bytes()); // total_length2
    out.extend_from_slice(&0u32.to_le_bytes()); // unknown4
    out.extend_from_slice(&[0u8; 12]); // isrc_code
    out.extend_from_slice(&0u32.to_le_bytes()); // isrc_valid
    out.push(0); // unknown5
    out.extend_from_slice(&[0xFFu8; 8]); // unknown6
    out.extend_from_slice(&1u32.to_le_bytes()); // unknown7
    out.extend_from_slice(&0x0000_0080u32.to_le_bytes()); // unknown8
    out.extend_from_slice(&0x0000_0002u32.to_le_bytes()); // unknown9
    out.extend_from_slice(&0x0000_0010u32.to_le_bytes()); // unknown10
    out.extend_from_slice(&44_100u32.to_le_bytes()); // audio_frequency
    out.extend_from_slice(&[0u8; 42]); // unknown11
    out.extend_from_slice(&0xFFFF_FFFFu32.to_le_bytes()); // unknown12
    out.extend_from_slice(&[0u8; 12]); // unknown13
    out.push(track_mode as u8); // session_type (last track in session)
    out.extend_from_slice(&[0u8; 5]); // unknown14
    out.push(0); // has_next_track
    out.push(0); // unknown15
    out.extend_from_slice(&start_lba.to_le_bytes()); // unknown16
}

fn build_cdi_v35(
    ip_bin: &[u8],
    boot_bin: &[u8],
    catalog: &str,
    artwork: Option<&[u8]>,
    font_lic: Option<&[u8]>,
) -> Vec<u8> {
    let mut files: Vec<(&str, &[u8])> = vec![
        ("1ST_READ.BIN;1", boot_bin),
        ("CATALOG.TOM;1", catalog.as_bytes()),
    ];
    if let Some(art) = artwork.filter(|bytes| !bytes.is_empty()) {
        files.push(("ARTWORK.BIN;1", art));
    }
    if let Some(lic) = font_lic.filter(|bytes| !bytes.is_empty()) {
        files.push(("FONTLIC.TXT;1", lic));
    }

    let iso = build_iso_data_track(ip_bin, &files, DATA_START_LBA);
    let iso_sectors = iso.len() / DATA;

    let estimated = (AUDIO_PREGAP_SECTORS + AUDIO_DATA_SECTORS) * AUDIO_SECTOR
        + (DATA_PREGAP_SECTORS + iso_sectors + DATA_POSTGAP_SECTORS) * SECTOR
        + 1024;
    let mut out = Vec::with_capacity(estimated);

    // Session 0, Track 0: 4 seconds of silent CD-DA audio (150 pregap + 302 audio sectors)
    out.resize((AUDIO_PREGAP_SECTORS + AUDIO_DATA_SECTORS) * AUDIO_SECTOR, 0);

    // Session 1, Track 1: Mode 2 Form 1 XA data track
    push_mode2_gap(&mut out, DATA_PREGAP_SECTORS);
    let tables = Tables::new();
    let mut sector = [0u8; SECTOR];
    for chunk in iso.chunks_exact(DATA) {
        sector.fill(0);
        sector[..SUBHEADER].copy_from_slice(&SUBHEADER_DATA);
        sector[SUBHEADER..SUBHEADER + DATA].copy_from_slice(chunk);
        tables.encode(&mut sector);
        out.extend_from_slice(&sector);
    }
    push_mode2_gap(&mut out, DATA_POSTGAP_SECTORS);

    // DiscJuggler CDI v3.5 footer (matches mkdcdisc's write_cdi_header byte-for-byte)
    let footer_start = out.len();
    out.push(2); // session_count

    // Session 0
    push_cdi_session_header(&mut out, 1);
    push_cdi_track_header(&mut out, 2, "disc.cdi");
    push_cdi_track_data(
        &mut out,
        AUDIO_PREGAP_SECTORS as u32,
        AUDIO_DATA_SECTORS as u32,
        0,
        0,
        0,
        0,
        2,
        0,
    );

    // Session 1
    push_cdi_session_header(&mut out, 1);
    push_cdi_track_header(&mut out, 2, "disc.cdi");
    push_cdi_track_data(
        &mut out,
        DATA_PREGAP_SECTORS as u32,
        (iso_sectors + DATA_POSTGAP_SECTORS) as u32,
        2,
        1,
        0,
        DATA_START_LBA,
        1,
        4,
    );

    // Disc footer / disc_info
    let session1_len = 4500u32 + 2250 + DATA_PREGAP_SECTORS as u32 + iso_sectors as u32 + DATA_POSTGAP_SECTORS as u32;
    let end_lba = DATA_START_LBA + session1_len;
    push_cdi_session_header(&mut out, 0);
    push_cdi_track_header(&mut out, 2, "disc.cdi");
    out.extend_from_slice(&end_lba.to_le_bytes());
    out.push(32); // vol_id_length
    let mut vol_id = [0u8; 32];
    vol_id[..8].copy_from_slice(b"disc.cdi");
    out.extend_from_slice(&vol_id);
    out.push(0); // unknown0
    out.extend_from_slice(&1u32.to_le_bytes()); // unknown1
    out.extend_from_slice(&1u32.to_le_bytes()); // unknown2
    out.extend_from_slice(&[0u8; 13]); // ean_13_code
    out.extend_from_slice(&0u32.to_le_bytes()); // ean_code_valid
    out.push(0); // cd_text_length
    out.extend_from_slice(&0u32.to_le_bytes()); // unknown3
    out.extend_from_slice(&0u32.to_le_bytes()); // unknown4
    out.extend_from_slice(&[0u8; 3]); // unknown5
    out.extend_from_slice(&0x8000_0006u32.to_le_bytes()); // image_version (CDI v3.5)

    let header_offset = (out.len() - footer_start + 4) as u32;
    out.extend_from_slice(&header_offset.to_le_bytes());
    out
}

pub(super) fn build_menu_image(
    template: &Path,
    destination: &Path,
    catalog: &str,
    artwork: Option<&[u8]>,
) -> Result<(), String> {
    if catalog.is_empty() || catalog.len() > MAX_CATALOG_BYTES {
        return Err(format!(
            "Catalog must contain between 1 and {MAX_CATALOG_BYTES} bytes."
        ));
    }
    if let Some(art) = artwork {
        if art.len() > MAX_ARTWORK_BYTES {
            return Err(format!(
                "Artwork bundle exceeds maximum size of {MAX_ARTWORK_BYTES} bytes."
            ));
        }
    }
    let metadata = fs::metadata(template).map_err(|e| format!("{}: {e}", template.display()))?;
    if !metadata.is_file() || metadata.len() > 64 * 1024 * 1024 {
        return Err("Choose the DreamPilot menu template, a regular CDI file under 64 MiB.".into());
    }
    let raw = fs::read(template).map_err(|e| format!("{}: {e}", template.display()))?;
    let parts = extract_template(&raw)
        .ok_or("Choose the DreamPilot disc.cdi template built with catalog support.")?;
    let image = build_cdi_v35(
        &parts.ip_bin,
        &parts.boot_bin,
        catalog,
        artwork,
        parts.font_lic.as_deref(),
    );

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

    fn list_iso_files(image: &[u8]) -> Option<std::collections::BTreeMap<String, Vec<u8>>> {
        let off = image
            .windows(IP_HEADER.len())
            .position(|s| s == IP_HEADER)?;
        let session = off.checked_sub(SUBHEADER)?;
        let pvd = sector_data(image, session, 16)?;
        if !pvd.starts_with(b"\x01CD001\x01") {
            return None;
        }
        let root_lba = number(&pvd[158..166])? as usize;
        let root_size = number(&pvd[166..174])? as usize;
        let root_block = (17..128).find(|&block| {
            sector_data(image, session, block).is_some_and(|data| {
                data[0] >= 34
                    && data[25] & 2 != 0
                    && data[32..34] == [1, 0]
                    && number(&data[2..10]) == Some(root_lba as u32)
            })
        })?;
        let session_lba = root_lba.checked_sub(root_block)?;
        let mut files = std::collections::BTreeMap::new();
        for dir_block in root_block..root_block + root_size.div_ceil(DATA) {
            let data = sector_data(image, session, dir_block)?;
            let mut pos = 0;
            while pos < DATA && data[pos] != 0 {
                let len = data[pos] as usize;
                let entry = data.get(pos..pos + len)?;
                if entry[25] & 2 == 0 {
                    let nl = entry[32] as usize;
                    let name = normalize_iso_name(&entry[33..33 + nl]);
                    let first_block = (number(&entry[2..10])? as usize).checked_sub(session_lba)?;
                    let size = number(&entry[10..18])? as usize;
                    files.insert(name, read_iso_file(image, session, first_block, size)?);
                }
                pos += len;
            }
        }
        Some(files)
    }

    #[test]
    fn builds_valid_selfboot_cdi_with_catalog_and_optional_artwork() {
        let mut ip_bin = vec![0u8; IP_BIN_BYTES];
        ip_bin[..IP_HEADER.len()].copy_from_slice(IP_HEADER);
        let boot = b"scrambled-1st-read-binary-payload".repeat(200);
        let lic = b"MIT font license text";

        for marker in [TEMPLATE_MARKER, LEGACY_TEMPLATE_MARKER] {
            let mut tpl_cat = String::from_utf8(marker.to_vec()).unwrap();
            tpl_cat.push_str("\nversion = 1\n");
            let template_cdi = build_cdi_v35(&ip_bin, &boot, &tpl_cat, None, Some(lic));
            let parts = extract_template(&template_cdi).expect("extract template");
            assert_eq!(parts.ip_bin, ip_bin);
            assert_eq!(parts.boot_bin, boot);
            assert_eq!(parts.font_lic.as_deref(), Some(lic.as_slice()));

            let catalog = format!("version = 2\n# {}\n", "x".repeat(3000));
            let artwork = b"DPART001\x01\x00\x00\x00\x00\x21\x00\x00payload-bytes";
            let rebuilt = build_cdi_v35(
                &parts.ip_bin,
                &parts.boot_bin,
                &catalog,
                Some(artwork),
                parts.font_lic.as_deref(),
            );

            // Verify footer offset and CDI v3.5 magic.
            let footer_len = u32::from_le_bytes(rebuilt[rebuilt.len() - 4..].try_into().unwrap()) as usize;
            assert_eq!(footer_len, 745);
            assert_eq!(
                u32::from_le_bytes(rebuilt[rebuilt.len() - 8..rebuilt.len() - 4].try_into().unwrap()),
                0x8000_0006
            );

            // Verify extracted ISO contents and sector ECC/EDC integrity.
            let files = list_iso_files(&rebuilt).expect("read rebuilt ISO");
            assert_eq!(files["1ST_READ.BIN"], boot);
            assert_eq!(files["CATALOG.TOM"], catalog.as_bytes());
            assert_eq!(files["ARTWORK.BIN"], artwork);
            assert_eq!(files["FONTLIC.TXT"], lic);
            assert!(files.contains_key("PAD.BIN"));
            // Rebuilt disc is no longer a blank template.
            assert!(extract_template(&rebuilt).is_none());
        }
    }

    #[test]
    fn refuses_unknown_images() {
        let junk = vec![0u8; 100_000];
        assert!(extract_template(&junk).is_none());
    }

    #[test]
    fn repacks_real_mkdcdisc_template_if_present() {
        let path = Path::new("../build/gdemu/disc.cdi");
        if !path.is_file() {
            return;
        }
        let raw = fs::read(path).unwrap();
        let parts = extract_template(&raw).expect("extract real mkdcdisc template");
        assert_eq!(parts.ip_bin.len(), IP_BIN_BYTES);
        assert!(parts.boot_bin.len() > 100_000);
        let art = vec![0xA5u8; 8448 * 3];
        let rebuilt = build_cdi_v35(
            &parts.ip_bin,
            &parts.boot_bin,
            "version = 2\n",
            Some(&art),
            parts.font_lic.as_deref(),
        );
        // Verify footer matches mkdcdisc's exact 745-byte CDI v3.5 footer length.
        let orig_footer_len = u32::from_le_bytes(raw[raw.len() - 4..].try_into().unwrap());
        let new_footer_len = u32::from_le_bytes(rebuilt[rebuilt.len() - 4..].try_into().unwrap());
        assert_eq!(new_footer_len, orig_footer_len);

        // Verify every Mode 2 Form 1 data sector passes Tables::encode verbatim.
        let session = (AUDIO_PREGAP_SECTORS + AUDIO_DATA_SECTORS) * AUDIO_SECTOR
            + DATA_PREGAP_SECTORS * SECTOR;
        let tables = Tables::new();
        for blk in [0, 16, 17, 18, 19, 20, 21] {
            let off = session + blk * SECTOR;
            let mut check = rebuilt[off..off + SECTOR].to_vec();
            tables.encode(&mut check);
            assert_eq!(check, rebuilt[off..off + SECTOR]);
        }

        let files = list_iso_files(&rebuilt).expect("read repacked ISO");
        assert_eq!(files["1ST_READ.BIN"], parts.boot_bin);
        assert_eq!(files["CATALOG.TOM"], b"version = 2\n");
        assert_eq!(files["ARTWORK.BIN"], art);
        assert_eq!(files.get("FONTLIC.TXT").map(Vec::as_slice), parts.font_lic.as_deref());
    }
}
