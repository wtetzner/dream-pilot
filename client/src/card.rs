use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Component, Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

mod existing_redump;
mod redump;

const MAX_SLOT: u16 = 9999;
const MAX_FILE_BYTES: u64 = u32::MAX as u64;
const CATALOG_NAME: &str = "DREAMPILOT.TOML";
const LEGACY_CATALOG_NAME: &str = "VMUBRIDGE.TOML";
const CONFIG_NAME: &str = "GDEMU.INI";

#[derive(Debug, Clone)]
pub(super) struct Card {
    pub root: PathBuf,
    pub games: Vec<CardGame>,
    pub last_backup: Option<PathBuf>,
    pub last_converted: usize,
    folders: BTreeMap<u16, PathBuf>,
    original_catalogs: Vec<(PathBuf, String)>,
    original_config: Option<(PathBuf, String)>,
}

#[derive(Debug, Clone)]
pub(super) struct CardGame {
    pub slot: u16,
    pub title: String,
    pub favorite: bool,
    pub collections: Vec<String>,
    source: Source,
}

#[derive(Debug, Clone)]
enum Source {
    Existing(PathBuf),
    Import(PathBuf),
}

#[derive(Debug, Serialize, Deserialize)]
struct Catalog {
    version: u32,
    #[serde(default)]
    games: Vec<CatalogGame>,
}

#[derive(Debug, Serialize, Deserialize)]
struct CatalogGame {
    slot: u16,
    title: String,
    #[serde(default)]
    favorite: bool,
    #[serde(default)]
    collections: Vec<String>,
}

fn error(path: &Path, message: impl std::fmt::Display) -> String {
    format!("{}: {message}", path.display())
}

fn read_directory(path: &Path) -> Result<Vec<fs::DirEntry>, String> {
    fs::read_dir(path)
        .and_then(|entries| entries.collect())
        .map_err(|err| error(path, err))
}

fn matching_path(parent: &Path, name: &str) -> Result<Option<PathBuf>, String> {
    let mut matches = read_directory(parent)?.into_iter().filter(|entry| {
        entry
            .file_name()
            .to_str()
            .is_some_and(|n| n.eq_ignore_ascii_case(name))
    });
    let Some(first) = matches.next() else {
        return Ok(None);
    };
    if matches.next().is_some() {
        return Err(error(parent, format!("multiple files named {name}")));
    }
    Ok(Some(first.path()))
}

fn regular_file(path: &Path) -> Result<fs::Metadata, String> {
    let metadata = fs::symlink_metadata(path).map_err(|err| error(path, err))?;
    if !metadata.is_file() {
        return Err(error(path, "expected a regular file"));
    }
    Ok(metadata)
}

fn read_optional_text(parent: &Path, name: &str) -> Result<Option<(PathBuf, String)>, String> {
    matching_path(parent, name)?
        .map(|path| {
            if regular_file(&path)?.len() > 4 * 1024 * 1024 {
                return Err(error(&path, "metadata exceeds 4 MiB"));
            }
            let text = fs::read_to_string(&path).map_err(|err| error(&path, err))?;
            Ok((path, text))
        })
        .transpose()
}

// Prefer the DreamPilot catalog if both names exist. Keep both in the
// snapshot so saving can safely move them into the recovery backup.
fn read_catalogs(root: &Path) -> Result<Vec<(PathBuf, String)>, String> {
    let mut catalogs = Vec::new();
    for name in [CATALOG_NAME, LEGACY_CATALOG_NAME] {
        if let Some(catalog) = read_optional_text(root, name)? {
            catalogs.push(catalog);
        }
    }
    Ok(catalogs)
}

fn numbered_folders(root: &Path) -> Result<BTreeMap<u16, PathBuf>, String> {
    let mut folders = BTreeMap::new();
    for entry in read_directory(root)? {
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        if !name.bytes().all(|byte| byte.is_ascii_digit()) {
            continue;
        }
        let slot = name
            .parse::<u16>()
            .ok()
            .filter(|slot| (1..=MAX_SLOT).contains(slot))
            .ok_or_else(|| error(&entry.path(), "invalid GDEMU folder number"))?;
        if format!("{slot:02}") != name {
            return Err(error(&entry.path(), "incorrect GDEMU folder number format"));
        }
        if !entry
            .file_type()
            .map_err(|err| error(&entry.path(), err))?
            .is_dir()
        {
            return Err(error(&entry.path(), "expected a numbered GDEMU directory"));
        }
        folders.insert(slot, entry.path());
    }
    Ok(folders)
}

fn validate_entry(game: &CatalogGame) -> Result<(), String> {
    if !(2..=MAX_SLOT).contains(&game.slot) {
        return Err(format!("invalid GDEMU slot {}", game.slot));
    }
    if game.title.trim().is_empty()
        || game.title.len() > 127
        || game.title.chars().any(char::is_control)
    {
        return Err(format!(
            "slot {:02} requires a title of 1–127 UTF-8 bytes without control characters",
            game.slot
        ));
    }
    for collection in &game.collections {
        if collection.trim().is_empty()
            || collection.len() > 63
            || collection.chars().any(char::is_control)
        {
            return Err(format!("slot {:02} has a collection name exceeding 63 UTF-8 bytes or containing control characters", game.slot));
        }
    }
    Ok(())
}

fn parse_catalog(text: &str) -> Result<BTreeMap<u16, CatalogGame>, String> {
    let catalog: Catalog = toml::from_str(text).map_err(|err| format!("Invalid catalog: {err}"))?;
    if catalog.version != 1 {
        return Err(format!("unsupported catalog version {}", catalog.version));
    }
    let mut games = BTreeMap::new();
    for game in catalog.games {
        validate_entry(&game)?;
        if games.insert(game.slot, game).is_some() {
            return Err("duplicate slot in the GDEMU catalog".into());
        }
    }
    Ok(games)
}

fn game_image(folder: &Path) -> Result<PathBuf, String> {
    let mut paths = Vec::new();
    for extension in ["gdi", "cdi", "ccd", "mds", "iso"] {
        if let Some(path) = matching_path(folder, &format!("disc.{extension}"))? {
            regular_file(&path)?;
            paths.push(path);
        }
    }
    match paths.as_slice() {
        [path] => Ok(path.clone()),
        [] => Err(error(folder, "no supported disc image")),
        _ => Err(error(folder, "multiple disc images")),
    }
}

fn extension(path: &Path) -> String {
    path.extension()
        .and_then(|ext| ext.to_str())
        .unwrap_or_default()
        .to_ascii_lowercase()
}

#[derive(Debug, PartialEq, Eq)]
struct Track {
    number: u32,
    lba: u32,
    kind: u32,
    sector_size: u32,
    file: PathBuf,
    offset: u64,
    length: u64,
}

fn next_field<'a>(line: &mut &'a str) -> Option<&'a str> {
    *line = line.trim_start();
    if line.is_empty() {
        return None;
    }
    let end = line.find(char::is_whitespace).unwrap_or(line.len());
    let field = &line[..end];
    *line = &line[end..];
    Some(field)
}

