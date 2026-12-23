use crate::{
    card::Card,
    connection::Endpoint,
    desktop::{self, DesktopFile, DesktopGame},
    timezone, Slot, DEFAULT_PORT,
};
use iced::{
    alignment, border, color,
    widget::{
        button, checkbox, column, container, pick_list, row, scrollable, text, text_input, Button,
        Column,
    },
    Color, Element, Font, Length, Task, Theme,
};
use std::{fmt, path::PathBuf};

mod app_icon;

pub(super) fn run() -> Result<(), String> {
    #[cfg(target_os = "macos")]
    if let Some(bundle) = app_icon::companion_bundle() {
        return app_icon::launch_bundle(&bundle);
    }
    iced::application(App::new, App::update, App::view)
        .title("DreamPilot")
        .window(app_icon::window_settings())
        .subscription(|_: &App| {
            let close = iced::window::close_requests().map(Message::CloseRequested);
            #[cfg(target_os = "windows")]
            let close = iced::Subscription::batch([
                close,
                iced::window::open_events().map(Message::WindowOpened),
            ]);
            close
        })
        // With no explicit theme, Iced follows the OS appearance, including
        // changes while the window is open.
        .style(|_, theme| {
            let colors = Appearance::for_theme(theme);
            iced::theme::Style {
                background_color: colors.background,
                text_color: colors.text,
            }
        })
        .run()
        .map_err(|error| error.to_string())
}

/// Colors for the custom panels and text. Standard widgets use Iced's
/// system-selected theme, so focus, disabled and hover states adapt too.
struct Appearance {
    background: Color,
    text: Color,
    muted: Color,
    brand: Color,
    sidebar: Color,
    panel: Color,
    panel_border: Color,
    status_background: Color,
    status_text: Color,
    warning: Color,
    error: Color,
}

impl Appearance {
    fn for_theme(theme: &Theme) -> Self {
        if theme.extended_palette().is_dark {
            Self {
                background: color!(0x161b24),
                text: color!(0xe9edf5),
                muted: color!(0xa8b4c7),
                brand: color!(0xb8cfef),
                sidebar: color!(0x1b2230),
                panel: color!(0x202734),
                panel_border: color!(0x3b4659),
                status_background: color!(0x252d3a),
                status_text: color!(0xb7c6dd),
                warning: color!(0xf2c278),
                error: color!(0xff9b9b),
            }
        } else {
            Self {
                background: color!(0xf3f5f8),
                text: color!(0x202b3b),
                muted: color!(0x59657b),
                brand: color!(0x24395f),
                sidebar: color!(0xe5eaf1),
                panel: color!(0xffffff),
                panel_border: color!(0xdbe1ea),
                status_background: color!(0xe7ebf3),
                status_text: color!(0x435372),
                warning: color!(0x92551e),
                error: color!(0xb13c43),
            }
        }
    }
}

