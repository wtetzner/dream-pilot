use super::{error, Track};
use std::collections::BTreeSet;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom};
use std::path::Path;

const SECTOR_BYTES: u64 = 2352;
const AUDIO_PAUSE: u32 = 150;
const DATA_PREGAP: u32 = 75;
const DATA_PAUSE: u32 = DATA_PREGAP + AUDIO_PAUSE;

fn has_split_data(tracks: &[Track]) -> bool {
    tracks.len() > 3 && tracks.last().unwrap().kind == 4
}

fn raw_mode1_at(sector: &[u8], lba: u64) -> bool {
    // Raw CD sectors address the frame including the 150-sector lead-in.
    // GD-ROMs can also use minute values above 99 in the address field.
    let frame = lba + 150;
    let bcd = |value| (value / 10) * 16 + value % 10;
    let address = [bcd(frame / 4500), bcd(frame / 75 % 60), bcd(frame % 75)];
    sector[..12] == [0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0]
        && sector[12..15].iter().copied().map(u64::from).eq(address)
        && sector[15] == 1
}

// Redump includes the pauses in the track files and starts the tracks at
// the beginning of those pauses. GDEMU expects the conventional GDI layout,
// whose track addresses and file sizes leave gaps for the pauses instead.
// https://github.com/SONIC3D/gdi-utils#manual-conversion-guide
pub(super) fn detect(tracks: &[Track]) -> Result<bool, String> {
    let [low_data, low_audio, high_data, remaining @ ..] = tracks else {
        return Ok(false);
    };
    if (low_data.kind, low_data.lba) != (4, 0)
        || low_audio.kind != 0
        || (high_data.kind, high_data.lba) != (4, 45000)
        || remaining.iter().enumerate().any(|(index, track)| {
            track.kind != 0 && !(index > 0 && index + 1 == remaining.len() && track.kind == 4)
        })
    {
        return Ok(false);
    }

    let mut files = BTreeSet::new();
    if tracks.iter().any(|track| {
        track.sector_size as u64 != SECTOR_BYTES
            || track.offset != 0
            || track.length % SECTOR_BYTES != 0
            || !files.insert(&track.file)
    }) {
        return Ok(false);
    }

    // A Redump GDI has contiguous tracks within each density area. In
    // particular this distinguishes already-converted images from Redump.
    for (index, pair) in tracks.windows(2).enumerate() {
        let end = u64::from(pair[0].lba) + pair[0].length / SECTOR_BYTES;
        let next = u64::from(pair[1].lba);
        if (index == 1 && end >= next) || (index != 1 && end != next) {
            return Ok(false);
        }
    }

    for track in [low_data, high_data] {
        let mut sector = [0; SECTOR_BYTES as usize];
        File::open(&track.file)
            .and_then(|mut file| file.read_exact(&mut sector))
            .map_err(|err| error(&track.file, err))?;
        if !raw_mode1_at(&sector, u64::from(track.lba)) {
            return Err(error(
                &track.file,
                "unexpected Redump data sector address or mode",
            ));
        }
    }

    // Check the sectors that would be discarded before rewriting anything.
    // An unexpected pause may contain data, so fail the import in that case.
    let mut pause = vec![0; AUDIO_PAUSE as usize * SECTOR_BYTES as usize];
    for track in tracks.iter().filter(|track| track.kind == 0) {
        if track.length <= pause.len() as u64 {
            return Err(error(&track.file, "Redump audio track is too short"));
        }
        File::open(&track.file)
            .and_then(|mut file| file.read_exact(&mut pause))
            .map_err(|err| error(&track.file, err))?;
        if pause.iter().any(|&byte| byte != 0) {
            return Err(error(&track.file, "Redump audio pause is not silent"));
        }
    }

    if has_split_data(tracks) {
        let track = tracks.last().unwrap();
        if track.length <= u64::from(DATA_PAUSE) * SECTOR_BYTES {
            return Err(error(&track.file, "Redump split data track is too short"));
        }
        let mut file = File::open(&track.file).map_err(|err| error(&track.file, err))?;
        file.seek(SeekFrom::Start(u64::from(DATA_PREGAP) * SECTOR_BYTES))
            .map_err(|err| error(&track.file, err))?;
        let mut sector = [0; SECTOR_BYTES as usize];
        for index in DATA_PREGAP..=DATA_PAUSE {
            file.read_exact(&mut sector)
                .map_err(|err| error(&track.file, err))?;
            if !raw_mode1_at(&sector, u64::from(track.lba) + u64::from(index))
                || (index < DATA_PAUSE && sector[16..2064].iter().any(|&byte| byte != 0))
            {
                return Err(error(&track.file, "unexpected Redump split data pause"));
            }
        }
    }
    Ok(true)
}