fn track_path(base: &Path, name: &str) -> Result<PathBuf, String> {
    // A descriptor names files relative to itself. Keep paths within its directory.
    let path = Path::new(name);
    if name.contains('\\') || !path.components().all(|p| matches!(p, Component::Normal(_))) {
        return Err(format!("invalid GDI track name {name:?}"));
    }
    let mut result = base.to_owned();
    for component in path.components() {
        let Component::Normal(part) = component else {
            unreachable!()
        };
        let part = part.to_str().ok_or("invalid GDI track name")?;
        result = matching_path(&result, part)?
            .ok_or_else(|| error(base, format!("missing GDI track {name:?}")))?;
        if fs::symlink_metadata(&result)
            .map_err(|err| error(&result, err))?
            .is_symlink()
        {
            return Err(error(&result, "GDI track paths must not contain symlinks"));
        }
    }
    Ok(result)
}

fn parse_gdi(path: &Path) -> Result<Vec<Track>, String> {
    if regular_file(path)?.len() > 1024 * 1024 {
        return Err(error(path, "GDI descriptor exceeds 1 MiB"));
    }
    let text = fs::read_to_string(path).map_err(|err| error(path, err))?;
    let mut lines = text
        .trim_start_matches('\u{feff}')
        .lines()
        .filter(|line| !line.trim().is_empty());
    let count = lines
        .next()
        .and_then(|line| line.trim().parse::<usize>().ok())
        .filter(|n| (1..=99).contains(n))
        .ok_or_else(|| error(path, "invalid GDI track count"))?;
    let base = path
        .parent()
        .ok_or_else(|| error(path, "missing parent directory"))?;
    let mut tracks: Vec<Track> = Vec::with_capacity(count);
    for mut line in lines {
        if tracks.len() == count {
            return Err(error(path, "GDI track count does not match descriptor"));
        }
        let number: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid track number"))?;
        let lba: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid track address"))?;
        let kind: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid track type"))?;
        let sector_size: u32 = next_field(&mut line)
            .and_then(|s| s.parse().ok())
            .ok_or_else(|| error(path, "invalid sector size"))?;
        let line = line.trim();
        let (filename, offset) = line
            .rsplit_once(char::is_whitespace)
            .ok_or_else(|| error(path, "missing track filename or offset"))?;
        let filename = filename.trim();
        let filename = filename
            .strip_prefix('"')
            .and_then(|s| s.strip_suffix('"'))
            .unwrap_or(filename);
        let offset: u64 = offset
            .parse()
            .map_err(|err| error(path, format!("invalid track offset: {err}")))?;
        if filename.is_empty()
            || filename.contains('"')
            || number as usize != tracks.len() + 1
            || tracks.last().is_some_and(|previous| previous.lba >= lba)
            || !matches!(kind, 0 | 4)
            || !matches!(sector_size, 2048 | 2336 | 2352 | 2448)
        {
            return Err(error(path, "invalid GDI track layout"));
        }
        let file = track_path(base, filename)?;
        let length = regular_file(&file)?.len();
        if length > MAX_FILE_BYTES
            || offset
                .checked_add(sector_size as u64)
                .is_none_or(|end| end > length)
        {
            return Err(error(&file, "track too large for FAT32 or truncated"));
        }
        tracks.push(Track {
            number,
            lba,
            kind,
            sector_size,
            file,
            offset,
            length,
        });
    }
    if tracks.len() != count {
        return Err(error(path, "GDI track count does not match descriptor"));
    }
    Ok(tracks)
}

fn ip_title(bytes: &[u8]) -> Option<String> {
    if bytes.len() < 256 || !bytes.starts_with(b"SEGA SEGAKATANA ") {
        return None;
    }
    let title = std::str::from_utf8(&bytes[0x80..0x100])
        .ok()?
        .trim_matches(|c: char| c.is_whitespace() || c == '\0');
    if title.is_empty() || title.chars().any(char::is_control) {
        return None;
    }
    Some(title.into())
}

fn gdi_title(tracks: &[Track]) -> Option<String> {
    // The first data track in the high-density area contains IP.BIN.
    let track = tracks
        .iter()
        .find(|t| t.kind == 4 && t.lba >= 45000)
        .or_else(|| tracks.iter().find(|t| t.kind == 4))?;
    let mut file = File::open(&track.file).ok()?;
    file.seek(SeekFrom::Start(track.offset)).ok()?;
    let mut bytes = vec![0; track.sector_size as usize];
    file.read_exact(&mut bytes).ok()?;
    for offset in [0, 8, 16, 24] {
        if let Some(title) = bytes.get(offset..).and_then(ip_title) {
            return Some(title);
        }
    }
    None
}

fn cdi_title(path: &Path) -> Option<String> {
    // Self-boot CDIs usually put the data session at the start or just after a
    // short audio session. Search a bounded prefix for the IP.BIN signature.
    let mut file = File::open(path).ok()?.take(32 * 1024 * 1024);
    let mut buffer = vec![0; 64 * 1024 + 255];
    let mut prefix = 0;
    loop {
        let count = file.read(&mut buffer[prefix..]).ok()?;
        if count == 0 {
            return None;
        }
        let bytes = &buffer[..prefix + count];
        if let Some(title) = bytes.windows(16).enumerate().find_map(|(offset, window)| {
            (window == b"SEGA SEGAKATANA ")
                .then(|| ip_title(&bytes[offset..]))
                .flatten()
        }) {
            return Some(title);
        }
        let total = prefix + count;
        prefix = total.min(255);
        buffer.copy_within(total - prefix..total, 0);
    }
}

fn safe_title(text: &str, fallback: &str) -> String {
    let mut title = String::new();
    for c in text.trim().chars().filter(|c| !c.is_control()) {
        if title.len() + c.len_utf8() > 127 {
            break;
        }
        title.push(c);
    }
    if title.trim().is_empty() {
        fallback.into()
    } else {
        title
    }
}

fn inspect_import(path: &Path) -> Result<String, String> {
    let bytes = regular_file(path)?.len();
    if bytes == 0 || bytes > MAX_FILE_BYTES {
        return Err(error(path, "empty image or file too large for FAT32"));
    }
    let title = match extension(path).as_str() {
        "gdi" => {
            let tracks = parse_gdi(path)?;
            redump::detect(&tracks)?;
            gdi_title(&tracks)
        }
        "cdi" => cdi_title(path),
        _ => return Err(error(path, "select an extracted GDI or CDI image")),
    };
    let fallback = path
        .file_stem()
        .and_then(|p| p.to_str())
        .unwrap_or("Untitled game");
    let fallback = safe_title(fallback, "Untitled game");
    Ok(safe_title(title.as_deref().unwrap_or(&fallback), &fallback))
}

