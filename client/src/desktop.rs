use crate::connection::{DiscoveredConsole, Endpoint};
use crate::{
    connection, default_upload_name, files, games, read_upload, send_file, validate_name, Slot,
};
use std::path::{Path, PathBuf};

pub(super) use crate::games::Game as DesktopGame;

pub(super) fn discover(port: u16) -> Result<Vec<DiscoveredConsole>, String> {
    connection::discover_detailed(port)
}

pub(super) fn push(
    endpoint: &Endpoint,
    slot: Slot,
    path: &Path,
    data: bool,
    replace: bool,
    name: Option<&str>,
) -> Result<String, String> {
    let name = match name {
        Some(name) => {
            validate_name(name)?;
            name.to_owned()
        }
        None => default_upload_name(path),
    };
    let bytes = read_upload(path, data)?;
    send_file(
        endpoint.clone().connect()?,
        slot,
        &name,
        replace,
        data,
        &bytes,
    )
}

pub(super) fn pull(
    endpoint: &Endpoint,
    slot: Slot,
    name: Option<[u8; 12]>,
    path: &Path,
) -> Result<PathBuf, String> {
    files::read(endpoint.clone().connect()?, slot, name, Some(path))
}

pub(super) fn games(endpoint: &Endpoint) -> Result<Vec<DesktopGame>, String> {
    games::list_detailed(&mut endpoint.clone())
}

pub(super) fn game_cover(
    endpoint: &Endpoint,
    game_index: usize,
) -> Result<crate::vmu_ops::PixelImage, String> {
    games::fetch_cover(&mut endpoint.clone(), game_index)
}

pub(super) fn launch_with_options(
    endpoint: &Endpoint,
    slot: u16,
    vga_override: Option<bool>,
    fast_boot_override: Option<bool>,
) -> Result<String, String> {
    games::launch_with_options(&mut endpoint.clone(), slot, vga_override, fast_boot_override)
}
