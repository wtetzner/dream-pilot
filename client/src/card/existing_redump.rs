use super::{
    error, game_image, matching_path, mkdir, move_path, parse_gdi, read_directory, redump,
    rollback, write_gdi, write_text, Track,
};
use std::collections::BTreeSet;
use std::fs::{self, File, OpenOptions};
use std::io;
use std::path::{Path, PathBuf};

const PREFIX: &str = ".dream-pilot-convert-";
const SLOT_MARKER: &str = "slot.txt";
const COMMIT_MARKER: &str = "committed.txt";

fn stage_path(root: &Path, slot: u16) -> PathBuf {
    root.join(format!("{PREFIX}{slot:02}"))
}

fn clean(stage: &Path) -> Result<(), String> {
    fs::remove_dir_all(stage).map_err(|err| error(stage, err))
}

// A conversion stages a complete replacement before moving the original
// folder. Recover an interrupted conversion before reading the card catalog.
// The commit marker is written before the original folder is removed.
pub(super) fn recover(root: &Path) -> Result<(), String> {
    for entry in read_directory(root)? {
        let name = entry.file_name();
        let Some(slot) = name
            .to_str()
            .and_then(|name| name.strip_prefix(PREFIX))
            .and_then(|name| name.parse::<u16>().ok())
        else {
            continue;
        };
        let stage = entry.path();
        if stage != stage_path(root, slot)
            || !(2..=super::MAX_SLOT).contains(&slot)
            || !entry
                .file_type()
                .map_err(|err| error(&stage, err))?
                .is_dir()
        {
            continue;
        }
        let marker = stage.join(SLOT_MARKER);
        if fs::read_to_string(&marker).ok().as_deref() != Some(&format!("{slot:02}\n")) {
            // Ignore directories that have no DreamPilot conversion marker.
            continue;
        }
        let folder = root.join(format!("{slot:02}"));
        let original = stage.join("original");
        let prepared = stage.join("prepared");
        let committed = fs::read_to_string(stage.join(COMMIT_MARKER))
            .ok()
            .as_deref()
            == Some("complete\n");

        if committed {
            let image = game_image(&folder)?;
            if super::extension(&image) != "gdi" || redump::detect(&parse_gdi(&image)?)? {
                return Err(error(
                    &stage,
                    "interrupted conversion has no valid installed GDI",
                ));
            }
        } else if original.exists() {
            game_image(&original)?;
            let mut renames = Vec::new();
            if folder.exists() {
                move_path(&folder, &prepared, &mut renames)?;
            }
            if let Err(err) = move_path(&original, &folder, &mut renames) {
                return Err(rollback_error(err, &stage, &renames));
            }
        } else {
            // Only a staged copy exists. The numbered folder is the original.
            game_image(&folder)?;
        }
        clean(&stage)?;
    }
    Ok(())
}

fn rollback_error(err: String, stage: &Path, renames: &[(PathBuf, PathBuf)]) -> String {
    match rollback(renames) {
        Ok(()) => format!(
            "{err}. Original game restored; recovery files are at {}",
            stage.display()
        ),
        Err(rollback) => format!(
            "{err}. Rollback also failed: {rollback}. Recovery files are at {}",
            stage.display()
        ),
    }
}

fn sidecar(path: &Path) -> Option<PathBuf> {
    let name = path.file_name()?.to_str()?;
    Some(path.with_file_name(format!("._{name}")))
}