fn existing_title(folder: &Path, image: &Path, slot: u16) -> String {
    let fallback = format!("Game {slot:02}");
    let mut title = matching_path(folder, "name.txt")
        .ok()
        .flatten()
        .and_then(|path| {
            let mut bytes = Vec::new();
            File::open(path)
                .ok()?
                .take(4096)
                .read_to_end(&mut bytes)
                .ok()?;
            Some(bytes)
        })
        .map(|bytes| String::from_utf8_lossy(&bytes).into_owned())
        .filter(|text| !text.trim().is_empty());
    if title.is_none() {
        title = match extension(image).as_str() {
            "gdi" => parse_gdi(image).ok().and_then(|tracks| gdi_title(&tracks)),
            "cdi" => cdi_title(image),
            _ => None,
        };
    }
    safe_title(title.as_deref().unwrap_or(&fallback), &fallback)
}

impl Card {
    pub fn scan(root: &Path) -> Result<Self, String> {
        let root = root.canonicalize().map_err(|err| error(root, err))?;
        existing_redump::recover(&root)?;
        let folders = numbered_folders(&root)?;
        let original_catalogs = read_catalogs(&root)?;
        let original_config = read_optional_text(&root, CONFIG_NAME)?;
        let mut catalog = if let Some((path, text)) = original_catalogs.first() {
            parse_catalog(text).map_err(|err| error(path, err))?
        } else {
            BTreeMap::new()
        };
        let mut games = Vec::new();
        for (&slot, folder) in &folders {
            if slot == 1 {
                // Slot 01 is reserved for the boot menu. Its current contents
                // are preserved in a recovery folder when saving.
                continue;
            }
            let image = game_image(folder)?;
            let saved = catalog.remove(&slot);
            let title = saved
                .as_ref()
                .map(|g| g.title.clone())
                .unwrap_or_else(|| existing_title(folder, &image, slot));
            games.push(CardGame {
                slot,
                title,
                favorite: saved.as_ref().is_some_and(|g| g.favorite),
                collections: saved.map_or_else(Vec::new, |g| g.collections),
                source: Source::Existing(folder.clone()),
            });
        }
        Ok(Self {
            root,
            games,
            last_backup: None,
            last_converted: 0,
            folders,
            original_catalogs,
            original_config,
        })
    }

    pub fn import(&mut self, paths: &[PathBuf]) -> Result<(), String> {
        if self.games.len() + paths.len() > MAX_SLOT as usize - 1 {
            return Err("GDEMU supports up to 9998 games plus the menu".into());
        }
        let mut additions = Vec::new();
        for path in paths {
            let path = path.canonicalize().map_err(|err| error(path, err))?;
            additions.push(CardGame {
                slot: (self.games.len() + additions.len() + 2) as u16,
                title: inspect_import(&path)?,
                favorite: false,
                collections: Vec::new(),
                source: Source::Import(path),
            });
        }
        self.games.extend(additions);
        Ok(())
    }

    pub fn save(&self, template: &Path) -> Result<Card, String> {
        self.save_with(template, crate::menu_image::build_menu_image)
    }

    fn save_with(
        &self,
        template: &Path,
        build_menu: impl FnOnce(&Path, &Path, &str) -> Result<(), String>,
    ) -> Result<Card, String> {
        let catalog = self.catalog()?;
        let serialized = toml::to_string_pretty(&catalog).map_err(|err| err.to_string())?;
        if serialized.len() > 4 * 1024 * 1024 {
            return Err("GDEMU catalog exceeds the 4 MiB menu capacity".into());
        }

        // A previous save may have been interrupted after a game was swapped
        // but before its recovery directory was cleaned up. Resolve that in
        // the original slot before this save can reorder the library.
        existing_redump::recover(&self.root)?;
        self.validate_snapshot()?;
        let backup = create_backup(&self.root)?;
        let staged = backup.join("prepared");
        let previous = backup.join("previous");
        let result = self.prepare_menu(&staged, &previous, template, &serialized, build_menu);
        if let Err(err) = result {
            let _ = fs::remove_dir_all(&backup);
            return Err(err);
        }

        if let Err(err) = self.validate_snapshot() {
            let _ = fs::remove_dir_all(&backup);
            return Err(err);
        }

        // Normalize retained games in their current slots before changing the
        // catalog or folder numbering. Each conversion is committed on its
        // own, so the SD card only needs room for one converted image at a time.
        let converted = match self.convert_existing_games() {
            Ok(count) => count,
            Err(err) => {
                let _ = fs::remove_dir_all(&backup);
                return Err(err);
            }
        };
        if let Err(err) = self.prepare_imports(&staged) {
            let _ = fs::remove_dir_all(&backup);
            return Err(conversion_error(err, converted));
        }
        // Copying new games may take minutes. Check the card's layout again
        // before renaming anything to ensure the draft is still applicable.
        if let Err(err) = self.validate_snapshot() {
            let _ = fs::remove_dir_all(&backup);
            return Err(conversion_error(err, converted));
        }

        let mut renames = Vec::new();
        if let Err(err) = self.install(&staged, &previous, &mut renames) {
            if let Err(rollback) = rollback(&renames) {
                return Err(conversion_error(
                    format!(
                        "{err}. Rollback also failed: {rollback}. Recovery files are at {}",
                        backup.display()
                    ),
                    converted,
                ));
            }
            let _ = fs::remove_dir_all(&backup);
            return Err(conversion_error(
                format!("{err}. Previous card layout restored."),
                converted,
            ));
        }
        let _ = fs::remove_dir(&staged);
        // The backup contains the original menu, catalog and config, plus
        // any removed game folders. Kept outside the numbered GDEMU range.
        let mut card = Self::scan(&self.root)
            .map_err(|err| format!("Card saved, but reloading it failed: {err}"))?;
        card.last_backup = Some(backup);
        card.last_converted = converted;
        Ok(card)
    }

    fn convert_existing_games(&self) -> Result<usize, String> {
        // Inspect all retained games first. Reject an unsafe conversion before
        // changing any game, even when it is at the end of the game list.
        let mut candidates = Vec::new();
        for game in &self.games {
            let Source::Existing(folder) = &game.source else {
                continue;
            };
            let image = game_image(folder)?;
            if extension(&image) == "gdi" {
                let Ok(tracks) = parse_gdi(&image) else {
                    continue;
                };
                if redump::detect(&tracks)? {
                    candidates.push((game.slot, folder, image, tracks));
                }
            }
        }
        let mut completed = 0;
        for (slot, folder, image, tracks) in candidates {
            if let Err(err) = existing_redump::convert(&self.root, slot, folder, &image, &tracks) {
                return Err(conversion_error(err, completed));
            }
            completed += 1;
        }
        Ok(completed)
    }

    fn catalog(&self) -> Result<Catalog, String> {
        if self.games.len() > MAX_SLOT as usize - 1 {
            return Err("too many GDEMU games".into());
        }
        let mut games = Vec::new();
        for (index, game) in self.games.iter().enumerate() {
            let entry = CatalogGame {
                slot: (index + 2) as u16,
                title: game.title.trim().to_string(),
                favorite: game.favorite,
                collections: game
                    .collections
                    .iter()
                    .map(|c| c.trim().to_string())
                    .collect(),
            };
            validate_entry(&entry)?;
            games.push(entry);
        }
        Ok(Catalog { version: 1, games })
    }