fn muted_text(theme: &Theme) -> text::Style {
    text::Style {
        color: Some(Appearance::for_theme(theme).muted),
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Page {
    Vmu,
    Games,
    TimeZone,
    Card,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Connection {
    Automatic,
    Network,
    Serial,
}

impl fmt::Display for Connection {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Automatic => f.write_str("Discover"),
            Self::Network => f.write_str("Network"),
            Self::Serial => f.write_str("USB serial"),
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
enum GameFilter {
    #[default]
    All,
    Favorites,
    Collection(String),
}

impl fmt::Display for GameFilter {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::All => f.write_str("All games"),
            Self::Favorites => f.write_str("Favorites"),
            Self::Collection(name) => f.write_str(name),
        }
    }
}

impl GameFilter {
    fn matches(&self, favorite: bool, collections: &[String]) -> bool {
        match self {
            Self::All => true,
            Self::Favorites => favorite,
            Self::Collection(name) => collections.contains(name),
        }
    }
}

fn filters<'a>(collections: impl Iterator<Item = &'a String>) -> Vec<GameFilter> {
    let mut names = collections.cloned().collect::<Vec<_>>();
    names.sort_by_key(|name| name.to_lowercase());
    names.dedup();
    let mut options = vec![GameFilter::All, GameFilter::Favorites];
    options.extend(names.into_iter().map(GameFilter::Collection));
    options
}

#[derive(Clone, Debug)]
struct Upload {
    path: PathBuf,
    slot: Option<Slot>,
}

#[derive(Clone, Debug)]
enum Confirmation {
    Remove(usize),
    Save,
    OpenCard,
    Close(iced::window::Id),
    Launch(u16),
}

#[derive(Clone, Debug)]
enum Outcome {
    Found(Vec<Endpoint>),
    Slots(Vec<Slot>),
    Files(Vec<DesktopFile>),
    Games(Vec<DesktopGame>),
    TimeZone {
        name: String,
        applied: bool,
        checkpoint: Option<bool>,
    },
    Checkpoint(bool),
    Uploaded {
        message: String,
        remaining: Vec<Upload>,
        files: Option<Vec<DesktopFile>>,
    },
    Downloaded(String),
    Launched(String),
    OpenedCard(Card),
    Imported(Card),
    SavedCard(Card),
}

#[derive(Clone, Debug)]
enum Message {
    CloseRequested(iced::window::Id),
    #[cfg(target_os = "windows")]
    WindowOpened(iced::window::Id),
    Navigate(Page),
    ConnectionMode(Connection),
    Host(String),
    Port(String),
    Serial(String),
    Discover,
    Receiver(Endpoint),
    Connect,
    RefreshSlots,
    Slot(Slot),
    RefreshFiles,
    MarkFile(usize, bool),
    MarkBatchSlot(Slot, bool),
    BrowseUploads,
    UploadsChosen(Vec<PathBuf>),
    UploadSlot(usize, Slot),
    RemoveUpload(usize),
    UploadData(bool),
    UploadReplace(bool),
    UploadName(String),
    Upload,
    DownloadFiles,
    DownloadInstalled,
    DownloadChosen(Option<PathBuf>, bool, bool),
    RefreshGames,
    RemoteSearch(String),
    RemoteFilter(GameFilter),
    RemoteSlot(String),
    RequestLaunch,
    RefreshTimeZone,
    TimeZoneSearch(String),
    ChooseTimeZone(String),
    ApplyTimeZone,
    TimeZoneOffset(String),
    ApplyTimeZoneOffset,
    SetCheckpoint(bool),
    BrowseCard,
    CardChosen(Option<PathBuf>),
    ImportGames,
    ImagesChosen(Vec<PathBuf>),
    SelectCardGame(usize),
    CardSearch(String),
    CardFilter(GameFilter),
    SortGames,
    ChangeTitle(String),
    ChangeFavorite(bool),
    ChangeCollections(String),
    MoveGame(isize),
    RequestRemove,
    BrowseTemplate,
    TemplateChosen(Option<PathBuf>),
    RequestSave,
    Accept,
    Cancel,
    Complete(Result<Outcome, String>),
}

struct App {
    page: Page,
    mode: Connection,
    host: String,
    port: String,
    serial_device: String,
    receivers: Vec<Endpoint>,
    discovered: Option<Endpoint>,
    endpoint: Option<Endpoint>,
    slots: Vec<Slot>,
    slot: Option<Slot>,
    files: Vec<DesktopFile>,
    selected_files: Vec<usize>,
    batch_slots: Vec<Slot>,
    uploads: Vec<Upload>,
    upload_data: bool,
    upload_replace: bool,
    upload_name: String,
    remote_games: Vec<DesktopGame>,
    remote_search: String,
    remote_filter: GameFilter,
    remote_slot: String,
    receiver_timezone: Option<String>,
    receiver_checkpoint: Option<bool>,
    timezone_choice: Option<String>,
    timezone_search: String,
    timezone_offset: String,
    card: Option<Card>,
    card_game: Option<usize>,
    card_search: String,
    card_filter: GameFilter,
    dirty: bool,
    collections_input: String,
    template: Option<PathBuf>,
    confirm: Option<Confirmation>,
    busy: Option<&'static str>,
    status: String,
    failed: bool,
}

impl App {
    fn new() -> Self {
        #[cfg(target_os = "macos")]
        app_icon::set_dock_icon();
        Self {
            page: Page::Vmu,
            mode: Connection::Automatic,
            host: String::new(),
            port: DEFAULT_PORT.to_string(),
            serial_device: String::new(),
            receivers: Vec::new(),
            discovered: None,
            endpoint: None,
            slots: Vec::new(),
            slot: None,
            files: Vec::new(),
            selected_files: Vec::new(),
            batch_slots: Vec::new(),
            uploads: Vec::new(),
            upload_data: false,
            upload_replace: true,
            upload_name: String::new(),
            remote_games: Vec::new(),
            remote_search: String::new(),
            remote_filter: GameFilter::All,
            remote_slot: String::new(),
            receiver_timezone: None,
            receiver_checkpoint: None,
            timezone_choice: None,
            timezone_search: String::new(),
            timezone_offset: String::new(),
            card: None,
            card_game: None,
            card_search: String::new(),
            card_filter: GameFilter::All,
            dirty: false,
            collections_input: String::new(),
            template: crate::menu_image::default_template(),
            confirm: None,
            busy: None,
            status: "Start the receiver on your Dreamcast, then discover or connect.".into(),
            failed: false,
        }
    }

    fn status(&mut self, value: impl Into<String>, failed: bool) {
        self.status = value.into();
        self.failed = failed;
    }

    fn work(
        &mut self,
        status: &'static str,
        work: impl FnOnce() -> Result<Outcome, String> + Send + 'static,
    ) -> Task<Message> {
        self.busy = Some(status);
        self.status(status, false);
        // File operations and the existing synchronous network protocol use
        // worker threads so a slow modem or SD card cannot block rendering.
        let (sender, receiver) = iced::futures::channel::oneshot::channel();
        std::thread::spawn(move || {
            let _ = sender.send(work());
        });
        Task::perform(
            async move {
                receiver
                    .await
                    .unwrap_or_else(|_| Err("Background operation stopped.".into()))
            },
            Message::Complete,
        )
    }

    fn selected_endpoint(&self) -> Result<Endpoint, String> {
        let parse_port = || {
            self.port
                .parse::<u16>()
                .ok()
                .filter(|&port| port > 0)
                .ok_or_else(|| "Enter a port from 1 through 65535.".to_owned())
        };
        match self.mode {
            Connection::Automatic => self
                .discovered
                .clone()
                .ok_or_else(|| "Select a discovered Dreamcast.".into()),
            Connection::Network if self.host.trim().is_empty() => {
                Err("Enter the Dreamcast's hostname or IP address.".into())
            }
            Connection::Network => Ok(Endpoint::Host(self.host.trim().into(), parse_port()?)),
            Connection::Serial if self.serial_device.trim().is_empty() => {
                Err("Enter the serial device path or COM port.".into())
            }
            Connection::Serial => Ok(Endpoint::Serial {
                path: self.serial_device.trim().into(),
                id: None,
            }),
        }
    }

    fn connect(&mut self, endpoint: Endpoint) -> Task<Message> {
        self.endpoint = Some(endpoint.clone());
        self.slots.clear();
        self.slot = None;
        self.files.clear();
        self.selected_files.clear();
        self.batch_slots.clear();
        self.remote_games.clear();
        self.receiver_timezone = None;
        self.receiver_checkpoint = None;
        self.timezone_choice = None;
        self.timezone_offset.clear();
        for upload in &mut self.uploads {
            upload.slot = None;
        }
        match self.page {
            Page::Games => self.refresh_games(),
            Page::TimeZone => self.refresh_timezone(),
            _ => self.refresh_slots(),
        }
    }

    fn refresh_timezone(&mut self) -> Task<Message> {
        if let Some(mut endpoint) = self.endpoint.clone() {
            self.work("Reading the Dreamcast clock settings…", move || {
                let name = timezone::receiver_zone(&mut endpoint, None)?;
                let checkpoint = timezone::receiver_checkpoint(&mut endpoint, None).ok();
                Ok(Outcome::TimeZone {
                    name,
                    applied: false,
                    checkpoint,
                })
            })
        } else {
            Task::none()
        }
    }

    fn apply_timezone(&mut self, name: String) -> Task<Message> {
        if let Some(mut endpoint) = self.endpoint.clone() {
            self.work("Setting the Dreamcast time zone…", move || {
                let name = timezone::receiver_zone(&mut endpoint, Some(&name))?;
                let checkpoint = timezone::receiver_checkpoint(&mut endpoint, None).ok();
                Ok(Outcome::TimeZone {
                    name,
                    applied: true,
                    checkpoint,
                })
            })
        } else {
            Task::none()
        }
    }

    fn set_checkpoint(&mut self, enabled: bool) -> Task<Message> {
        if let Some(mut endpoint) = self.endpoint.clone() {
            self.receiver_checkpoint = None;
            self.work("Setting BIOS clock checkpoint updates…", move || {
                timezone::receiver_checkpoint(&mut endpoint, Some(enabled)).map(Outcome::Checkpoint)
            })
        } else {
            Task::none()
        }
    }

    fn refresh_slots(&mut self) -> Task<Message> {
        if let Some(endpoint) = self.endpoint.clone() {
            self.work("Checking connected VMUs…", move || {
                desktop::slots(&endpoint).map(Outcome::Slots)
            })
        } else {
            Task::none()
        }
    }

    fn refresh_files(&mut self) -> Task<Message> {
        self.files.clear();
        self.selected_files.clear();
        if let (Some(endpoint), Some(slot)) = (self.endpoint.clone(), self.slot) {
            self.work("Reading VMU directory…", move || {
                desktop::list_files(&endpoint, slot).map(Outcome::Files)
            })
        } else {
            Task::none()
        }
    }

    fn refresh_games(&mut self) -> Task<Message> {
        self.remote_games.clear();
        if let Some(endpoint) = self.endpoint.clone() {
            self.work("Reading the Dreamcast game catalog…", move || {
                desktop::games(&endpoint).map(Outcome::Games)
            })
        } else {
            Task::none()
        }
    }

    fn select_card_game(&mut self, index: Option<usize>) {
        self.card_game = index;
        self.collections_input = index
            .and_then(|index| self.card.as_ref()?.games.get(index))
            .map_or_else(String::new, |game| game.collections.join(", "));
    }

    fn update(&mut self, message: Message) -> Task<Message> {
        if let Message::CloseRequested(id) = message {
            if self.busy.is_some() {
                self.status(
                    "Wait for the current operation to finish before closing.",
                    true,
                );
                return Task::none();
            }
            if self.dirty {
                self.confirm = Some(Confirmation::Close(id));
                return Task::none();
            }
            return iced::window::close(id);
        }
        // Disable editing during a transfer or while a disk operation is
        // working from a snapshot of the draft library.
        if self.busy.is_some()
            && !matches!(
                message,
                Message::Complete(_)
                    | Message::UploadsChosen(_)
                    | Message::DownloadChosen(_, _, _)
                    | Message::CardChosen(_)
                    | Message::ImagesChosen(_)
                    | Message::TemplateChosen(_)
            )
        {
            return Task::none();
        }
        if self.confirm.is_some() && !matches!(message, Message::Accept | Message::Cancel) {
            return Task::none();
        }
        match message {
            Message::CloseRequested(_) => unreachable!(),
            #[cfg(target_os = "windows")]
            Message::WindowOpened(id) => return app_icon::set_taskbar_icon(id).discard(),
            Message::Navigate(page) => {
                self.page = page;
                self.confirm = None;
                if self.endpoint.is_some() {
                    match page {
                        Page::Vmu if self.slots.is_empty() => return self.refresh_slots(),
                        Page::Games if self.remote_games.is_empty() => return self.refresh_games(),
                        Page::TimeZone => return self.refresh_timezone(),
                        _ => {}
                    }
                }
            }
            Message::ConnectionMode(mode) => self.mode = mode,
            Message::Host(host) => self.host = host,
            Message::Port(port) => self.port = port,
            Message::Serial(path) => self.serial_device = path,
            Message::Discover => {
                let port = match self.port.parse::<u16>().ok().filter(|&port| port > 0) {
                    Some(port) => port,
                    None => {
                        self.status("Enter a valid network port.", true);
                        return Task::none();
                    }
                };
                return self.work("Searching network and USB serial…", move || {
                    desktop::discover(port).map(Outcome::Found)
                });
            }
            Message::Receiver(endpoint) => {
                self.discovered = Some(endpoint);
            }
            Message::Connect => match self.selected_endpoint() {
                Ok(endpoint) => return self.connect(endpoint),
                Err(error) => self.status(error, true),
            },
            Message::RefreshTimeZone => return self.refresh_timezone(),
            Message::TimeZoneSearch(search) => self.timezone_search = search,
            Message::ChooseTimeZone(zone) => self.timezone_choice = Some(zone),
            Message::ApplyTimeZone => {
                if let Some(name) = self.timezone_choice.clone() {
                    return self.apply_timezone(name);
                }
            }
            Message::TimeZoneOffset(value) => self.timezone_offset = value,
            Message::ApplyTimeZoneOffset => match timezone::parse_offset(&self.timezone_offset) {
                Ok(name) => return self.apply_timezone(name),
                Err(error) => self.status(error, true),
            },
            Message::SetCheckpoint(enabled) => return self.set_checkpoint(enabled),
            Message::RefreshSlots => return self.refresh_slots(),
            Message::Slot(slot) => {
                self.slot = Some(slot);
                return self.refresh_files();
            }
            Message::RefreshFiles => return self.refresh_files(),
            Message::MarkFile(index, selected) => {
                if selected {
                    if !self.selected_files.contains(&index) {
                        self.selected_files.push(index);
                    }
                } else {
                    self.selected_files.retain(|&value| value != index);
                }
            }
            Message::MarkBatchSlot(slot, selected) => {
                if selected {
                    if !self.batch_slots.contains(&slot) {
                        self.batch_slots.push(slot);
                    }
                } else {
                    self.batch_slots.retain(|&value| value != slot);
                }
            }
            Message::BrowseUploads => {
                self.busy = Some("Selecting VMS files…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose VMS files")
                            .add_filter("VMU files", &["vms"])
                            .pick_files()
                            .await
                            .unwrap_or_default()
                            .into_iter()
                            .map(|file| file.path().to_owned())
                            .collect()
                    },
                    Message::UploadsChosen,
                );
            }
            Message::UploadsChosen(paths) => {
                self.busy = None;
                for path in paths {
                    let slot =
                        self.slots.iter().copied().find(|&slot| {
                            !self.uploads.iter().any(|upload| upload.slot == Some(slot))
                        });
                    self.uploads.push(Upload { path, slot });
                }
            }
            Message::UploadSlot(index, slot) => {
                if let Some(upload) = self.uploads.get_mut(index) {
                    upload.slot = Some(slot);
                }
            }
            Message::RemoveUpload(index) => {
                self.uploads.remove(index);
            }
            Message::UploadData(data) => self.upload_data = data,
            Message::UploadReplace(replace) => self.upload_replace = replace,
            Message::UploadName(name) => self.upload_name = name,
            Message::Upload => {
                let Some(endpoint) = self.endpoint.clone() else {
                    return Task::none();
                };
                if self.uploads.iter().any(|upload| upload.slot.is_none()) {
                    self.status("Assign every upload to an available VMU slot.", true);
                    return Task::none();
                }
                if self.uploads.iter().enumerate().any(|(index, upload)| {
                    self.uploads[..index]
                        .iter()
                        .any(|other| other.slot == upload.slot)
                }) {
                    self.status("Assign each queued upload to a different VMU slot.", true);
                    return Task::none();
                }
                let uploads = self.uploads.clone();
                let displayed_slot = self.slot;
                let data = self.upload_data;
                let replace = self.upload_replace;
                let name = if uploads.len() == 1 && !self.upload_name.is_empty() {
                    Some(self.upload_name.clone())
                } else {
                    None
                };
                return self.work("Uploading VMU files…", move || {
                    let mut results = Vec::new();
                    let mut remaining = Vec::new();
                    for upload in uploads {
                        let slot = upload.slot.unwrap();
                        match desktop::push(
                            &endpoint,
                            slot,
                            &upload.path,
                            data,
                            replace,
                            name.as_deref(),
                        ) {
                            Ok(message) => results.push(format!("{slot}: {message}")),
                            Err(error) => {
                                results.push(format!("{slot}: {error}"));
                                remaining.push(upload);
                            }
                        }
                    }
                    let files =
                        displayed_slot.and_then(|slot| desktop::list_files(&endpoint, slot).ok());
                    Ok(Outcome::Uploaded {
                        message: results.join(" · "),
                        remaining,
                        files,
                    })
                });
            }
            Message::DownloadFiles | Message::DownloadInstalled => {
                let installed = matches!(message, Message::DownloadInstalled);
                let default_name = if installed && self.batch_slots.len() == 1 {
                    Some(format!("game-{}.vms", self.batch_slots[0]))
                } else if !installed && self.selected_files.len() == 1 {
                    self.files
                        .get(self.selected_files[0])
                        .map(|file| safe_filename(file).to_string_lossy().into_owned())
                } else {
                    None
                };
                let single = default_name.is_some();
                self.busy = Some("Choosing download destination…");
                return Task::perform(
                    async move {
                        let dialog = rfd::AsyncFileDialog::new();
                        let path = match default_name {
                            Some(name) => {
                                dialog
                                    .set_title("Save VMU file")
                                    .add_filter("VMU file", &["vms"])
                                    .set_file_name(name)
                                    .save_file()
                                    .await
                            }
                            None => {
                                dialog
                                    .set_title("Save VMU files into this folder")
                                    .pick_folder()
                                    .await
                            }
                        };
                        path.map(|path| path.path().to_owned())
                    },
                    move |path| Message::DownloadChosen(path, installed, single),
                );
            }
            Message::DownloadChosen(folder, installed, single) => {
                self.busy = None;
                let (Some(folder), Some(endpoint)) = (folder, self.endpoint.clone()) else {
                    return Task::none();
                };
                let downloads: Vec<(Slot, Option<[u8; 12]>, PathBuf)> = if installed {
                    self.batch_slots
                        .iter()
                        .map(|&slot| {
                            (
                                slot,
                                None,
                                if single {
                                    folder.clone()
                                } else {
                                    folder.join(format!("game-{slot}.vms"))
                                },
                            )
                        })
                        .collect()
                } else {
                    let Some(slot) = self.slot else {
                        return Task::none();
                    };
                    self.selected_files
                        .iter()
                        .filter_map(|&index| {
                            let file = self.files.get(index)?;
                            Some((
                                slot,
                                Some(file.name),
                                if single {
                                    folder.clone()
                                } else {
                                    folder.join(safe_filename(file))
                                },
                            ))
                        })
                        .collect()
                };
                return self.work("Downloading VMU files…", move || {
                    let mut results = Vec::new();
                    let mut errors = 0;
                    for (slot, name, path) in downloads {
                        match desktop::pull(&endpoint, slot, name, &path) {
                            Ok(path) => results.push(format!("{slot}: {}", path.display())),
                            Err(error) => {
                                errors += 1;
                                results.push(format!("{slot}: {error}"));
                            }
                        }
                    }
                    let message = results.join(" · ");
                    if errors == 0 {
                        Ok(Outcome::Downloaded(message))
                    } else {
                        Err(message)
                    }
                });
            }
            Message::RefreshGames => return self.refresh_games(),
            Message::RemoteSearch(search) => self.remote_search = search,
            Message::RemoteFilter(filter) => self.remote_filter = filter,
            Message::RemoteSlot(slot) => self.remote_slot = slot,
            Message::RequestLaunch => {
                if let Some(slot) = self
                    .remote_slot
                    .parse::<u16>()
                    .ok()
                    .filter(|slot| (1..=9999).contains(slot))
                {
                    self.confirm = Some(Confirmation::Launch(slot));
                } else {
                    self.status("Choose a game or enter a GDEMU slot (1–9999).", true);
                }
            }
            Message::BrowseCard if self.dirty => self.confirm = Some(Confirmation::OpenCard),
            Message::BrowseCard => return self.browse_card(),
            Message::CardChosen(path) => {
                self.busy = None;
                if let Some(path) = path {
                    return self.work("Scanning GDEMU SD card…", move || {
                        Card::scan(&path).map(Outcome::OpenedCard)
                    });
                }
            }
            Message::ImportGames => {
                self.busy = Some("Selecting disc images…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Add Dreamcast disc images")
                            .add_filter("Dreamcast discs", &["gdi", "cdi"])
                            .pick_files()
                            .await
                            .unwrap_or_default()
                            .into_iter()
                            .map(|file| file.path().to_owned())
                            .collect()
                    },
                    Message::ImagesChosen,
                );
            }
            Message::ImagesChosen(paths) => {
                self.busy = None;
                if let Some(mut card) = self.card.clone().filter(|_| !paths.is_empty()) {
                    return self.work("Reading game images…", move || {
                        card.import(&paths)?;
                        Ok(Outcome::Imported(card))
                    });
                }
            }
            Message::SelectCardGame(index) => self.select_card_game(Some(index)),
            Message::CardSearch(search) => self.card_search = search,
            Message::CardFilter(filter) => self.card_filter = filter,
            Message::SortGames => {
                if let Some(card) = &mut self.card {
                    card.games.sort_by_key(|game| game.title.to_lowercase());
                    self.select_card_game(None);
                    self.dirty = true;
                }
            }
            Message::ChangeTitle(title) => {
                if let Some(game) = self
                    .card
                    .as_mut()
                    .and_then(|card| card.games.get_mut(self.card_game?))
                {
                    game.title = title;
                    self.dirty = true;
                }
            }
            Message::ChangeFavorite(favorite) => {
                if let Some(game) = self
                    .card
                    .as_mut()
                    .and_then(|card| card.games.get_mut(self.card_game?))
                {
                    game.favorite = favorite;
                    self.dirty = true;
                }
            }
            Message::ChangeCollections(collections) => {
                if let Some(game) = self
                    .card
                    .as_mut()
                    .and_then(|card| card.games.get_mut(self.card_game?))
                {
                    game.collections = collections
                        .split(',')
                        .map(str::trim)
                        .filter(|value| !value.is_empty())
                        .map(str::to_owned)
                        .collect();
                    self.collections_input = collections;
                    self.dirty = true;
                }
            }
            Message::MoveGame(direction) => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    if let Some(other) = index
                        .checked_add_signed(direction)
                        .filter(|&other| other < card.games.len())
                    {
                        card.games.swap(index, other);
                        self.card_game = Some(other);
                        self.dirty = true;
                    }
                }
            }
            Message::RequestRemove => {
                if let Some(index) = self.card_game {
                    self.confirm = Some(Confirmation::Remove(index));
                }
            }
            Message::BrowseTemplate => {
                self.busy = Some("Choosing DreamPilot disc image…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose the DreamPilot disc.cdi")
                            .add_filter("Disc image", &["cdi"])
                            .pick_file()
                            .await
                            .map(|file| file.path().to_owned())
                    },
                    Message::TemplateChosen,
                );
            }
            Message::TemplateChosen(path) => {
                self.busy = None;
                if let Some(path) = path {
                    self.template = Some(path);
                }
            }
            Message::RequestSave => self.confirm = Some(Confirmation::Save),
            Message::Accept => match self.confirm.take() {
                Some(Confirmation::Remove(index)) => {
                    if let Some(card) = &mut self.card {
                        card.games.remove(index);
                        let next =
                            (!card.games.is_empty()).then(|| index.min(card.games.len() - 1));
                        self.select_card_game(next);
                        self.dirty = true;
                    }
                }
                Some(Confirmation::Save) => {
                    if let (Some(card), Some(template)) = (self.card.clone(), self.template.clone())
                    {
                        return self.work(
                            "Writing games and boot image to the SD card…",
                            move || card.save(&template).map(Outcome::SavedCard),
                        );
                    }
                }
                Some(Confirmation::OpenCard) => return self.browse_card(),
                Some(Confirmation::Close(id)) => return iced::window::close(id),
                Some(Confirmation::Launch(slot)) => {
                    if let Some(endpoint) = self.endpoint.clone() {
                        return self.work("Preparing the selected Dreamcast game…", move || {
                            desktop::launch(&endpoint, slot).map(Outcome::Launched)
                        });
                    }
                }
                None => {}
            },
            Message::Cancel => self.confirm = None,
            Message::Complete(result) => {
                self.busy = None;
                match result {
                    Err(error) => self.status(error, true),
                    Ok(Outcome::Found(receivers)) => {
                        self.receivers = receivers;
                        self.discovered = self.receivers.first().cloned();
                        if self.receivers.len() == 1 {
                            return self.connect(self.receivers[0].clone());
                        }
                        self.status(
                            if self.receivers.is_empty() {
                                "No receivers found. Check the Dreamcast or enter its address manually."
                            } else {
                                "Select a Dreamcast and connect."
                            },
                            false,
                        );
                    }
                    Ok(Outcome::Slots(slots)) => {
                        self.slots = slots;
                        self.slot = self
                            .slot
                            .filter(|slot| self.slots.contains(slot))
                            .or_else(|| self.slots.first().copied());
                        self.batch_slots.retain(|slot| self.slots.contains(slot));
                        for upload in &mut self.uploads {
                            if upload.slot.is_some_and(|slot| !self.slots.contains(&slot)) {
                                upload.slot = None;
                            }
                        }
                        self.status(
                            format!("{} VMU slot(s) connected.", self.slots.len()),
                            false,
                        );
                        return self.refresh_files();
                    }
                    Ok(Outcome::Files(files)) => {
                        self.files = files;
                        self.status(
                            format!("{} files on {}.", self.files.len(), self.slot.unwrap()),
                            false,
                        );
                    }
                    Ok(Outcome::Games(games)) => {
                        self.remote_games = games;
                        if !filters(self.remote_games.iter().flat_map(|game| &game.collections))
                            .contains(&self.remote_filter)
                        {
                            self.remote_filter = GameFilter::All;
                        }
                        self.status(
                            format!("{} Dreamcast games available.", self.remote_games.len()),
                            false,
                        );
                    }
                    Ok(Outcome::TimeZone {
                        name,
                        applied,
                        checkpoint,
                    }) => {
                        self.receiver_checkpoint = checkpoint;
                        self.timezone_choice = timezone::names()
                            .find(|zone| *zone == name)
                            .map(str::to_owned);
                        self.timezone_offset = timezone::parse_offset(&name).unwrap_or_default();
                        self.status(
                            if applied {
                                format!("Set the Dreamcast time zone to {name}.")
                            } else {
                                format!("Dreamcast time zone: {name}.")
                            },
                            false,
                        );
                        self.receiver_timezone = Some(name);
                    }
                    Ok(Outcome::Checkpoint(enabled)) => {
                        self.receiver_checkpoint = Some(enabled);
                        self.status(
                            if enabled {
                                "BIOS clock checkpoint updates enabled."
                            } else {
                                "BIOS clock checkpoint updates disabled."
                            },
                            false,
                        );
                    }
                    Ok(Outcome::Uploaded {
                        message,
                        remaining,
                        files,
                    }) => {
                        self.uploads = remaining;
                        self.files = files.unwrap_or_default();
                        self.selected_files.clear();
                        self.status(message, !self.uploads.is_empty());
                    }
                    Ok(Outcome::Downloaded(message)) => self.status(message, false),
                    Ok(Outcome::Launched(message)) => self.status(message, false),
                    Ok(Outcome::OpenedCard(card)) | Ok(Outcome::SavedCard(card)) => {
                        let count = card.games.len();
                        let message = if let Some(backup) = &card.last_backup {
                            let conversions = if card.last_converted == 0 {
                                String::new()
                            } else {
                                format!(" Converted {} existing GDI image(s).", card.last_converted)
                            };
                            format!(
                                "Saved {count} games.{conversions} Recovery backup: {}",
                                backup.display()
                            )
                        } else {
                            format!("{count} games on the SD card.")
                        };
                        self.card = Some(card);
                        self.card_filter = GameFilter::All;
                        self.select_card_game((count > 0).then_some(0));
                        self.dirty = false;
                        self.status(message, false);
                    }
                    Ok(Outcome::Imported(card)) => {
                        let count = card.games.len();
                        self.card = Some(card);
                        self.select_card_game((count > 0).then_some(count - 1));
                        self.dirty = true;
                        self.status(
                            "Images added to the draft. Save the SD card when ready.",
                            false,
                        );
                    }
                }
            }
        }
        Task::none()
    }

    fn browse_card(&mut self) -> Task<Message> {
        self.busy = Some("Choosing GDEMU SD card…");
        Task::perform(
            async {
                rfd::AsyncFileDialog::new()
                    .set_title("Choose the root folder of the GDEMU SD card")
                    .pick_folder()
                    .await
                    .map(|folder| folder.path().to_owned())
            },
            Message::CardChosen,
        )
    }

    fn ready(&self) -> bool {
        self.busy.is_none() && self.confirm.is_none()
    }

    fn view(&self) -> Element<'_, Message> {
        let sidebar = self.sidebar();
        let content = match self.page {
            Page::Vmu => self.vmu_page(),
            Page::Games => self.games_page(),
            Page::TimeZone => self.timezone_page(),
            Page::Card => self.card_page(),
        };
        let failed = self.failed;
        let status_style = move |theme: &Theme| {
            let colors = Appearance::for_theme(theme);
            text::Style {
                color: Some(if failed {
                    colors.error
                } else {
                    colors.status_text
                }),
            }
        };
        let status = row![
            text(if self.busy.is_some() { "●" } else { "•" }).style(status_style),
            text(&self.status)
                .size(13)
                .style(status_style)
                .width(Length::Fill),
        ]
        .spacing(8)
        .align_y(alignment::Vertical::Center);
        let body = column![
            content,
            self.confirmation(),
            container(status)
                .padding([10, 14])
                .width(Length::Fill)
                .style(|theme| container::Style::default()
                    .background(Appearance::for_theme(theme).status_background)),
        ]
        .spacing(10)
        .height(Length::Fill);
        row![
            sidebar,
            container(body)
                .padding(22)
                .width(Length::Fill)
                .height(Length::Fill)
        ]
        .height(Length::Fill)
        .into()
    }

    fn sidebar(&self) -> Element<'_, Message> {
        let nav = |label: &'static str, page| {
            control(label, Message::Navigate(page), self.busy.is_none())
                .style(if self.page == page {
                    button::primary
                } else {
                    button::secondary
                })
                .width(Length::Fill)
        };
        let connection = self
            .endpoint
            .as_ref()
            .map_or("Not connected".into(), |endpoint| endpoint.to_string());
        container(
            column![
                text("DreamPilot")
                    .size(24)
                    .font(Font {
                        weight: iced::font::Weight::Semibold,
                        ..Font::DEFAULT
                    })
                    .style(|theme| text::Style {
                        color: Some(Appearance::for_theme(theme).brand)
                    }),
                text("DREAMCAST").size(11).style(muted_text),
                iced::widget::space::vertical().height(14),
                text("CONNECTED CONSOLE").size(11).style(muted_text),
                nav("VMU files", Page::Vmu),
                nav("Dreamcast games", Page::Games),
                nav("Clock", Page::TimeZone),
                iced::widget::space::vertical().height(12),
                text("SD CARD").size(11).style(muted_text),
                nav("Manage GDEMU", Page::Card),
                iced::widget::space::vertical().height(Length::Fill),
                text("Receiver").size(12).style(muted_text),
                text(connection).size(13),
            ]
            .spacing(9),
        )
        .padding([23, 17])
        .width(192)
        .height(Length::Fill)
        .style(|theme| container::Style::default().background(Appearance::for_theme(theme).sidebar))
        .into()
    }

    fn connection_panel(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let mode = pick_list(
            [
                Connection::Automatic,
                Connection::Network,
                Connection::Serial,
            ],
            Some(self.mode),
            Message::ConnectionMode,
        )
        .width(125);
        let fields: Element<'_, Message> = match self.mode {
            Connection::Automatic => row![
                control("Discover", Message::Discover, ready),
                pick_list(
                    &self.receivers[..],
                    self.discovered.as_ref(),
                    Message::Receiver,
                )
                .placeholder("Select a receiver")
                .width(Length::Fill),
                text_input("Port", &self.port)
                    .on_input(Message::Port)
                    .width(74),
            ]
            .spacing(8)
            .into(),
            Connection::Network => row![
                text_input("Dreamcast IP or hostname", &self.host)
                    .on_input(Message::Host)
                    .width(Length::Fill),
                text_input("Port", &self.port)
                    .on_input(Message::Port)
                    .width(74),
            ]
            .spacing(8)
            .into(),
            Connection::Serial => text_input("/dev/cu.usbserial-… or COM3", &self.serial_device)
                .on_input(Message::Serial)
                .width(Length::Fill)
                .into(),
        };
        panel(
            row![
                mode,
                fields,
                control(
                    "Connect",
                    Message::Connect,
                    ready && self.selected_endpoint().is_ok()
                ),
            ]
            .spacing(8)
            .align_y(alignment::Vertical::Center),
        )
        .into()
    }

    fn timezone_page(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let connected = self.endpoint.is_some();
        let mut zones = Column::new().spacing(3);
        let valid_offset = timezone::parse_offset(&self.timezone_offset).is_ok();
        let mut visible = 0;
        for name in
            timezone::names().filter(|zone| timezone::matches_search(zone, &self.timezone_search))
        {
            visible += 1;
            let selected = self.timezone_choice.as_deref() == Some(name);
            zones = zones.push(
                control(
                    name,
                    Message::ChooseTimeZone(name.to_owned()),
                    ready && connected,
                )
                .style(if selected {
                    button::primary
                } else {
                    button::text
                })
                .width(Length::Fill)
                .padding([7, 10]),
            );
        }
        if visible == 0 {
            zones = zones.push(
                text("No time zones match your search.")
                    .size(14)
                    .style(muted_text),
            );
        }
        column![
            heading(
                "Clock settings",
                "Select a time zone and manage BIOS clock checkpoint updates."
            ),
            self.connection_panel(),
            panel(
                column![
                    row![
                        text("Current time zone").size(14).style(muted_text),
                        text(self.receiver_timezone.as_deref().unwrap_or("Unknown")).size(16),
                        iced::widget::space::horizontal().width(Length::Fill),
                        control("Refresh", Message::RefreshTimeZone, ready && connected)
                            .style(button::secondary),
                    ]
                    .spacing(12)
                    .align_y(alignment::Vertical::Center),
                    text_input("Search time zones", &self.timezone_search)
                        .on_input(Message::TimeZoneSearch),
                    scrollable(zones).height(Length::Fill),
                    row![
                        text(
                            self.timezone_choice
                                .as_deref()
                                .unwrap_or("Select a time zone")
                        )
                        .size(14)
                        .width(Length::Fill),
                        control(
                            "Apply",
                            Message::ApplyTimeZone,
                            ready && connected && self.timezone_choice.is_some()
                        )
                    ]
                    .spacing(12)
                    .align_y(alignment::Vertical::Center),
                    row![
                        text("Fixed UTC offset").size(14),
                        text_input("+05:30", &self.timezone_offset)
                            .on_input(Message::TimeZoneOffset)
                            .width(140),
                        text("−12:00 to +14:00").size(13).style(muted_text),
                        iced::widget::space::horizontal().width(Length::Fill),
                        control(
                            "Apply offset",
                            Message::ApplyTimeZoneOffset,
                            ready && connected && valid_offset
                        ),
                    ]
                    .spacing(12)
                    .align_y(alignment::Vertical::Center),
                    row![
                        text("Refresh BIOS clock checkpoint after sync").size(14),
                        iced::widget::space::horizontal().width(Length::Fill),
                        text(if self.receiver_checkpoint == Some(true) {
                            "On"
                        } else if self.receiver_checkpoint == Some(false) {
                            "Off"
                        } else {
                            "Unknown"
                        })
                        .style(muted_text)
                        .size(14),
                        control("Enable", Message::SetCheckpoint(true), ready && connected)
                            .style(button::secondary),
                        control("Disable", Message::SetCheckpoint(false), ready && connected)
                            .style(button::secondary),
                    ]
                    .spacing(12)
                    .align_y(alignment::Vertical::Center),
                ]
                .spacing(12)
                .height(Length::Fill),
            )
            .height(Length::Fill),
        ]
        .height(Length::Fill)
        .spacing(12)
        .into()
    }

    fn vmu_page(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let connected = self.endpoint.is_some();
        let connected_slot = self.slot.is_some();
        let slots = row![
            text("VMU").size(14),
            pick_list(&self.slots[..], self.slot, Message::Slot)
                .placeholder("No VMU")
                .width(100),
            control("Refresh slots", Message::RefreshSlots, ready && connected)
                .style(button::secondary),
            control(
                "Refresh files",
                Message::RefreshFiles,
                ready && connected_slot
            )
            .style(button::secondary),
            iced::widget::space::horizontal().width(Length::Fill),
            control(
                "Download selected",
                Message::DownloadFiles,
                ready && connected_slot && !self.selected_files.is_empty(),
            ),
        ]
        .spacing(8)
        .align_y(alignment::Vertical::Center);
        let mut file_rows = column![row![
            text("NAME").size(11).width(Length::Fill),
            text("TYPE").size(11).width(105),
            text("BLOCKS").size(11).width(62),
        ]
        .spacing(12),]
        .spacing(8);
        if self.files.is_empty() {
            file_rows = file_rows.push(
                text(if connected_slot {
                    "No files to display. Refresh the VMU directory."
                } else {
                    "Connect to a Dreamcast and choose a VMU."
                })
                .size(14)
                .style(muted_text),
            );
        }
        for (index, file) in self.files.iter().enumerate() {
            file_rows = file_rows.push(
                row![
                    checkbox(self.selected_files.contains(&index))
                        .label(file.title.clone())
                        .on_toggle(move |selected| Message::MarkFile(index, selected))
                        .width(Length::Fill),
                    text(file.kind.clone()).size(13).width(105),
                    text(file.blocks.to_string()).size(13).width(62),
                ]
                .spacing(12)
                .align_y(alignment::Vertical::Center),
            );
        }
        let directory = panel(
            column![slots, scrollable(file_rows).height(Length::Fill),]
                .height(Length::Fill)
                .spacing(12),
        )
        .height(Length::FillPortion(5));
        let uploads = self.upload_panel();
        let mut batch_slots = row![text("Back up installed games").size(13)]
            .spacing(7)
            .align_y(alignment::Vertical::Center);
        for &slot in &self.slots {
            batch_slots = batch_slots.push(
                checkbox(self.batch_slots.contains(&slot))
                    .label(slot.to_string())
                    .on_toggle(move |selected| Message::MarkBatchSlot(slot, selected))
                    .size(15)
                    .text_size(12),
            );
        }
        batch_slots = batch_slots
            .push(iced::widget::space::horizontal().width(Length::Fill))
            .push(
                control(
                    "Download…",
                    Message::DownloadInstalled,
                    ready && connected && !self.batch_slots.is_empty(),
                )
                .style(button::secondary),
            );
        column![
            heading(
                "VMU files",
                "Browse VMU directories, upload games and data, or save backups."
            ),
            self.connection_panel(),
            directory,
            uploads,
            panel(batch_slots),
        ]
        .height(Length::Fill)
        .spacing(12)
        .into()
    }

    fn upload_panel(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let mut entries = Column::new().spacing(5);
        for (index, upload) in self.uploads.iter().enumerate() {
            let name = upload
                .path
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned();
            entries = entries.push(
                row![
                    text(name).size(14).width(Length::Fill),
                    pick_list(&self.slots[..], upload.slot, move |slot| {
                        Message::UploadSlot(index, slot)
                    })
                    .placeholder("Slot")
                    .width(86),
                    control("Remove", Message::RemoveUpload(index), ready).style(button::secondary),
                ]
                .spacing(7)
                .align_y(alignment::Vertical::Center),
            );
        }
        let mut options = row![
            checkbox(self.upload_data)
                .label("Data file")
                .on_toggle(Message::UploadData),
            checkbox(self.upload_replace)
                .label("Replace existing")
                .on_toggle(Message::UploadReplace),
        ]
        .spacing(15)
        .align_y(alignment::Vertical::Center);
        if self.uploads.len() == 1 {
            options = options.push(
                text_input("Optional VMU filename", &self.upload_name)
                    .on_input(Message::UploadName)
                    .width(Length::Fill),
            );
        }
        let queue: Element<'_, Message> = if self.uploads.is_empty() {
            text("Choose files to queue uploads and assign VMU slots.")
                .size(13)
                .style(muted_text)
                .into()
        } else {
            scrollable(entries).height(Length::Fill).into()
        };
        panel(
            column![
                row![
                    text("Upload").size(17),
                    iced::widget::space::horizontal().width(Length::Fill),
                    control(
                        "Choose VMS files…",
                        Message::BrowseUploads,
                        ready && self.endpoint.is_some()
                    )
                    .style(button::secondary),
                    control(
                        "Upload",
                        Message::Upload,
                        ready && !self.uploads.is_empty() && self.endpoint.is_some()
                    ),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                options,
                queue,
            ]
            .height(Length::Fill)
            .spacing(9),
        )
        .height(Length::FillPortion(3))
        .into()
    }

    fn games_page(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let connected = self.endpoint.is_some();
        let query = self.remote_search.to_lowercase();
        let mut games = Column::new().spacing(3);
        let mut visible = 0;
        for game in &self.remote_games {
            if !self.remote_filter.matches(game.favorite, &game.collections) {
                continue;
            }
            if !query.is_empty()
                && !game.title.to_lowercase().contains(&query)
                && !game.slot.to_string().contains(&query)
                && !game
                    .collections
                    .iter()
                    .any(|name| name.to_lowercase().contains(&query))
            {
                continue;
            }
            visible += 1;
            let selected = self.remote_slot.parse::<u16>().ok() == Some(game.slot);
            let mut label = column![text(&game.title).size(15)]
                .spacing(3)
                .width(Length::Fill);
            if !game.collections.is_empty() {
                label = label.push(text(game.collections.join("  ·  ")).size(12));
            }
            games = games.push(
                button(
                    row![
                        text(format!("{:02}", game.slot))
                            .size(13)
                            .style(move |theme| if selected {
                                text::Style::default()
                            } else {
                                muted_text(theme)
                            })
                            .width(52),
                        label,
                        text(if game.favorite { "★" } else { "" })
                            .size(14)
                            .width(18),
                    ]
                    .align_y(alignment::Vertical::Center),
                )
                .on_press_maybe(ready.then(|| Message::RemoteSlot(game.slot.to_string())))
                .style(if selected {
                    button::primary
                } else {
                    button::text
                })
                .padding([9, 8])
                .width(Length::Fill),
            );
        }
        if visible == 0 {
            games = games.push(text(if self.remote_games.is_empty() { "Connect and refresh to load the game catalog. You can also launch by slot number." } else { "No games match this filter." }).size(14).style(muted_text));
        }
        column![
            heading(
                "Dreamcast games",
                "Launch a game installed on the connected GDEMU."
            ),
            self.connection_panel(),
            panel(
                column![
                    row![
                        text_input("Search titles, slots, or collections", &self.remote_search)
                            .on_input(Message::RemoteSearch)
                            .width(Length::Fill),
                        pick_list(
                            filters(self.remote_games.iter().flat_map(|game| &game.collections)),
                            Some(self.remote_filter.clone()),
                            Message::RemoteFilter
                        )
                        .width(140),
                        control("Refresh games", Message::RefreshGames, ready && connected)
                            .style(button::secondary),
                    ]
                    .spacing(10),
                    scrollable(games).height(Length::Fill),
                    row![
                        text("GDEMU slot").size(14),
                        text_input("01–9999", &self.remote_slot)
                            .on_input(Message::RemoteSlot)
                            .width(96),
                        iced::widget::space::horizontal().width(Length::Fill),
                        control(
                            "Launch game",
                            Message::RequestLaunch,
                            ready && connected && !self.remote_slot.is_empty()
                        ),
                    ]
                    .spacing(10)
                    .align_y(alignment::Vertical::Center),
                ]
                .height(Length::Fill)
                .spacing(12)
            )
            .height(Length::Fill),
        ]
        .height(Length::Fill)
        .spacing(12)
        .into()
    }

    fn card_page(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let Some(card) = &self.card else {
            return column![
                heading("GDEMU SD card", "Organize your game library and install DreamPilot as the Dreamcast menu."),
                panel(column![
                    text("Open a GDEMU SD card").size(21),
                    text("Choose the root of your mounted FAT32 card. You can also work on a local folder before copying it to a card.").size(15),
                    control("Open SD card…", Message::BrowseCard, ready),
                ].spacing(14)).width(Length::Fill),
            ].spacing(16).height(Length::Fill).into();
        };
        let query = self.card_search.to_lowercase();
        let mut games = Column::new().spacing(3);
        let mut visible = 0;
        for (index, game) in card.games.iter().enumerate() {
            if !self.card_filter.matches(game.favorite, &game.collections) {
                continue;
            }
            if !query.is_empty()
                && !game.title.to_lowercase().contains(&query)
                && !game
                    .collections
                    .iter()
                    .any(|collection| collection.to_lowercase().contains(&query))
                && !(index + 2).to_string().contains(&query)
            {
                continue;
            }
            visible += 1;
            let selected = self.card_game == Some(index);
            let mut label = column![text(&game.title).size(15)]
                .spacing(3)
                .width(Length::Fill);
            if !game.collections.is_empty() {
                label = label.push(text(game.collections.join("  ·  ")).size(12));
            }
            games = games.push(
                button(
                    row![
                        text(format!("{:02}", index + 2)).size(12).width(35),
                        label,
                        text(if game.favorite { "★" } else { "" })
                            .size(14)
                            .width(18),
                    ]
                    .spacing(6)
                    .align_y(alignment::Vertical::Center),
                )
                .on_press_maybe(ready.then_some(Message::SelectCardGame(index)))
                .style(if selected {
                    button::primary
                } else {
                    button::text
                })
                .width(Length::Fill)
                .padding([8, 7]),
            );
        }
        if visible == 0 {
            games = games.push(
                text(if card.games.is_empty() {
                    "No games. Add GDI or CDI disc images."
                } else {
                    "No games match this filter."
                })
                .size(14)
                .style(muted_text),
            );
        }
        let library = panel(
            column![
                row![
                    text_input("Search titles or collections", &self.card_search)
                        .on_input(Message::CardSearch)
                        .width(Length::Fill),
                    control("Add images…", Message::ImportGames, ready).style(button::secondary),
                ]
                .spacing(8),
                row![
                    pick_list(
                        filters(card.games.iter().flat_map(|game| &game.collections)),
                        Some(self.card_filter.clone()),
                        Message::CardFilter
                    )
                    .width(140),
                    control(
                        "Sort A–Z",
                        Message::SortGames,
                        ready && card.games.len() > 1
                    )
                    .style(button::secondary),
                    iced::widget::space::horizontal().width(Length::Fill),
                    text(format!("{visible} of {}", card.games.len()))
                        .size(12)
                        .style(muted_text),
                ]
                .align_y(alignment::Vertical::Center),
                scrollable(games).height(Length::Fill),
            ]
            .height(Length::Fill)
            .spacing(10),
        )
        .width(Length::Fill);
        let inspector = panel(self.card_inspector(card))
            .width(260)
            .height(Length::Fill);
        let footer = panel(
            row![
                column![
                    text("Boot disc").size(13),
                    text(
                        self.template
                            .as_ref()
                            .map_or("Choose the DreamPilot disc.cdi".into(), |path| path
                                .display()
                                .to_string())
                    )
                    .size(12)
                    .style(muted_text),
                ]
                .spacing(3)
                .width(Length::Fill),
                control("Choose…", Message::BrowseTemplate, ready).style(button::secondary),
                control(
                    "Save SD card",
                    Message::RequestSave,
                    ready && self.template.is_some()
                ),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
        );
        column![
            heading(
                "GDEMU SD card",
                "Organize the library and create the default boot menu."
            ),
            row![
                column![
                    text(card.root.display().to_string()).size(14),
                    text(if self.dirty {
                        "Unsaved changes"
                    } else {
                        "Library loaded"
                    })
                    .size(12)
                    .style(|theme| {
                        let colors = Appearance::for_theme(theme);
                        text::Style {
                            color: Some(if self.dirty {
                                colors.warning
                            } else {
                                colors.muted
                            }),
                        }
                    }),
                ]
                .spacing(4)
                .width(Length::Fill),
                control("Open another card…", Message::BrowseCard, ready).style(button::secondary),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
            row![library, inspector].spacing(12).height(Length::Fill),
            footer,
        ]
        .height(Length::Fill)
        .spacing(12)
        .into()
    }

    fn card_inspector<'a>(&'a self, card: &'a Card) -> Element<'a, Message> {
        let ready = self.ready();
        let Some(index) = self.card_game else {
            return text("Select a game to edit its details.")
                .size(14)
                .style(muted_text)
                .into();
        };
        let Some(game) = card.games.get(index) else {
            return text("Select a game to edit its details.").size(14).into();
        };
        column![
            text("Game details").size(18),
            text(if game.slot as usize != index + 2 {
                format!("Slot {:02} (was {:02})", index + 2, game.slot)
            } else {
                format!("Slot {:02}", index + 2)
            })
            .size(12)
            .style(muted_text),
            text("Title").size(13),
            text_input("Game title", &game.title).on_input(Message::ChangeTitle),
            checkbox(game.favorite)
                .label("Favorite")
                .on_toggle(Message::ChangeFavorite),
            text("Collections").size(13),
            text_input("Racing, Multiplayer", &self.collections_input)
                .on_input(Message::ChangeCollections),
            text("Separate collection names with commas.")
                .size(12)
                .style(muted_text),
            iced::widget::space::vertical().height(10),
            text("Change order").size(13),
            row![
                control("Move up", Message::MoveGame(-1), ready && index > 0)
                    .style(button::secondary),
                control(
                    "Move down",
                    Message::MoveGame(1),
                    ready && index + 1 < card.games.len()
                )
                .style(button::secondary),
            ]
            .spacing(7),
            iced::widget::space::vertical().height(Length::Fill),
            control("Remove game", Message::RequestRemove, ready)
                .style(button::danger)
                .width(Length::Fill),
        ]
        .spacing(10)
        .height(Length::Fill)
        .into()
    }

    fn confirmation(&self) -> Element<'_, Message> {
        let Some(confirmation) = &self.confirm else {
            return iced::widget::space::vertical().height(0).into();
        };
        let text_message = match confirmation {
            Confirmation::Remove(index) => format!("Remove {} from the draft library?", self.card.as_ref().and_then(|card| card.games.get(*index)).map_or("this game", |game| &game.title)),
            Confirmation::Save => "Write games and install DreamPilot at slot 01? Existing Redump GDIs will also be converted. Their verified replacements will take the place of the originals to conserve card space. Existing menu files and removed game folders will be kept in a recovery backup.".into(),
            Confirmation::OpenCard => "Open another card and discard the current unsaved draft?".into(),
            Confirmation::Close(_) => "Close DreamPilot and discard the unsaved draft?".into(),
            Confirmation::Launch(slot) => format!("Launch game in slot {slot:02}? The receiver will exit to the game."),
        };
        panel(
            row![
                text(text_message).size(14).width(Length::Fill),
                control("Cancel", Message::Cancel, true).style(button::secondary),
                control("Continue", Message::Accept, true),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
        )
        .into()
    }
}

fn control(label: impl Into<String>, message: Message, enabled: bool) -> Button<'static, Message> {
    button(text(label.into()).size(13))
        .padding([8, 11])
        .on_press_maybe(enabled.then_some(message))
}

