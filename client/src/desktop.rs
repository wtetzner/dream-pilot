use crate::connection::Endpoint;
use crate::{
    connection, default_upload_name, files, games, query_slots, read_upload, send_file,
    validate_name, Slot,
};
use std::path::{Path, PathBuf};

pub(super) use crate::files::DesktopFile;
pub(super) use crate::games::Game as DesktopGame;

pub(super) fn discover(port: u16) -> Result<Vec<Endpoint>, String> {
    connection::discover(port)
}

pub(super) fn slots(endpoint: &Endpoint) -> Result<Vec<Slot>, String> {
    query_slots(
        &mut endpoint.clone(),
        "Boot the current DreamPilot receiver.",
    )
}

pub(super) fn list_files(endpoint: &Endpoint, slot: Slot) -> Result<Vec<DesktopFile>, String> {
    files::list_entries(endpoint.clone().connect()?, slot)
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

pub(super) fn launch(endpoint: &Endpoint, slot: u16) -> Result<String, String> {
    games::launch(&mut endpoint.clone(), slot)
}