    fn validate_snapshot(&self) -> Result<(), String> {
        if numbered_folders(&self.root)? != self.folders
            || read_catalogs(&self.root)? != self.original_catalogs
            || read_optional_text(&self.root, CONFIG_NAME)? != self.original_config
        {
            return Err("The card changed since it was opened. Reload it before saving.".into());
        }
        let mut selected = BTreeSet::new();
        for game in &self.games {
            if let Source::Existing(folder) = &game.source {
                if !selected.insert(folder)
                    || game.slot == 1
                    || self.folders.get(&game.slot) != Some(folder)
                {
                    return Err("Invalid or duplicate source folder in game list".into());
                }
            }
        }
        Ok(())
    }

    fn prepare_menu(
        &self,
        staged: &Path,
        previous: &Path,
        template: &Path,
        catalog: &str,
        build_menu: impl FnOnce(&Path, &Path, &str) -> Result<(), String>,
    ) -> Result<(), String> {
        mkdir(staged)?;
        mkdir(previous)?;
        let menu = staged.join("01");
        mkdir(&menu)?;
        build_menu(template, &menu.join("disc.cdi"), catalog)?;
        write_text(&menu.join("name.txt"), "DreamPilot\n")?;
        write_text(&staged.join(CATALOG_NAME), catalog)?;
        write_text(
            &staged.join(CONFIG_NAME),
            &boot_config(self.original_config.as_ref().map_or("", |(_, text)| text)),
        )?;
        Ok(())
    }

    fn prepare_imports(&self, staged: &Path) -> Result<(), String> {
        for (index, game) in self.games.iter().enumerate() {
            if let Source::Import(image) = &game.source {
                let folder = staged.join(format!("{:02}", index + 2));
                mkdir(&folder)?;
                import_disc(image, &folder)?;
                write_text(&folder.join("name.txt"), &game.title)?;
            }
        }
        Ok(())
    }

    fn install(
        &self,
        staged: &Path,
        previous: &Path,
        renames: &mut Vec<(PathBuf, PathBuf)>,
    ) -> Result<(), String> {
        for folder in self.folders.values() {
            move_path(folder, &previous.join(folder.file_name().unwrap()), renames)?;
        }
        for (path, _) in self.original_catalogs.iter().chain(&self.original_config) {
            move_path(path, &previous.join(path.file_name().unwrap()), renames)?;
        }
        move_path(&staged.join("01"), &self.root.join("01"), renames)?;
        for (index, game) in self.games.iter().enumerate() {
            let target = format!("{:02}", index + 2);
            let source = match &game.source {
                Source::Existing(folder) => previous.join(folder.file_name().unwrap()),
                Source::Import(_) => staged.join(&target),
            };
            move_path(&source, &self.root.join(&target), renames)?;
        }
        for name in [CATALOG_NAME, CONFIG_NAME] {
            move_path(&staged.join(name), &self.root.join(name), renames)?;
        }
        Ok(())
    }
}

fn boot_config(old: &str) -> String {
    let mut result = String::new();
    for line in old.lines().filter(|line| {
        !line
            .split_once('=')
            .is_some_and(|(key, _)| key.trim().eq_ignore_ascii_case("reset_goto"))
    }) {
        result.push_str(line);
        result.push('\n');
    }
    result.push_str("reset_goto = 1\n");
    result
}

fn mkdir(path: &Path) -> Result<(), String> {
    fs::create_dir(path).map_err(|err| error(path, err))
}

fn create_backup(root: &Path) -> Result<PathBuf, String> {
    let timestamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs();
    for index in 0..1000 {
        let path = root.join(format!(".dream-pilot-backup-{timestamp}-{index}"));
        match fs::create_dir(&path) {
            Ok(()) => return Ok(path),
            Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(err) => return Err(error(&path, err)),
        }
    }
    Err("Unable to allocate a GDEMU card recovery directory".into())
}

fn write_text(path: &Path, text: &str) -> Result<(), String> {
    File::create_new(path)
        .and_then(|mut file| {
            file.write_all(text.as_bytes())?;
            file.sync_all()
        })
        .map_err(|err| error(path, err))
}

fn copy_track(source: &Path, destination: &Path) -> Result<(), String> {
    // Recheck size when copying, since the source may have changed since import.
    let bytes = regular_file(source)?.len();
    if bytes == 0 || bytes > MAX_FILE_BYTES {
        return Err(error(source, "empty file or file too large for FAT32"));
    }
    let mut input = File::open(source).map_err(|err| error(source, err))?;
    let mut output = File::create_new(destination).map_err(|err| error(destination, err))?;
    let copied = std::io::copy(&mut input, &mut output).map_err(|err| error(destination, err))?;
    if copied != bytes {
        return Err(error(source, "source file changed while copying"));
    }
    output.sync_all().map_err(|err| error(destination, err))
}

fn import_disc(image: &Path, folder: &Path) -> Result<(), String> {
    match extension(image).as_str() {
        "cdi" => copy_track(image, &folder.join("disc.cdi")),
        "gdi" => {
            let tracks = parse_gdi(image)?;
            let convert = redump::detect(&tracks)?;
            write_gdi(&tracks, folder, convert)
        }
        _ => Err(error(image, "unsupported game image")),
    }
}

fn write_gdi(tracks: &[Track], folder: &Path, convert: bool) -> Result<(), String> {
    let mut descriptor = format!("{}\n", tracks.len());
    let mut copied: BTreeMap<PathBuf, String> = BTreeMap::new();
    for (index, track) in tracks.iter().enumerate() {
        let mut lba = track.lba;
        let filename = if let Some(filename) = copied.get(&track.file) {
            filename.clone()
        } else {
            // GDEMU requires DOS 8.3 filenames. Rewrite the descriptor
            // when normalizing arbitrary source track filenames.
            let ext = if track.kind == 0 { "raw" } else { "bin" };
            let filename = format!("track{:02}.{ext}", track.number);
            if let Some(path) = matching_path(folder, &filename)? {
                return Err(error(&path, "track filename conflicts with existing file"));
            }
            let destination = folder.join(&filename);
            if convert {
                lba = redump::copy_track(tracks, index, &destination)?;
            } else {
                copy_track(&track.file, &destination)?;
            }
            copied.insert(track.file.clone(), filename.clone());
            filename
        };
        use std::fmt::Write as _;
        writeln!(
            &mut descriptor,
            "{} {} {} {} {} {}",
            track.number, lba, track.kind, track.sector_size, filename, track.offset
        )
        .unwrap();
    }
    write_text(&folder.join("disc.gdi"), &descriptor)
}

fn conversion_error(error: String, completed: usize) -> String {
    if completed == 0 {
        error
    } else {
        format!("{error}. {completed} existing GDI image(s) were already converted in their original slots.")
    }
}

fn move_path(
    source: &Path,
    destination: &Path,
    renames: &mut Vec<(PathBuf, PathBuf)>,
) -> Result<(), String> {
    ensure_absent(destination)?;

    fs::rename(source, destination)
        .map_err(|err| format!("{} → {}: {err}", source.display(), destination.display()))?;
    renames.push((source.to_owned(), destination.to_owned()));
    Ok(())
}