fn append_range(
    track: &Track,
    start: u64,
    length: u64,
    output: &mut File,
    destination: &Path,
) -> Result<(), String> {
    let mut input = File::open(&track.file).map_err(|err| error(&track.file, err))?;
    if input
        .metadata()
        .map_err(|err| error(&track.file, err))?
        .len()
        != track.length
    {
        return Err(error(&track.file, "source file changed while copying"));
    }
    input
        .seek(SeekFrom::Start(start))
        .map_err(|err| error(&track.file, err))?;
    let copied =
        io::copy(&mut input.take(length), output).map_err(|err| error(destination, err))?;
    if copied != length {
        return Err(error(&track.file, "source file changed while copying"));
    }
    Ok(())
}

struct TrackRange<'a> {
    track: &'a Track,
    start: u64,
    length: u64,
}

fn converted_ranges(tracks: &[Track], index: usize) -> (u32, Vec<TrackRange<'_>>) {
    let track = &tracks[index];
    let final_index = tracks.len() - 1;
    let split_data = has_split_data(tracks);
    let advance = if track.kind == 0 {
        AUDIO_PAUSE
    } else if split_data && index == final_index {
        DATA_PAUSE
    } else {
        0
    };
    let skip = u64::from(advance) * SECTOR_BYTES;
    let mut ranges = vec![TrackRange {
        track,
        start: skip,
        length: track.length - skip,
    }];
    if split_data && index + 1 == final_index {
        // The first 75 sectors of the final data file belong at the end of
        // its preceding audio track in the conventional GDI layout.
        ranges.push(TrackRange {
            track: &tracks[final_index],
            start: 0,
            length: u64::from(DATA_PREGAP) * SECTOR_BYTES,
        });
    }
    (advance, ranges)
}

// Called only for a verified Redump layout. Stream the converted track to
// the staging folder, leaving the original GDI and track files intact.
pub(super) fn copy_track(
    tracks: &[Track],
    index: usize,
    destination: &Path,
) -> Result<u32, String> {
    let track = &tracks[index];
    let (advance, ranges) = converted_ranges(tracks, index);
    let lba = track
        .lba
        .checked_add(advance)
        .ok_or_else(|| error(&track.file, "Redump track address overflow"))?;
    let mut output = File::create_new(destination).map_err(|err| error(destination, err))?;
    for range in ranges {
        append_range(
            range.track,
            range.start,
            range.length,
            &mut output,
            destination,
        )?;
    }
    output.sync_all().map_err(|err| error(destination, err))?;
    Ok(lba)
}

// On-card conversion replaces the only checked copy of an existing image.
// Reread the staged track and compare each range before replacing the source.
pub(super) fn verify_track(
    tracks: &[Track],
    index: usize,
    destination: &Track,
) -> Result<(), String> {
    let (advance, ranges) = converted_ranges(tracks, index);
    let original = &tracks[index];
    if original.lba.checked_add(advance) != Some(destination.lba)
        || original.number != destination.number
        || original.kind != destination.kind
        || original.sector_size != destination.sector_size
        || destination.offset != 0
        || destination.length != ranges.iter().map(|range| range.length).sum::<u64>()
    {
        return Err(error(&destination.file, "converted track layout differs"));
    }
    let mut converted =
        File::open(&destination.file).map_err(|err| error(&destination.file, err))?;
    let mut source_bytes = vec![0; 1024 * 1024];
    let mut converted_bytes = vec![0; source_bytes.len()];
    for range in ranges {
        let mut source =
            File::open(&range.track.file).map_err(|err| error(&range.track.file, err))?;
        source
            .seek(SeekFrom::Start(range.start))
            .map_err(|err| error(&range.track.file, err))?;
        let mut remaining = range.length;
        while remaining > 0 {
            let count = remaining.min(source_bytes.len() as u64) as usize;
            source
                .read_exact(&mut source_bytes[..count])
                .map_err(|err| error(&range.track.file, err))?;
            converted
                .read_exact(&mut converted_bytes[..count])
                .map_err(|err| error(&destination.file, err))?;
            if source_bytes[..count] != converted_bytes[..count] {
                return Err(error(
                    &destination.file,
                    "converted track verification failed",
                ));
            }
            remaining -= count as u64;
        }
    }
    Ok(())
}