// Keep all additional files, including name.txt, artwork and nested folders.
// Only the files referenced by the old GDI and their AppleDouble sidecars are
// replaced; the new track files are written using GDEMU-compatible names.
fn copy_extras(
    source: &Path,
    destination: &Path,
    excluded: &BTreeSet<PathBuf>,
) -> Result<(), String> {
    let mut entries = read_directory(source)?;
    // On macOS, copying a regular file to FAT can also create an AppleDouble
    // sidecar. Copy explicit sidecars last so they can preserve that metadata.
    entries.sort_by_key(|entry| {
        entry
            .file_name()
            .to_str()
            .is_some_and(|name| name.starts_with("._"))
    });
    for entry in entries {
        let path = entry.path();
        if excluded.contains(&path) {
            continue;
        }
        let name = entry.file_name();
        let target = destination.join(&name);
        let file_type = entry.file_type().map_err(|err| error(&path, err))?;
        if file_type.is_dir() {
            mkdir(&target)?;
            copy_extras(&path, &target, excluded)?;
        } else if file_type.is_file() {
            let mut replace_sidecar = false;
            if let Some(name) = name.to_str() {
                if let Some(existing) = matching_path(destination, name)? {
                    // Only overwrite a sidecar that the OS just generated for
                    // another file copied from this same source folder.
                    if !name
                        .strip_prefix("._")
                        .is_some_and(|name| source.join(name).is_file())
                    {
                        return Err(error(
                            &existing,
                            "metadata filename conflicts with converted game",
                        ));
                    }
                    replace_sidecar = true;
                }
            }
            let mut source = File::open(&path).map_err(|err| error(&path, err))?;
            let mut output = if replace_sidecar {
                OpenOptions::new().write(true).truncate(true).open(&target)
            } else {
                File::create_new(&target)
            }
            .map_err(|err| error(&target, err))?;
            let copied = io::copy(&mut source, &mut output).map_err(|err| error(&path, err))?;
            if copied != entry.metadata().map_err(|err| error(&path, err))?.len() {
                return Err(error(&path, "metadata file changed while copying"));
            }
            output.sync_all().map_err(|err| error(&target, err))?;
        } else {
            return Err(error(&path, "expected a regular file or directory"));
        }
    }
    Ok(())
}

fn prepare(image: &Path, folder: &Path, tracks: &[Track], staged: &Path) -> Result<(), String> {
    mkdir(staged)?;
    let replaced: Vec<_> = std::iter::once(image)
        .chain(tracks.iter().map(|track| track.file.as_path()))
        .collect();
    let excluded = replaced
        .iter()
        .flat_map(|path| std::iter::once(path.to_path_buf()).chain(sidecar(path)))
        .collect();
    copy_extras(folder, staged, &excluded)?;
    write_gdi(tracks, staged, true)?;
    let installed = parse_gdi(&staged.join("disc.gdi"))?;
    if installed.len() != tracks.len() || redump::detect(&installed)? {
        return Err(error(staged, "converted GDI layout is invalid"));
    }
    for (index, track) in installed.iter().enumerate() {
        redump::verify_track(tracks, index, track)?;
    }
    // Check that the input is still the same image and that the discarded
    // pause sectors are still safe to remove before replacing the folder.
    let current = parse_gdi(image)?;
    if current != tracks || !redump::detect(&current)? {
        return Err(error(image, "source GDI changed while converting"));
    }
    Ok(())
}

pub(super) fn convert(
    root: &Path,
    slot: u16,
    folder: &Path,
    image: &Path,
    tracks: &[Track],
) -> Result<(), String> {
    let stage = stage_path(root, slot);
    mkdir(&stage)?;
    let staged = stage.join("prepared");
    let original = stage.join("original");
    if let Err(err) = write_text(&stage.join(SLOT_MARKER), &format!("{slot:02}\n"))
        .and_then(|()| prepare(image, folder, tracks, &staged))
    {
        let _ = clean(&stage);
        return Err(err);
    }

    let mut renames = Vec::new();
    let result = move_path(folder, &original, &mut renames)
        .and_then(|()| move_path(&staged, folder, &mut renames))
        .and_then(|()| write_text(&stage.join(COMMIT_MARKER), "complete\n"));
    if let Err(err) = result {
        if let Err(rollback) = rollback(&renames) {
            return Err(format!(
                "{err}. Rollback also failed: {rollback}. Recovery files are at {}",
                stage.display()
            ));
        }
        let _ = clean(&stage);
        return Err(format!("{err}. Original game restored."));
    }
    // The verified replacement is installed. Reclaim the space used by the
    // redundant original so the next conversion can use it.
    clean(&stage).map_err(|err| format!("Slot {slot:02} converted, but cleanup failed: {err}"))
}