fn ensure_absent(path: &Path) -> Result<(), String> {
    match path.symlink_metadata() {
        Ok(_) => Err(error(path, "destination already exists")),
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(err) => Err(error(path, err)),
    }
}

fn rollback(renames: &[(PathBuf, PathBuf)]) -> Result<(), String> {
    let mut errors = Vec::new();
    for (source, destination) in renames.iter().rev() {
        if let Err(err) = ensure_absent(source)
            .and_then(|()| fs::rename(destination, source).map_err(|err| err.to_string()))
        {
            errors.push(format!(
                "{} → {}: {err}",
                destination.display(),
                source.display()
            ));
        }
    }
    if errors.is_empty() {
        Ok(())
    } else {
        Err(errors.join(". "))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct TestDir(PathBuf);
    impl TestDir {
        fn new() -> Self {
            Self(create_backup(&std::env::temp_dir()).unwrap())
        }
    }
    impl Drop for TestDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn fake_menu(_: &Path, destination: &Path, catalog: &str) -> Result<(), String> {
        write_text(destination, catalog)
    }

    fn cdi(root: &Path, slot: u16, title: &str) {
        let dir = root.join(format!("{slot:02}"));
        mkdir(&dir).unwrap();
        write_text(&dir.join("disc.cdi"), title).unwrap();
        write_text(&dir.join("name.txt"), title).unwrap();
    }

    #[test]
    fn save_reorders_imports_and_persists_catalog_with_recovery_backup() {
        let card = TestDir::new();
        let source = TestDir::new();
        cdi(&card.0, 1, "Old menu");
        cdi(&card.0, 2, "Remove");
        cdi(&card.0, 4, "Retain");
        write_text(
            &card.0.join(CONFIG_NAME),
            "image_tests = 0\nreset_goto = 4\n",
        )
        .unwrap();
        write_text(&card.0.join("other.txt"), "Keep").unwrap();
        let imported = source.0.join("New Game.cdi");
        write_text(&imported, "New image").unwrap();

        let mut draft = Card::scan(&card.0).unwrap();
        assert_eq!(draft.games.len(), 2);
        assert_eq!(draft.games[1].slot, 4);
        draft.games.remove(0);
        draft.import(&[imported]).unwrap();
        draft.games.swap(0, 1);
        draft.games[0].favorite = true;
        draft.games[0].collections = vec!["Arcade".into(), "日本語".into()];
        draft.games[1].title = "Renamed Retain".into();

        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(updated.games.len(), 2);
        assert_eq!(updated.games[0].slot, 2);
        assert_eq!(updated.games[1].slot, 3);
        assert_eq!(updated.games[0].title, "New Game");
        assert_eq!(updated.games[1].title, "Renamed Retain");
        assert!(updated.games[0].favorite);
        assert_eq!(updated.games[0].collections, ["Arcade", "日本語"]);
        assert_eq!(
            fs::read_to_string(card.0.join("03/disc.cdi")).unwrap(),
            "Retain"
        );
        assert_eq!(
            fs::read_to_string(card.0.join("02/disc.cdi")).unwrap(),
            "New image"
        );
        assert_eq!(
            fs::read_to_string(card.0.join("01/disc.cdi")).unwrap(),
            fs::read_to_string(card.0.join(CATALOG_NAME)).unwrap()
        );
        assert_eq!(
            fs::read_to_string(card.0.join("other.txt")).unwrap(),
            "Keep"
        );
        assert_eq!(
            fs::read_to_string(card.0.join(CONFIG_NAME)).unwrap(),
            "image_tests = 0\nreset_goto = 1\n"
        );
        let backup = updated.last_backup.unwrap().join("previous");
        assert_eq!(
            fs::read_to_string(backup.join("01/disc.cdi")).unwrap(),
            "Old menu"
        );
        assert_eq!(
            fs::read_to_string(backup.join("02/disc.cdi")).unwrap(),
            "Remove"
        );
        assert!(!backup.join("04").exists());
        assert!(!card.0.join("04").exists());
    }

    #[test]
    fn migrates_legacy_catalog_and_preserves_favorites_and_collections() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Game");
        let legacy_catalog = "version = 1\n[[games]]\nslot = 2\ntitle = \"Legacy title\"\nfavorite = true\ncollections = [\"Arcade\"]\n";
        write_text(&root.0.join(LEGACY_CATALOG_NAME), legacy_catalog).unwrap();
        let draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games[0].title, "Legacy title");
        assert!(draft.games[0].favorite);
        assert_eq!(draft.games[0].collections, ["Arcade"]);

        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert!(updated.games[0].favorite);
        assert_eq!(updated.games[0].collections, ["Arcade"]);
        assert!(root.0.join(CATALOG_NAME).is_file());
        assert!(!root.0.join(LEGACY_CATALOG_NAME).exists());
        assert_eq!(
            fs::read_to_string(root.0.join("01/name.txt")).unwrap(),
            "DreamPilot\n"
        );
        assert_eq!(
            fs::read_to_string(
                updated
                    .last_backup
                    .unwrap()
                    .join("previous")
                    .join(LEGACY_CATALOG_NAME)
            )
            .unwrap(),
            legacy_catalog
        );
    }

    #[test]
    fn prefers_new_catalog_and_backs_up_both_names() {
        let root = TestDir::new();
        cdi(&root.0, 2, "Game");
        let legacy = "version = 1\n[[games]]\nslot = 2\ntitle = \"Old title\"\n";
        let current = "version = 1\n[[games]]\nslot = 2\ntitle = \"New title\"\n";
        write_text(&root.0.join(LEGACY_CATALOG_NAME), legacy).unwrap();
        write_text(&root.0.join(CATALOG_NAME), current).unwrap();
        let draft = Card::scan(&root.0).unwrap();
        assert_eq!(draft.games[0].title, "New title");
        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        let backup = updated.last_backup.unwrap().join("previous");
        assert_eq!(
            fs::read_to_string(backup.join(LEGACY_CATALOG_NAME)).unwrap(),
            legacy
        );
        assert_eq!(
            fs::read_to_string(backup.join(CATALOG_NAME)).unwrap(),
            current
        );
    }

    #[test]
    fn rejects_stale_drafts_and_preserves_menu_when_build_fails() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Original");
        let draft = Card::scan(&root.0).unwrap();
        assert!(draft
            .save_with(Path::new("unused"), |_, _, _| Err("failure".into()))
            .is_err());
        assert_eq!(
            fs::read_to_string(root.0.join("01/disc.cdi")).unwrap(),
            "Original"
        );
        cdi(&root.0, 2, "New");
        assert!(draft
            .save_with(Path::new("unused"), fake_menu)
            .unwrap_err()
            .contains("changed"));
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.cdi")).unwrap(),
            "New"
        );
    }

    #[test]
    fn rollback_restores_folders_after_partial_install() {
        let root = TestDir::new();
        let source = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Old game");
        write_text(&root.0.join(CONFIG_NAME), "reset_goto = 1").unwrap();
        let image = source.0.join("New Game.cdi");
        write_text(&image, "New data").unwrap();
        let mut draft = Card::scan(&root.0).unwrap();
        draft.import(&[image]).unwrap();

        let backup = create_backup(&root.0).unwrap();
        let staged = backup.join("prepared");
        let previous = backup.join("previous");
        let catalog = toml::to_string(&draft.catalog().unwrap()).unwrap();
        draft
            .prepare_menu(&staged, &previous, Path::new("unused"), &catalog, fake_menu)
            .unwrap();
        draft.prepare_imports(&staged).unwrap();
        // Model a failed rename of the new game after the old menu and game
        // were already moved aside and the new menu was already installed.
        fs::remove_dir_all(staged.join("03")).unwrap();
        let mut renames = Vec::new();
        assert!(draft.install(&staged, &previous, &mut renames).is_err());
        rollback(&renames).unwrap();
        assert_eq!(
            fs::read_to_string(root.0.join("01/disc.cdi")).unwrap(),
            "Old menu"
        );
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.cdi")).unwrap(),
            "Old game"
        );
        assert_eq!(
            fs::read_to_string(root.0.join(CONFIG_NAME)).unwrap(),
            "reset_goto = 1"
        );
        assert!(!root.0.join("03").exists());
    }

    #[test]
    fn gdi_import_renames_tracks_and_extracts_title() {
        let root = TestDir::new();
        let source = TestDir::new();
        let image = source.0.join("My Game.gdi");
        let mut track = vec![0; 2352];
        track[16..32].copy_from_slice(b"SEGA SEGAKATANA ");
        track[16 + 0x80..16 + 0x80 + 7].copy_from_slice(b"IP GAME");
        fs::write(source.0.join("Long track filename.bin"), &track).unwrap();
        write_text(&image, "1\n1 45000 4 2352 \"Long track filename.bin\" 0\n").unwrap();
        let mut draft = Card::scan(&root.0).unwrap();
        draft.import(&[image]).unwrap();
        assert_eq!(draft.games[0].title, "IP GAME");
        draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(
            fs::read_to_string(root.0.join("02/disc.gdi")).unwrap(),
            "1\n1 45000 4 2352 track01.bin 0\n"
        );
        assert_eq!(fs::read(root.0.join("02/track01.bin")).unwrap(), track);
    }

    #[test]
    fn cdi_title_across_chunk_boundary() {
        let root = TestDir::new();
        let image = root.0.join("test.cdi");
        let mut data = vec![0; 90 * 1024];
        let start = 64 * 1024 + 250;
        data[start..start + 16].copy_from_slice(b"SEGA SEGAKATANA ");
        data[start + 0x80..start + 0x80 + 5].copy_from_slice(b"TITLE");
        fs::write(&image, &data).unwrap();
        assert_eq!(cdi_title(&image), Some("TITLE".into()));
    }

    #[test]
    fn empty_catalog_and_track_traversal() {
        let source = TestDir::new();
        let root = TestDir::new();
        let mut draft = Card::scan(&root.0).unwrap();
        let image = source.0.join("bad.gdi");
        write_text(&image, "1\n1 45000 4 2352 ../track.bin 0\n").unwrap();
        assert!(draft.import(&[image]).is_err());
        assert!(draft.games.is_empty());
        let empty = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert!(empty.games.is_empty());
        assert!(
            parse_catalog(&fs::read_to_string(root.0.join(CATALOG_NAME)).unwrap())
                .unwrap()
                .is_empty()
        );
    }

    const REDUMP_TEST_SECTOR_SIZE: usize = 2352;

    fn redump_test_bcd(value: u32) -> u8 {
        ((value / 10) * 16 + value % 10) as u8
    }

    // Raw Mode 1 header and user data only. The importer checks the address,
    // mode and zero payload of the padding without needing synthetic ECC/EDC.
    fn redump_test_data(lba: u32, sectors: usize, payload: u8) -> Vec<u8> {
        let mut bytes = vec![0; sectors * REDUMP_TEST_SECTOR_SIZE];
        for (index, sector) in bytes.chunks_exact_mut(REDUMP_TEST_SECTOR_SIZE).enumerate() {
            sector[1..11].fill(0xff);
            let fad = lba + index as u32 + 150;
            sector[12] = redump_test_bcd(fad / (75 * 60));
            sector[13] = redump_test_bcd(fad / 75 % 60);
            sector[14] = redump_test_bcd(fad % 75);
            sector[15] = 1;
            sector[16..16 + 2048].fill(payload);
        }
        bytes
    }

    fn redump_test_audio(sectors: usize, payload: u8) -> Vec<u8> {
        let mut bytes = vec![0; (150 + sectors) * REDUMP_TEST_SECTOR_SIZE];
        bytes[150 * REDUMP_TEST_SECTOR_SIZE..].fill(payload);
        bytes
    }

    type RedumpTestTrack = (u32, u32, Vec<u8>);

    fn redump_test_basic_tracks() -> Vec<RedumpTestTrack> {
        let mut high_data = redump_test_data(45000, 8, 0x33);
        high_data[16..32].copy_from_slice(b"SEGA SEGAKATANA ");
        high_data[16 + 0x80..16 + 0x100].fill(b' ');
        high_data[16 + 0x80..16 + 0x80 + 11].copy_from_slice(b"REDUMP TEST");
        vec![
            (0, 4, redump_test_data(0, 8, 0x11)),
            (8, 0, redump_test_audio(5, 0x22)),
            (45000, 4, high_data),
        ]
    }

    fn redump_test_descriptor(tracks: &[RedumpTestTrack], installed: bool) -> String {
        use std::fmt::Write as _;
        let mut descriptor = format!("{}\n", tracks.len());
        for (index, (lba, kind, _)) in tracks.iter().enumerate() {
            let number = index + 1;
            let name = if installed {
                let ext = if *kind == 0 { "raw" } else { "bin" };
                format!("track{number:02}.{ext}")
            } else {
                format!("source{number:02}.bin")
            };
            writeln!(&mut descriptor, "{number} {lba} {kind} 2352 {name} 0").unwrap();
        }
        descriptor
    }

    fn redump_test_write(root: &Path, tracks: &[RedumpTestTrack]) -> PathBuf {
        for (index, (_, _, data)) in tracks.iter().enumerate() {
            fs::write(root.join(format!("source{:02}.bin", index + 1)), data).unwrap();
        }
        let disc = root.join("test.gdi");
        write_text(&disc, &redump_test_descriptor(tracks, false)).unwrap();
        disc
    }

    fn redump_test_assert_tracks(root: &Path, tracks: &[RedumpTestTrack], installed: bool) {
        let descriptor = root.join(if installed { "disc.gdi" } else { "test.gdi" });
        assert_eq!(
            fs::read_to_string(descriptor).unwrap(),
            redump_test_descriptor(tracks, installed)
        );
        for (index, (_, kind, data)) in tracks.iter().enumerate() {
            let number = index + 1;
            let filename = if installed {
                let ext = if *kind == 0 { "raw" } else { "bin" };
                format!("track{number:02}.{ext}")
            } else {
                format!("source{number:02}.bin")
            };
            assert_eq!(
                fs::read(root.join(filename)).unwrap(),
                *data,
                "track {number}"
            );
        }
    }

    fn redump_test_import(card: &Path, image: PathBuf) {
        let mut draft = Card::scan(card).unwrap();
        draft.import(&[image]).unwrap();
        assert_eq!(draft.games[0].title, "REDUMP TEST");
        let saved = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.games.len(), 1);
        assert_eq!(saved.games[0].title, "REDUMP TEST");
    }

    #[test]
    fn redump_three_track_import_trims_only_audio_pause() {
        let source = TestDir::new();
        let card = TestDir::new();
        let tracks = redump_test_basic_tracks();
        let image = redump_test_write(&source.0, &tracks);
        redump_test_import(&card.0, image);

        let mut normalized = tracks.clone();
        normalized[1].0 += 150;
        normalized[1].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        redump_test_assert_tracks(&card.0.join("02"), &normalized, true);
        redump_test_assert_tracks(&source.0, &tracks, false);
    }

    #[test]
    fn redump_audio_ending_import_trims_every_audio_pause() {
        let source = TestDir::new();
        let card = TestDir::new();
        let mut tracks = redump_test_basic_tracks();
        tracks.push((45008, 0, redump_test_audio(7, 0x44)));
        tracks.push((45165, 0, redump_test_audio(9, 0x55)));
        let image = redump_test_write(&source.0, &tracks);
        redump_test_import(&card.0, image);

        let mut normalized = tracks.clone();
        for index in [1, 3, 4] {
            normalized[index].0 += 150;
            normalized[index].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        }
        redump_test_assert_tracks(&card.0.join("02"), &normalized, true);
        redump_test_assert_tracks(&source.0, &tracks, false);
    }

    fn redump_test_split_tracks() -> Vec<RedumpTestTrack> {
        let mut tracks = redump_test_basic_tracks();
        tracks.push((45008, 0, redump_test_audio(7, 0x44)));
        let lba = 45165;
        // A nonzero CDDA tail in the first 75 sectors belongs to the prior
        // audio track. The subsequent 150 raw Mode 1 sectors are a data pause.
        let mut final_data = vec![0x55; 75 * REDUMP_TEST_SECTOR_SIZE];
        final_data.extend(redump_test_data(lba + 75, 150, 0));
        final_data.extend(redump_test_data(lba + 225, 4, 0x66));
        tracks.push((lba, 4, final_data));
        tracks
    }

    #[test]
    fn redump_split_data_preserves_audio_tail_and_reimports_unchanged() {
        let source = TestDir::new();
        let card = TestDir::new();
        let reimported = TestDir::new();
        let tracks = redump_test_split_tracks();
        let image = redump_test_write(&source.0, &tracks);
        redump_test_import(&card.0, image);

        let mut normalized = tracks.clone();
        for index in [1, 3] {
            normalized[index].0 += 150;
            normalized[index].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        }
        normalized[3]
            .2
            .extend_from_slice(&tracks[4].2[..75 * REDUMP_TEST_SECTOR_SIZE]);
        normalized[4].0 += 225;
        normalized[4].2.drain(..225 * REDUMP_TEST_SECTOR_SIZE);
        let installed = card.0.join("02");
        redump_test_assert_tracks(&installed, &normalized, true);
        redump_test_assert_tracks(&source.0, &tracks, false);

        redump_test_import(&reimported.0, installed.join("disc.gdi"));
        redump_test_assert_tracks(&reimported.0.join("02"), &normalized, true);
        redump_test_assert_tracks(&installed, &normalized, true);
    }

    #[test]
    fn redump_invalid_or_nonzero_pause_keeps_card_and_source_unchanged() {
        for (track_index, offset) in [(1, 0), (4, 75 * REDUMP_TEST_SECTOR_SIZE + 16), (0, 15)] {
            let source = TestDir::new();
            let card = TestDir::new();
            cdi(&card.0, 1, "Original menu");
            let mut tracks = redump_test_split_tracks();
            tracks[track_index].2[offset] ^= 0x80;
            let image = redump_test_write(&source.0, &tracks);
            let mut draft = Card::scan(&card.0).unwrap();
            let result = draft
                .import(&[image])
                .and_then(|()| draft.save_with(Path::new("unused"), fake_menu).map(|_| ()));
            assert!(
                result.is_err(),
                "invalid pause or Mode 1 header for track {}",
                track_index + 1
            );
            assert_eq!(
                fs::read_to_string(card.0.join("01/disc.cdi")).unwrap(),
                "Original menu"
            );
            assert!(!card.0.join("02").exists());
            assert!(!card.0.join(CATALOG_NAME).exists());
            redump_test_assert_tracks(&source.0, &tracks, false);
        }
    }

    #[test]
    fn redump_pause_is_checked_again_before_saving() {
        let source = TestDir::new();
        let card = TestDir::new();
        cdi(&card.0, 1, "Original menu");
        let mut tracks = redump_test_basic_tracks();
        let image = redump_test_write(&source.0, &tracks);
        let mut draft = Card::scan(&card.0).unwrap();
        draft.import(&[image]).unwrap();

        tracks[1].2[0] = 1;
        fs::write(source.0.join("source02.bin"), &tracks[1].2).unwrap();
        let err = draft.save_with(Path::new("unused"), fake_menu).unwrap_err();
        assert!(err.contains("audio pause"));
        assert_eq!(
            fs::read_to_string(card.0.join("01/disc.cdi")).unwrap(),
            "Original menu"
        );
        assert!(!card.0.join("02").exists());
        redump_test_assert_tracks(&source.0, &tracks, false);
    }

    #[test]
    fn gdi_import_preserves_shared_tracks_and_offsets() {
        let source = TestDir::new();
        let card = TestDir::new();
        let data = vec![0x55; 3 * 2352];
        fs::write(source.0.join("shared.bin"), &data).unwrap();
        let image = source.0.join("shared.gdi");
        write_text(&image, "3\n1 0 4 2352 shared.bin 0\n2 1 0 2352 shared.bin 2352\n3 45000 4 2352 shared.bin 4704\n").unwrap();
        let mut draft = Card::scan(&card.0).unwrap();
        draft.import(&[image]).unwrap();
        draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(fs::read_to_string(card.0.join("02/disc.gdi")).unwrap(), "3\n1 0 4 2352 track01.bin 0\n2 1 0 2352 track01.bin 2352\n3 45000 4 2352 track01.bin 4704\n");
        assert_eq!(fs::read(card.0.join("02/track01.bin")).unwrap(), data);
    }

    #[test]
    fn save_converts_existing_redump_games_and_preserves_metadata() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        cdi(&root.0, 2, "Another game");
        let folder = root.0.join("04");
        mkdir(&folder).unwrap();
        let tracks = redump_test_split_tracks();
        let descriptor = redump_test_write(&folder, &tracks);
        fs::rename(descriptor, folder.join("disc.gdi")).unwrap();
        write_text(&folder.join("name.txt"), "My custom title").unwrap();
        fs::write(folder.join("folder.txt"), []).unwrap();
        fs::write(folder.join("._source02.bin"), "old track metadata").unwrap();
        fs::write(folder.join("._name.txt"), "name metadata").unwrap();
        mkdir(&folder.join("artwork")).unwrap();
        fs::write(folder.join("artwork/cover.png"), [1, 2, 3]).unwrap();

        let mut draft = Card::scan(&root.0).unwrap();
        draft.games[1].favorite = true;
        draft.games[1].collections = vec!["Arcade".into()];
        draft.games.swap(0, 1);
        let updated = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(updated.last_converted, 1);
        assert_eq!(updated.games[0].slot, 2);
        assert_eq!(updated.games[0].title, "My custom title");
        assert!(updated.games[0].favorite);
        assert_eq!(updated.games[0].collections, ["Arcade"]);
        let folder = root.0.join("02");
        let mut normalized = tracks.clone();
        for index in [1, 3] {
            normalized[index].0 += 150;
            normalized[index].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        }
        normalized[3]
            .2
            .extend_from_slice(&tracks[4].2[..75 * REDUMP_TEST_SECTOR_SIZE]);
        normalized[4].0 += 225;
        normalized[4].2.drain(..225 * REDUMP_TEST_SECTOR_SIZE);
        redump_test_assert_tracks(&folder, &normalized, true);
        assert_eq!(
            fs::read_to_string(folder.join("name.txt")).unwrap(),
            "My custom title"
        );
        assert_eq!(fs::metadata(folder.join("folder.txt")).unwrap().len(), 0);
        assert_eq!(
            fs::read(folder.join("artwork/cover.png")).unwrap(),
            [1, 2, 3]
        );
        assert_eq!(
            fs::read_to_string(folder.join("._name.txt")).unwrap(),
            "name metadata"
        );
        assert!(!folder.join("._source02.bin").exists());
        assert!(!root.0.join(".dream-pilot-convert-04").exists());
        assert_eq!(
            fs::read_to_string(root.0.join("03/disc.cdi")).unwrap(),
            "Another game"
        );

        let saved_again = updated.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved_again.last_converted, 0);
        redump_test_assert_tracks(&folder, &normalized, true);
    }

    #[test]
    fn existing_redump_failure_keeps_original_game() {
        let root = TestDir::new();
        cdi(&root.0, 1, "Old menu");
        let folder = root.0.join("02");
        mkdir(&folder).unwrap();
        let tracks = redump_test_basic_tracks();
        let descriptor = redump_test_write(&folder, &tracks);
        fs::rename(descriptor, folder.join("disc.gdi")).unwrap();
        // A non-disc file has the same name as a converted track. The save
        // must fail before replacing the existing directory.
        write_text(&folder.join("track01.bin"), "unrelated data").unwrap();
        let draft = Card::scan(&root.0).unwrap();
        assert!(draft.save_with(Path::new("unused"), fake_menu).is_err());
        assert_eq!(
            fs::read_to_string(root.0.join("01/disc.cdi")).unwrap(),
            "Old menu"
        );
        assert_eq!(
            fs::read_to_string(folder.join("disc.gdi")).unwrap(),
            redump_test_descriptor(&tracks, false)
        );
        assert_eq!(fs::read(folder.join("source02.bin")).unwrap(), tracks[1].2);
        assert_eq!(
            fs::read_to_string(folder.join("track01.bin")).unwrap(),
            "unrelated data"
        );
        assert!(!root.0.join(".dream-pilot-convert-02").exists());
    }

    #[test]
    fn existing_redump_batch_checks_all_retained_games_and_skips_removed_ones() {
        let root = TestDir::new();
        let tracks = redump_test_basic_tracks();
        for slot in [2, 3, 4] {
            let folder = root.0.join(format!("{slot:02}"));
            mkdir(&folder).unwrap();
            fs::rename(redump_test_write(&folder, &tracks), folder.join("disc.gdi")).unwrap();
        }
        let mut invalid = tracks[1].2.clone();
        invalid[0] = 1;
        fs::write(root.0.join("04/source02.bin"), &invalid).unwrap();
        let mut draft = Card::scan(&root.0).unwrap();
        assert!(draft.save_with(Path::new("unused"), fake_menu).is_err());
        for slot in ["02", "03"] {
            assert_eq!(
                fs::read(root.0.join(slot).join("source02.bin")).unwrap(),
                tracks[1].2
            );
        }

        draft.games.pop();
        let saved = draft.save_with(Path::new("unused"), fake_menu).unwrap();
        assert_eq!(saved.last_converted, 2);
        let mut normalized = tracks.clone();
        normalized[1].0 += 150;
        normalized[1].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        for slot in ["02", "03"] {
            redump_test_assert_tracks(&root.0.join(slot), &normalized, true);
        }
        let removed = saved.last_backup.unwrap().join("previous/04");
        assert_eq!(fs::read(removed.join("source02.bin")).unwrap(), invalid);
        assert!(!root.0.join("04").exists());
    }

    #[test]
    fn interrupted_existing_conversion_restores_original_before_commit() {
        let root = TestDir::new();
        let folder = root.0.join("02");
        mkdir(&folder).unwrap();
        let tracks = redump_test_basic_tracks();
        let image = folder.join("disc.gdi");
        fs::rename(redump_test_write(&folder, &tracks), &image).unwrap();
        let stage = root.0.join(".dream-pilot-convert-02");
        mkdir(&stage).unwrap();
        write_text(&stage.join("slot.txt"), "02\n").unwrap();
        let prepared = stage.join("prepared");
        mkdir(&prepared).unwrap();
        write_gdi(&parse_gdi(&image).unwrap(), &prepared, true).unwrap();
        fs::rename(&folder, stage.join("original")).unwrap();
        fs::rename(&prepared, &folder).unwrap();

        Card::scan(&root.0).unwrap();
        assert!(!stage.exists());
        assert_eq!(
            fs::read_to_string(&image).unwrap(),
            redump_test_descriptor(&tracks, false)
        );
        assert_eq!(fs::read(folder.join("source02.bin")).unwrap(), tracks[1].2);
    }

    #[test]
    fn interrupted_existing_conversion_keeps_committed_replacement() {
        let root = TestDir::new();
        let folder = root.0.join("02");
        mkdir(&folder).unwrap();
        let tracks = redump_test_basic_tracks();
        let image = folder.join("disc.gdi");
        fs::rename(redump_test_write(&folder, &tracks), &image).unwrap();
        let stage = root.0.join(".dream-pilot-convert-02");
        mkdir(&stage).unwrap();
        write_text(&stage.join("slot.txt"), "02\n").unwrap();
        let prepared = stage.join("prepared");
        mkdir(&prepared).unwrap();
        write_gdi(&parse_gdi(&image).unwrap(), &prepared, true).unwrap();
        fs::rename(&folder, stage.join("original")).unwrap();
        fs::rename(&prepared, &folder).unwrap();
        write_text(&stage.join("committed.txt"), "complete\n").unwrap();
        Card::scan(&root.0).unwrap();
        assert!(!stage.exists());
        let mut normalized = tracks.clone();
        normalized[1].0 += 150;
        normalized[1].2.drain(..150 * REDUMP_TEST_SECTOR_SIZE);
        redump_test_assert_tracks(&folder, &normalized, true);
    }
}