fn heading<'a>(title: &'a str, subtitle: &'a str) -> Element<'a, Message> {
    column![
        text(title).size(30).font(Font {
            weight: iced::font::Weight::Semibold,
            ..Font::DEFAULT
        }),
        text(subtitle).size(14).style(muted_text),
    ]
    .spacing(4)
    .into()
}

fn panel<'a>(content: impl Into<Element<'a, Message>>) -> container::Container<'a, Message> {
    container(content)
        .padding(13)
        .width(Length::Fill)
        .style(|theme| {
            let colors = Appearance::for_theme(theme);
            container::Style::default()
                .background(colors.panel)
                .border(border::rounded(9).width(1).color(colors.panel_border))
        })
}

fn safe_filename(file: &DesktopFile) -> PathBuf {
    // Preserve the CLI's filename policy, including Windows reserved names.
    crate::files::default_output(&file.name)
}

#[cfg(test)]
mod appearance_tests {
    use super::*;

    #[test]
    fn custom_text_remains_readable_in_both_system_themes() {
        for theme in [Theme::Light, Theme::Dark] {
            let colors = Appearance::for_theme(&theme);
            for surface in [colors.background, colors.panel, colors.sidebar] {
                assert!(colors.text.relative_contrast(surface) >= 4.5);
                assert!(colors.muted.relative_contrast(surface) >= 4.5);
            }
            assert!(colors.brand.relative_contrast(colors.sidebar) >= 4.5);
            assert!(
                colors
                    .status_text
                    .relative_contrast(colors.status_background)
                    >= 4.5
            );
            assert!(colors.error.relative_contrast(colors.status_background) >= 4.5);
            assert!(colors.warning.relative_contrast(colors.background) >= 4.5);
        }
    }
}
