use crate::{
    card::{self, Card},
    connection::{DiscoveredConsole, Endpoint},
    desktop::{self, DesktopGame},
    system::{self, BiosLanguage, GamesLayout, LocalDateTime, NetworkKind, SystemState},
    timezone,
    vmu_icon::{self, VmuAppearance},
    vmu_ops::{
        self, DetailsKind, FileDetails, ManageOp, PixelImage, RichCatalog, RichFile, SlotInfo,
        SlotPresence, VmuIconArt,
    },
    Slot, DEFAULT_PORT, MAX_VMUS,
};
use iced::{
    alignment, border, color,
    widget::{
        button, checkbox, column, container, pick_list, row, scrollable, text, text_input,
        tooltip, Button, Column, Row,
    },
    Color, Element, Font, Length, Shadow, Subscription, Task, Theme, Vector,
};
use std::path::PathBuf;
use std::time::Instant;

mod app_icon;
mod console;
mod context_menu;
mod pixel_art;

use console::{
    all_slots, animation_frame, endpoint_label, probe_console, same_console, slot_index,
    ConnectDialog, ConsoleHealth, ConsoleId, ConsoleSession, ConsoleTab, FastBootChoice,
    ForceVgaChoice,
    GameFilter, GameSort, ManualTransport, PrefetchItem, ProbedConsole, TransferDialog,
    TransferTargetChoice, Upload, VmuRightPane, VmuSubView,
};

pub(super) fn run() -> Result<(), String> {
    #[cfg(target_os = "macos")]
    if let Some(bundle) = app_icon::companion_bundle() {
        return app_icon::launch_bundle(&bundle);
    }
    iced::application(App::boot, App::update, App::view)
        .title("DreamPilot")
        .window(app_icon::window_settings())
        .subscription(App::subscription)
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

fn anim_tick_stream(interval_ms: &u64) -> impl iced::futures::Stream<Item = Message> {
    let sleep = std::time::Duration::from_millis((*interval_ms).max(33));
    let (mut tx, rx) = iced::futures::channel::mpsc::channel(1);
    std::thread::spawn(move || loop {
        std::thread::sleep(sleep);
        if tx.try_send(Message::AnimTick).is_err() && tx.is_closed() {
            break;
        }
    });
    rx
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

fn warning_text(theme: &Theme) -> text::Style {
    text::Style {
        color: Some(Appearance::for_theme(theme).warning),
    }
}

fn error_text(theme: &Theme) -> text::Style {
    text::Style {
        color: Some(Appearance::for_theme(theme).error),
    }
}

const CARD_SORTS: [GameSort; 7] = [
    GameSort::TitleAsc,
    GameSort::TitleDesc,
    GameSort::DateAsc,
    GameSort::DateDesc,
    GameSort::Region,
    GameSort::NonVga,
    GameSort::Vga,
];

fn filters<'a>(collections: impl Iterator<Item = &'a String>) -> Vec<GameFilter> {
    let mut names = collections.cloned().collect::<Vec<_>>();
    names.sort_by_key(|name| name.to_lowercase());
    names.dedup();
    let mut options = vec![
        GameFilter::All,
        GameFilter::Favorites,
        GameFilter::NonVga,
        GameFilter::VgaSupported,
        GameFilter::MultiDisc,
        GameFilter::WinCe,
    ];
    options.extend(names.into_iter().map(GameFilter::Collection));
    options
}

fn region_sort_rank(region: Option<&str>) -> u8 {
    match region.map(str::trim) {
        Some("U") => 0,
        Some("J") => 1,
        Some("E") => 2,
        Some(r) if !r.is_empty() => 3,
        _ => 4,
    }
}

#[allow(clippy::too_many_arguments)]
fn compare_game_meta(
    sort: GameSort,
    a_slot: u16,
    a_title: &str,
    a_date: Option<&str>,
    a_region: Option<&str>,
    a_vga: Option<bool>,
    b_slot: u16,
    b_title: &str,
    b_date: Option<&str>,
    b_region: Option<&str>,
    b_vga: Option<bool>,
) -> std::cmp::Ordering {
    use std::cmp::Ordering;
    let title_ord = || {
        a_title
            .to_lowercase()
            .cmp(&b_title.to_lowercase())
            .then_with(|| a_slot.cmp(&b_slot))
    };
    match sort {
        GameSort::Slot => a_slot.cmp(&b_slot),
        GameSort::TitleAsc => title_ord(),
        GameSort::TitleDesc => b_title
            .to_lowercase()
            .cmp(&a_title.to_lowercase())
            .then_with(|| a_slot.cmp(&b_slot)),
        GameSort::DateAsc => match (
            a_date.filter(|s| !s.is_empty()),
            b_date.filter(|s| !s.is_empty()),
        ) {
            (Some(da), Some(db)) => da.cmp(db).then_with(title_ord),
            (Some(_), None) => Ordering::Less,
            (None, Some(_)) => Ordering::Greater,
            (None, None) => title_ord(),
        },
        GameSort::DateDesc => match (
            a_date.filter(|s| !s.is_empty()),
            b_date.filter(|s| !s.is_empty()),
        ) {
            (Some(da), Some(db)) => db.cmp(da).then_with(title_ord),
            (Some(_), None) => Ordering::Less,
            (None, Some(_)) => Ordering::Greater,
            (None, None) => title_ord(),
        },
        GameSort::Region => region_sort_rank(a_region)
            .cmp(&region_sort_rank(b_region))
            .then_with(|| a_region.unwrap_or("").cmp(b_region.unwrap_or("")))
            .then_with(title_ord),
        GameSort::NonVga => {
            let rank = |v: Option<bool>| match v {
                Some(false) => 0u8,
                None => 1,
                Some(true) => 2,
            };
            rank(a_vga).cmp(&rank(b_vga)).then_with(title_ord)
        }
        GameSort::Vga => {
            let rank = |v: Option<bool>| match v {
                Some(true) => 0u8,
                None => 1,
                Some(false) => 2,
            };
            rank(a_vga).cmp(&rank(b_vga)).then_with(title_ord)
        }
    }
}

fn format_video_summary(vga: Option<bool>, wince: bool) -> Option<String> {
    let base = match vga {
        Some(true) => Some("VGA supported"),
        Some(false) => Some("No VGA"),
        None => None,
    };
    match (base, wince) {
        (Some(b), true) => Some(format!("{b} · Windows CE")),
        (Some(b), false) => Some(b.to_owned()),
        (None, true) => Some("Windows CE".to_owned()),
        (None, false) => None,
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Workspace {
    Card,
    Console(ConsoleId),
}

#[derive(Clone, Debug)]
enum Dialog {
    Connect(ConnectDialog),
    Transfer(TransferDialog),
}

#[derive(Clone, Debug)]
enum Confirmation {
    RemoveCardGame(usize),
    SaveCard,
    OpenCard,
    Close(iced::window::Id),
    LaunchGame {
        id: ConsoleId,
        slot: u16,
        vga_override: Option<bool>,
        fast_boot_override: Option<bool>,
    },
    FormatVmu { id: ConsoleId, slot: Slot },
    DeleteFiles {
        id: ConsoleId,
        slot: Slot,
        files: Vec<RichFile>,
        all: bool,
    },
    ExitBios(ConsoleId),
}

#[derive(Clone, Debug)]
enum Outcome {
    DiscoveredForConnect(Vec<DiscoveredConsole>),
    DiscoveredForTransfer(Vec<DiscoveredConsole>),
    TransferDestSlots {
        endpoint: Endpoint,
        slots: Result<Vec<SlotInfo>, String>,
    },
    Connected(ProbedConsole),
    RefreshedConsole {
        id: ConsoleId,
        probed: ProbedConsole,
    },
    SlotsInfo {
        id: ConsoleId,
        slots: [SlotInfo; MAX_VMUS],
    },
    CatalogLoaded {
        id: ConsoleId,
        slot: Slot,
        slots: Option<[SlotInfo; MAX_VMUS]>,
        catalog: RichCatalog,
        invalidate_details: bool,
    },
    FileDetails {
        id: ConsoleId,
        slot: Slot,
        details: FileDetails,
    },
    PrefetchCatalog {
        id: ConsoleId,
        gen: u64,
        slot: Slot,
        result: Result<RichCatalog, String>,
    },
    PrefetchDetails {
        id: ConsoleId,
        gen: u64,
        slot: Slot,
        result: Result<FileDetails, String>,
    },
    BiosIcon {
        id: ConsoleId,
        shape: u8,
        bits: [u8; 128],
    },
    AppearanceUpdated {
        id: ConsoleId,
        slot: Slot,
        message: String,
        appearance: Option<VmuAppearance>,
        slots: Option<[SlotInfo; MAX_VMUS]>,
        catalog: Option<RichCatalog>,
    },
    VmuMutated {
        id: ConsoleId,
        message: String,
        slots: Option<[SlotInfo; MAX_VMUS]>,
        catalogs: Vec<(Slot, RichCatalog)>,
        dest_refresh: Option<(ConsoleId, [SlotInfo; MAX_VMUS], Option<(Slot, RichCatalog)>)>,
    },
    Uploaded {
        id: ConsoleId,
        message: String,
        remaining: Vec<Upload>,
        slots: Option<[SlotInfo; MAX_VMUS]>,
        catalogs: Vec<(Slot, RichCatalog)>,
    },
    Downloaded(String),
    Games {
        id: ConsoleId,
        games: Vec<DesktopGame>,
    },
    Launched {
        id: ConsoleId,
        slot: u16,
        message: String,
    },
    SystemUpdated {
        id: ConsoleId,
        state: SystemState,
        message: String,
    },
    LegacyTimeZone {
        id: ConsoleId,
        name: String,
        applied: bool,
        checkpoint: Option<bool>,
    },
    LegacyCheckpoint {
        id: ConsoleId,
        enabled: bool,
    },
    ExitedBios {
        id: ConsoleId,
        message: String,
    },
    OpenedCard(Card),
    ImportedCard(Card),
    ReplacedCardDisc {
        card: Card,
        game_index: usize,
        message: String,
    },
    SavedCard(Card),
    CardCoversUpdated {
        card: Card,
        message: String,
        changed: bool,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SaveArtTarget {
    Icon { frame: usize, animated_gif: bool },
    Eyecatch,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum FileActionScope {
    Checked,
    Inspected,
    All,
}

impl FileActionScope {
    fn resolve(self, console: &ConsoleSession) -> Vec<RichFile> {
        let Some(catalog) = console.active_catalog() else {
            return Vec::new();
        };
        match self {
            Self::All => catalog.files.clone(),
            Self::Checked => console
                .selected_files
                .iter()
                .filter_map(|&i| catalog.files.get(i).cloned())
                .collect(),
            Self::Inspected => console
                .inspected_file
                .and_then(|i| catalog.files.get(i).cloned())
                .into_iter()
                .collect(),
        }
    }
}

#[derive(Clone, Debug)]
enum DownloadTarget {
    Files { slot: Slot, files: Vec<RichFile> },
    Installed { slots: Vec<Slot> },
}

#[derive(Clone, Debug)]
enum Message {
    CloseRequested(iced::window::Id),
    #[cfg(target_os = "windows")]
    WindowOpened(iced::window::Id),
    AnimTick,
    SelectWorkspace(Workspace),
    SelectConsoleTab(ConsoleTab),
    RefreshConsole,
    DisconnectConsole(ConsoleId),

    // Startup / sidebar asynchronous auto-connect
    SidebarRescan,
    StartupDiscovered(Result<Vec<DiscoveredConsole>, String>),
    StartupProbed(Result<ProbedConsole, String>),

    // Connect Console dialog
    OpenConnectDialog,
    CloseDialog,
    ConnectScan,
    ConnectPickDiscovered(DiscoveredConsole),
    ConnectManualTransport(ManualTransport),
    ConnectHostInput(String),
    ConnectPortInput(String),
    ConnectSerialInput(String),
    ConnectSubmitDiscovered,
    ConnectSubmitManual,

    // VMUs tab
    RefreshSlots,
    OpenVmuSlot(Slot),
    OpenVmuUpload(Slot),
    BackToVmuGrid,
    RefreshFiles,
    InspectFile(usize),
    SaveArtAs(SaveArtTarget),
    SaveArtChosen {
        path: Option<PathBuf>,
        frames: Vec<PixelImage>,
        frame: usize,
        anim_speed: u16,
    },
    SelectVmuRightPane(VmuRightPane),
    ToggleMarkFile(usize, bool),
    MarkAllFiles(bool),
    RequestDeleteFiles(FileActionScope),
    RequestFormatVmu(Slot),
    OpenCustomizeVmu(Slot),
    VmuShapeChoice(String),
    VmuColorPreset(String),
    VmuColorInput(String),
    VmuClearIconData(bool),
    VmuInvertLcd(bool),
    ApplyVmuAppearance,
    BrowseCustomIcon,
    CustomIconChosen(Option<PathBuf>),
    ClearCustomIconNow,

    // Copy / Move dialog
    OpenTransferDialog {
        move_files: bool,
        scope: FileActionScope,
    },
    TransferScan,
    TransferPickTarget(TransferTargetChoice),
    TransferManualTransport(ManualTransport),
    TransferHostInput(String),
    TransferPortInput(String),
    TransferSerialInput(String),
    TransferPickDestSlot(Slot),
    TransferToggleReplace(bool),
    TransferSubmit,

    // Upload / Download .vms
    MarkBatchSlot(Slot, bool),
    BrowseUploads,
    UploadsChosen(Vec<PathBuf>),
    UploadSlot(usize, Slot),
    RemoveUpload(usize),
    UploadData(bool),
    UploadReplace(bool),
    UploadName(String),
    UploadRun,
    DownloadFiles(FileActionScope),
    DownloadInstalled,
    DownloadChosen {
        path: Option<PathBuf>,
        target: DownloadTarget,
    },

    // Games tab
    RefreshGames,
    SelectRemoteGame(usize),
    SelectRemoteDisc(usize),
    LoadRemoteCover(usize),
    GameCoverFetched {
        id: ConsoleId,
        game_index: usize,
        result: Result<PixelImage, String>,
    },
    GameSearch(String),
    GameFilter(GameFilter),
    GameSort(GameSort),
    LaunchVgaOverride(ForceVgaChoice),
    LaunchFastBootOverride(FastBootChoice),
    GameSlotInput(String),
    RequestLaunchGame,
    RequestLaunchSlot(u16),

    // System tab
    ConsoleNameInput(String),
    ApplyConsoleName,
    ClearConsoleName,
    HostnameInput(String),
    ApplyHostname,
    ClearHostname,
    SetClockNtp(bool),
    ClockInput(String),
    ApplyManualClock,
    SyncClockToComputer,
    TimeZoneSearch(String),
    ChooseTimeZone(String),
    ApplyTimeZone,
    TimeZoneOffset(String),
    ApplyTimeZoneOffset,
    SetCheckpoint(bool),
    SetBiosLanguage(BiosLanguage),
    SetBiosAudio(bool),
    SetBiosAutostart(bool),
    SetForceVga(bool),
    SetFastBoot(bool),
    SetGamesView(GamesLayout),
    RequestExitBios,

    // SD Card tab
    BrowseCard,
    CardChosen(Option<PathBuf>),
    ImportGames,
    ImagesChosen(Vec<PathBuf>),
    SelectCardGame(usize),
    CardSearch(String),
    CardFilter(GameFilter),
    SortCardGames(GameSort),
    ChangeCardForceVga(ForceVgaChoice),
    ChangeCardFastBoot(FastBootChoice),
    GroupMultiDisc,
    MergeGameWith(isize),
    UngroupCardGame,
    MoveCardDisc(usize, isize),
    RemoveCardDisc(usize),
    ReplaceCardDisc(usize),
    ReplaceDiscChosen {
        game_index: usize,
        disc_index: usize,
        path: Option<PathBuf>,
    },
    ChangeDiscLabel(usize, String),
    ExtractDiscCovers,
    ImportCoversBoxDat,
    BoxDatChosen(Option<PathBuf>),
    ImportCoversFolder,
    CoverFolderChosen(Option<PathBuf>),
    BrowseGameCover,
    GameCoverChosen(Option<PathBuf>),
    ExtractGameCover,
    ClearGameCover,
    ChangeTitle(String),
    ChangeFavorite(bool),
    ChangeCollections(String),
    MoveGame(isize),
    RequestRemoveCardGame,
    BrowseTemplate,
    TemplateChosen(Option<PathBuf>),
    RequestSaveCard,

    // Confirmations & background outcomes
    Accept,
    Cancel,
    Complete(Result<Outcome, String>),
}

struct App {
    workspace: Workspace,
    next_console_id: u64,
    consoles: Vec<ConsoleSession>,
    startup_scanning: bool,
    startup_probing: usize,
    rescan_manual: bool,
    rescan_found_any: bool,
    dialog: Option<Dialog>,
    anim_epoch: Instant,
    anim_ticks: u64,
    vmu_shape_options: Vec<String>,
    vmu_preset_options: Vec<String>,
    // SD Card state
    card: Option<Card>,
    card_game: Option<usize>,
    card_search: String,
    card_filter: GameFilter,
    dirty: bool,
    collections_input: String,
    template: Option<PathBuf>,
    // Global confirmation & status
    confirm: Option<Confirmation>,
    busy: Option<&'static str>,
    status: String,
    failed: bool,
}

impl App {
    fn boot() -> (Self, Task<Message>) {
        let mut app = Self::new();
        let task = app.start_background_rescan(false);
        (app, task)
    }

    fn start_background_rescan(&mut self, manual: bool) -> Task<Message> {
        if self.startup_scanning || self.startup_probing > 0 {
            return Task::none();
        }
        self.startup_scanning = true;
        self.rescan_manual = manual;
        self.rescan_found_any = false;
        if manual && self.busy.is_none() {
            self.status("Scanning for Dreamcast consoles…", false);
        }
        let (sender, receiver) = iced::futures::channel::oneshot::channel();
        std::thread::spawn(move || {
            let _ = sender.send(desktop::discover(DEFAULT_PORT));
        });
        Task::perform(
            async move {
                receiver
                    .await
                    .unwrap_or_else(|_| Err("Discovery stopped.".into()))
            },
            Message::StartupDiscovered,
        )
    }

    fn new() -> Self {
        #[cfg(target_os = "macos")]
        app_icon::set_dock_icon();
        Self {
            workspace: Workspace::Card,
            next_console_id: 1,
            consoles: Vec::new(),
            startup_scanning: false,
            startup_probing: 0,
            rescan_manual: false,
            rescan_found_any: false,
            dialog: None,
            anim_epoch: Instant::now(),
            anim_ticks: 0,
            vmu_shape_options: vmu_icon::BIOS_ICON_NAMES
                .iter()
                .enumerate()
                .map(|(i, name)| format!("#{i} {name}"))
                .collect(),
            vmu_preset_options: vmu_icon::COLOR_PRESETS
                .iter()
                .map(|preset| preset.name.to_owned())
                .collect(),
            card: None,
            card_game: None,
            card_search: String::new(),
            card_filter: GameFilter::All,
            dirty: false,
            collections_input: String::new(),
            template: crate::menu_image::default_template(),
            confirm: None,
            busy: None,
            status: "Manage a GDEMU SD card or click + Connect Console to connect to a Dreamcast."
                .into(),
            failed: false,
        }
    }

    fn subscription(&self) -> Subscription<Message> {
        let mut subs = vec![iced::window::close_requests().map(Message::CloseRequested)];
        #[cfg(target_os = "windows")]
        subs.push(iced::window::open_events().map(Message::WindowOpened));
        // Pause animations while a modal dialog is open so the software renderer
        // never contends with pointer/click input, and pace ticks to the visible
        // animation interval rather than waking unconditionally at 30 Hz.
        if self.dialog.is_none() {
            if let Some(min_speed) = self
                .active_console()
                .and_then(ConsoleSession::min_visible_anim_speed)
            {
                let interval_ms = (u64::from(min_speed) * 33).clamp(66, 1000);
                subs.push(Subscription::run_with(interval_ms, anim_tick_stream));
            }
        }
        Subscription::batch(subs)
    }

    fn status(&mut self, value: impl Into<String>, failed: bool) {
        self.status = value.into();
        self.failed = failed;
    }

    fn ready(&self) -> bool {
        self.busy.is_none() && self.confirm.is_none() && self.dialog.is_none()
    }

    fn active_console(&self) -> Option<&ConsoleSession> {
        let Workspace::Console(id) = self.workspace else {
            return None;
        };
        self.consoles.iter().find(|c| c.id == id)
    }

    fn active_console_mut(&mut self) -> Option<&mut ConsoleSession> {
        let Workspace::Console(id) = self.workspace else {
            return None;
        };
        self.consoles.iter_mut().find(|c| c.id == id)
    }

    fn console_by_id(&self, id: ConsoleId) -> Option<&ConsoleSession> {
        self.consoles.iter().find(|c| c.id == id)
    }

    fn console_by_id_mut(&mut self, id: ConsoleId) -> Option<&mut ConsoleSession> {
        self.consoles.iter_mut().find(|c| c.id == id)
    }

    fn work(
        &mut self,
        status: &'static str,
        work: impl FnOnce() -> Result<Outcome, String> + Send + 'static,
    ) -> Task<Message> {
        self.busy = Some(status);
        self.status(status, false);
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

    fn work_background(
        work: impl FnOnce() -> Result<Outcome, String> + Send + 'static,
    ) -> Task<Message> {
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

    fn select_card_game(&mut self, index: Option<usize>) {
        self.card_game = index;
        self.collections_input = index
            .and_then(|i| self.card.as_ref()?.games.get(i))
            .map(|game| game.collections.join(", "))
            .unwrap_or_default();
    }

    fn fetch_remote_cover(&mut self, id: ConsoleId, game_index: usize, force: bool) -> Task<Message> {
        let Some(console) = self.console_by_id_mut(id) else {
            return Task::none();
        };
        if console.health != ConsoleHealth::Active {
            return Task::none();
        }
        let Some(game) = console.games.get(game_index) else {
            return Task::none();
        };
        if !game.has_cover || console.game_covers.contains_key(&game_index) {
            return Task::none();
        }
        if console.game_cover_loading == Some(game_index) {
            return Task::none();
        }
        if !force && (console.is_slow_link() || console.game_cover_failed.contains(&game_index)) {
            return Task::none();
        }
        console.game_cover_loading = Some(game_index);
        console.game_cover_failed.remove(&game_index);
        let endpoint = console.endpoint.clone();
        let (sender, receiver) = iced::futures::channel::oneshot::channel();
        std::thread::spawn(move || {
            let _ = sender.send(desktop::game_cover(&endpoint, game_index));
        });
        Task::perform(
            async move {
                let result = receiver
                    .await
                    .unwrap_or_else(|_| Err("Cover art request stopped.".into()));
                Message::GameCoverFetched {
                    id,
                    game_index,
                    result,
                }
            },
            |m| m,
        )
    }

    fn maybe_fetch_active_game_cover(&mut self) -> Task<Message> {
        let Some(id) = self.active_console().map(|c| c.id) else {
            return Task::none();
        };
        let target = self.console_by_id(id).and_then(|c| {
            (c.tab == ConsoleTab::Games && c.health == ConsoleHealth::Active)
                .then_some(c.selected_game)
                .flatten()
        });
        match target {
            Some(idx) => self.fetch_remote_cover(id, idx, false),
            None => Task::none(),
        }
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

    fn start_connect_scan(&mut self) -> Task<Message> {
        let port = match &mut self.dialog {
            Some(Dialog::Connect(dlg)) => {
                dlg.scanning = true;
                dlg.error = None;
                dlg.port
                    .trim()
                    .parse::<u16>()
                    .ok()
                    .filter(|&p| p > 0)
                    .unwrap_or(DEFAULT_PORT)
            }
            _ => DEFAULT_PORT,
        };
        Self::work_background(move || desktop::discover(port).map(Outcome::DiscoveredForConnect))
    }

    fn start_transfer_scan(&mut self) -> Task<Message> {
        let port = match &mut self.dialog {
            Some(Dialog::Transfer(dlg)) => {
                dlg.scanning = true;
                dlg.error = None;
                dlg.port
                    .trim()
                    .parse::<u16>()
                    .ok()
                    .filter(|&p| p > 0)
                    .unwrap_or(DEFAULT_PORT)
            }
            _ => DEFAULT_PORT,
        };
        Self::work_background(move || desktop::discover(port).map(Outcome::DiscoveredForTransfer))
    }

    fn connect_endpoint(&mut self, endpoint: Endpoint) -> Task<Message> {
        if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
            dlg.connecting = true;
            dlg.error = None;
        }
        self.status(format!("Connecting to {}…", endpoint_label(&endpoint)), false);
        Self::work_background(move || probe_console(endpoint).map(Outcome::Connected))
    }

    fn pump_prefetch(&mut self) -> Task<Message> {
        if self.busy.is_some()
            || matches!(self.dialog, Some(Dialog::Transfer(ref d)) if d.busy)
        {
            return Task::none();
        }
        let mut tasks = Vec::new();
        for console in &mut self.consoles {
            if console.health != ConsoleHealth::Active || console.prefetch_in_flight.is_some() {
                continue;
            }
            let Some(item) = console.prefetch_queue.pop_front() else {
                continue;
            };
            let id = console.id;
            let gen = console.prefetch_gen;
            console.prefetch_in_flight = Some((gen, item.clone()));
            let mut endpoint = console.endpoint.clone();
            let task = match item {
                PrefetchItem::SlotCatalog(slot) => Self::work_background(move || {
                    Ok(Outcome::PrefetchCatalog {
                        id,
                        gen,
                        slot,
                        result: vmu_ops::list_rich_with_icons(&mut endpoint, slot),
                    })
                }),
                PrefetchItem::FileDetails(slot, raw_name) => Self::work_background(move || {
                    Ok(Outcome::PrefetchDetails {
                        id,
                        gen,
                        slot,
                        result: vmu_ops::read_details(&mut endpoint, slot, Some(raw_name)),
                    })
                }),
            };
            tasks.push(task);
        }
        Task::batch(tasks)
    }

    fn fetch_bios_icon_if_needed(&self, id: ConsoleId, shape: u8) -> Task<Message> {
        let Some(console) = self.console_by_id(id) else {
            return Task::none();
        };
        if console.bios_icon_cache.contains_key(&shape) {
            return Task::none();
        }
        let mut endpoint = console.endpoint.clone();
        Self::work_background(move || {
            vmu_ops::fetch_bios_icon(&mut endpoint, shape).map(|bits| Outcome::BiosIcon {
                id,
                shape,
                bits,
            })
        })
    }

    fn refresh_active_files(&mut self) -> Task<Message> {
        let Some(console) = self.active_console_mut() else {
            return Task::none();
        };
        let Some(slot) = console.active_slot else {
            return Task::none();
        };
        console.cancel_prefetch();
        let id = console.id;
        let mut endpoint = console.endpoint.clone();
        self.work("Refreshing VMU files…", move || {
            let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
            let catalog = vmu_ops::list_rich_with_icons(&mut endpoint, slot)?;
            Ok(Outcome::CatalogLoaded {
                id,
                slot,
                slots,
                catalog,
                invalidate_details: true,
            })
        })
    }

    fn update(&mut self, message: Message) -> Task<Message> {
        match message {
            Message::CloseRequested(id) => {
                if self.dirty {
                    self.confirm = Some(Confirmation::Close(id));
                    return Task::none();
                }
                return iced::window::close(id);
            }
            #[cfg(target_os = "windows")]
            Message::WindowOpened(id) => return app_icon::set_taskbar_icon(id).discard(),
            Message::AnimTick => {
                self.anim_ticks = (self.anim_epoch.elapsed().as_millis() / 33) as u64;
            }
            Message::SelectWorkspace(workspace) => {
                if self.ready() {
                    self.workspace = workspace;
                    return Task::batch([self.pump_prefetch(), self.maybe_fetch_active_game_cover()]);
                }
            }
            Message::SelectConsoleTab(tab) => {
                if let Some(console) = self.active_console_mut() {
                    console.tab = if tab == ConsoleTab::Games && !console.has_games() {
                        ConsoleTab::Vmus
                    } else {
                        tab
                    };
                }
                return Task::batch([self.pump_prefetch(), self.maybe_fetch_active_game_cover()]);
            }
            Message::RefreshConsole => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                console.cancel_prefetch();
                let id = console.id;
                let endpoint = console.endpoint.clone();
                return self.work("Refreshing Dreamcast status…", move || {
                    probe_console(endpoint).map(|probed| Outcome::RefreshedConsole { id, probed })
                });
            }
            Message::DisconnectConsole(id) => {
                if !self.ready() {
                    return Task::none();
                }
                if let Some(pos) = self.consoles.iter().position(|c| c.id == id) {
                    let label = self.consoles[pos].label();
                    self.consoles.remove(pos);
                    if self.workspace == Workspace::Console(id) {
                        self.workspace = self
                            .consoles
                            .first()
                            .map_or(Workspace::Card, |c| Workspace::Console(c.id));
                    }
                    self.status(format!("Disconnected from {label}."), false);
                }
            }

            // ---------- Startup / sidebar asynchronous auto-connect ----------
            Message::SidebarRescan => {
                return self.start_background_rescan(true);
            }
            Message::StartupDiscovered(result) => {
                self.startup_scanning = false;
                let mut tasks = Vec::new();
                if let Ok(found) = result {
                    for candidate in found {
                        let already_active = self.consoles.iter().any(|c| {
                            c.health == ConsoleHealth::Active
                                && same_console(
                                    &c.endpoint,
                                    c.receiver_id,
                                    &candidate.endpoint,
                                    candidate.receiver_id,
                                )
                        });
                        if already_active {
                            continue;
                        }
                        self.startup_probing += 1;
                        let ep = candidate.endpoint;
                        let (sender, receiver) = iced::futures::channel::oneshot::channel();
                        std::thread::spawn(move || {
                            let _ = sender.send(probe_console(ep));
                        });
                        tasks.push(Task::perform(
                            async move {
                                receiver
                                    .await
                                    .unwrap_or_else(|_| Err("Startup probe stopped.".into()))
                            },
                            Message::StartupProbed,
                        ));
                    }
                }
                if tasks.is_empty() && self.rescan_manual {
                    self.rescan_manual = false;
                    if self.busy.is_none() {
                        self.status("No new Dreamcast consoles found.", false);
                    }
                }
                return Task::batch(tasks);
            }
            Message::StartupProbed(result) => {
                self.startup_probing = self.startup_probing.saturating_sub(1);
                let mut prefetch_needed = false;
                if let Ok(probed) = result {
                    if let Some(existing) = self.consoles.iter_mut().find(|c| {
                        same_console(
                            &c.endpoint,
                            c.receiver_id,
                            &probed.endpoint,
                            probed.receiver_id,
                        )
                    }) {
                        if existing.health != ConsoleHealth::Active {
                            existing.endpoint = probed.endpoint;
                            existing.receiver_id = probed.receiver_id.or(existing.receiver_id);
                            existing.health = ConsoleHealth::Active;
                            if let Some(sys) = probed.system {
                                existing.apply_system(sys);
                            }
                            existing.apply_slots(probed.slots);
                            existing.reset_all_vmu_caches();
                            existing.games = probed.games;
                            existing.normalize_tab();
                            let label = existing.label();
                            self.rescan_found_any = true;
                            if self.busy.is_none() && !self.failed {
                                self.status(format!("Reconnected to {label}."), false);
                            }
                            prefetch_needed = true;
                        }
                    } else {
                        let id = ConsoleId(self.next_console_id);
                        self.next_console_id += 1;
                        let session = ConsoleSession::from_probe(id, probed);
                        let ep_added = session.endpoint.clone();
                        let rid_added = session.receiver_id;
                        let label = session.label();
                        self.consoles.push(session);
                        self.rescan_found_any = true;
                        if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                            dlg.discovered.retain(|cand| {
                                !same_console(
                                    &ep_added,
                                    rid_added,
                                    &cand.endpoint,
                                    cand.receiver_id,
                                )
                            });
                            if !dlg
                                .selected
                                .as_ref()
                                .is_some_and(|s| dlg.discovered.contains(s))
                            {
                                dlg.selected = dlg.discovered.first().cloned();
                            }
                        }
                        if self.busy.is_none() && !self.failed {
                            self.status(format!("Connected to {label}."), false);
                        }
                        prefetch_needed = true;
                    }
                }
                if self.startup_probing == 0 && !self.startup_scanning && self.rescan_manual {
                    self.rescan_manual = false;
                    if !self.rescan_found_any && self.busy.is_none() {
                        self.status("No new Dreamcast consoles found.", false);
                    }
                }
                if prefetch_needed {
                    return self.pump_prefetch();
                }
            }

            // ---------- Connect Console dialog ----------
            Message::OpenConnectDialog => {
                if self.busy.is_none() && self.confirm.is_none() {
                    self.dialog = Some(Dialog::Connect(ConnectDialog::new()));
                    return self.start_connect_scan();
                }
            }
            Message::CloseDialog => {
                let locked = match &self.dialog {
                    Some(Dialog::Connect(d)) => d.connecting,
                    Some(Dialog::Transfer(d)) => d.busy,
                    None => false,
                };
                if !locked {
                    self.dialog = None;
                }
            }
            Message::ConnectScan => return self.start_connect_scan(),
            Message::ConnectPickDiscovered(discovered) => {
                if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                    dlg.selected = Some(discovered);
                    dlg.error = None;
                }
            }
            Message::ConnectManualTransport(transport) => {
                if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                    dlg.manual_transport = transport;
                    dlg.error = None;
                }
            }
            Message::ConnectHostInput(value) => {
                if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                    dlg.host = value;
                    dlg.error = None;
                }
            }
            Message::ConnectPortInput(value) => {
                if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                    if value.bytes().all(|b| b.is_ascii_digit()) && value.len() <= 5 {
                        dlg.port = value;
                    }
                }
            }
            Message::ConnectSerialInput(value) => {
                if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                    dlg.serial_device = value;
                    dlg.error = None;
                }
            }
            Message::ConnectSubmitDiscovered => {
                let endpoint = match &self.dialog {
                    Some(Dialog::Connect(dlg)) => dlg.selected.as_ref().map(|d| d.endpoint.clone()),
                    _ => None,
                };
                if let Some(endpoint) = endpoint {
                    return self.connect_endpoint(endpoint);
                }
            }
            Message::ConnectSubmitManual => {
                let parsed = match &self.dialog {
                    Some(Dialog::Connect(dlg)) => dlg.manual_endpoint(),
                    _ => return Task::none(),
                };
                match parsed {
                    Ok(endpoint) => return self.connect_endpoint(endpoint),
                    Err(error) => {
                        if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                            dlg.error = Some(error);
                        }
                    }
                }
            }

            // ---------- VMUs tab ----------
            Message::RefreshSlots => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                console.cancel_prefetch();
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Scanning connected VMUs…", move || {
                    let slots = match vmu_ops::query_slots_info(&mut endpoint, true) {
                        Ok(slots) => slots,
                        Err(err) if err.contains("does not support VMU slot overviews") => {
                            let mut fallback = console::empty_slots();
                            let present = crate::query_slots(&mut endpoint, "")?;
                            for slot in present {
                                fallback[console::slot_index(slot)] = SlotInfo::ready_legacy(slot);
                            }
                            fallback
                        }
                        Err(err) => return Err(err),
                    };
                    Ok(Outcome::SlotsInfo { id, slots })
                });
            }
            Message::OpenVmuSlot(slot) => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                let app = console.slot_info(slot).appearance;
                let cached = console.catalogs[slot_index(slot)].is_some();
                console.active_slot = Some(slot);
                console.vmu_view = VmuSubView::Files;
                console.vmu_right_pane = VmuRightPane::Details;
                console.selected_files.clear();
                console.inspected_file = None;
                console.sync_customize_from_appearance(app);
                console.queue_missing_details(slot);
                console.prioritize_slot_prefetch(slot);
                if cached {
                    return self.pump_prefetch();
                }
                return self.work("Reading VMU files…", move || {
                    let catalog = vmu_ops::list_rich_with_icons(&mut endpoint, slot)?;
                    Ok(Outcome::CatalogLoaded {
                        id,
                        slot,
                        slots: None,
                        catalog,
                        invalidate_details: false,
                    })
                });
            }
            Message::OpenVmuUpload(slot) => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                let app = console.slot_info(slot).appearance;
                let cached = console.catalogs[slot_index(slot)].is_some();
                console.active_slot = Some(slot);
                console.vmu_view = VmuSubView::Files;
                console.vmu_right_pane = VmuRightPane::Upload;
                console.selected_files.clear();
                console.inspected_file = None;
                console.sync_customize_from_appearance(app);
                console.queue_missing_details(slot);
                console.prioritize_slot_prefetch(slot);
                if cached {
                    return self.pump_prefetch();
                }
                return self.work("Reading VMU files…", move || {
                    let catalog = vmu_ops::list_rich_with_icons(&mut endpoint, slot)?;
                    Ok(Outcome::CatalogLoaded {
                        id,
                        slot,
                        slots: None,
                        catalog,
                        invalidate_details: false,
                    })
                });
            }
            Message::BackToVmuGrid => {
                if let Some(console) = self.active_console_mut() {
                    console.vmu_view = VmuSubView::Grid;
                    console.customize_slot = None;
                    if console.is_slow_link() {
                        console.prefetch_queue.clear();
                    }
                }
            }
            Message::RefreshFiles => return self.refresh_active_files(),
            Message::InspectFile(index) => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                let Some(slot) = console.active_slot else {
                    return Task::none();
                };
                let Some(raw_name) = console
                    .active_catalog()
                    .and_then(|c| c.files.get(index))
                    .map(|f| f.raw_name)
                else {
                    return Task::none();
                };
                console.inspected_file = Some(index);
                console.vmu_right_pane = VmuRightPane::Details;
                if console.details_cache.contains_key(&(slot, raw_name)) {
                    return Task::none();
                }
                let item = PrefetchItem::FileDetails(slot, raw_name);
                if console
                    .prefetch_in_flight
                    .as_ref()
                    .is_some_and(|&(gen, ref active)| gen == console.prefetch_gen && *active == item)
                {
                    return Task::none();
                }
                console.prefetch_queue.retain(|queued| *queued != item);
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Reading VMS file details…", move || {
                    vmu_ops::read_details(&mut endpoint, slot, Some(raw_name))
                        .map(|details| Outcome::FileDetails { id, slot, details })
                });
            }
            Message::SaveArtAs(target) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let Some(details) = console.active_file_details() else {
                    return Task::none();
                };
                let (title, default_name, frames, frame, anim_speed, prefer_gif) = match target {
                    SaveArtTarget::Icon {
                        frame,
                        animated_gif,
                    } => {
                        if details.icons.is_empty() {
                            return Task::none();
                        }
                        let ext = if animated_gif { "gif" } else { "png" };
                        let title = if animated_gif {
                            "Save Animated VMU Icon"
                        } else {
                            "Save VMU Icon"
                        };
                        (
                            title,
                            vmu_ops::default_art_filename(&details.file.display_name, "icon", ext),
                            details.icons.clone(),
                            frame,
                            details.icon_anim_speed,
                            animated_gif,
                        )
                    }
                    SaveArtTarget::Eyecatch => {
                        let Some(eye) = &details.eyecatch else {
                            return Task::none();
                        };
                        (
                            "Save VMS Eyecatch",
                            vmu_ops::default_art_filename(
                                &details.file.display_name,
                                "eyecatch",
                                "png",
                            ),
                            vec![eye.clone()],
                            0,
                            0,
                            false,
                        )
                    }
                };
                self.busy = Some("Choosing image destination…");
                return Task::perform(
                    async move {
                        let mut dlg = rfd::AsyncFileDialog::new()
                            .set_title(title)
                            .set_file_name(default_name);
                        if prefer_gif {
                            dlg = dlg
                                .add_filter("Animated GIF", &["gif"])
                                .add_filter("PNG Image", &["png"]);
                        } else {
                            dlg = dlg
                                .add_filter("PNG Image", &["png"])
                                .add_filter("GIF Image", &["gif"])
                                .add_filter("BMP Image", &["bmp"])
                                .add_filter("WebP Image", &["webp"])
                                .add_filter("JPEG Image", &["jpg", "jpeg"]);
                        }
                        let path = dlg.save_file().await.map(|f| f.path().to_owned());
                        (path, frames, frame, anim_speed)
                    },
                    |(path, frames, frame, anim_speed)| Message::SaveArtChosen {
                        path,
                        frames,
                        frame,
                        anim_speed,
                    },
                );
            }
            Message::SaveArtChosen {
                path,
                frames,
                frame,
                anim_speed,
            } => {
                self.busy = None;
                let Some(path) = path else {
                    return self.pump_prefetch();
                };
                match vmu_ops::save_image(&path, &frames, frame, anim_speed) {
                    Ok(()) => {
                        let label = path
                            .file_name()
                            .map(|n| n.to_string_lossy().into_owned())
                            .unwrap_or_else(|| path.display().to_string());
                        self.status(format!("Saved {label}."), false);
                    }
                    Err(error) => self.status(error, true),
                }
                return self.pump_prefetch();
            }
            Message::SelectVmuRightPane(pane) => {
                if let Some(console) = self.active_console_mut() {
                    console.vmu_right_pane = pane;
                }
            }
            Message::ToggleMarkFile(index, checked) => {
                if let Some(console) = self.active_console_mut() {
                    if checked {
                        if !console.selected_files.contains(&index) {
                            console.selected_files.push(index);
                        }
                    } else {
                        console.selected_files.retain(|&i| i != index);
                    }
                }
            }
            Message::MarkAllFiles(all) => {
                if let Some(console) = self.active_console_mut() {
                    if all {
                        let count = console.active_catalog().map_or(0, |c| c.files.len());
                        console.selected_files = (0..count).collect();
                    } else {
                        console.selected_files.clear();
                    }
                }
            }
            Message::RequestDeleteFiles(scope) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let Some(slot) = console.active_slot else {
                    return Task::none();
                };
                let files = scope.resolve(console);
                if files.is_empty() {
                    self.status("Select at least one file to delete.", true);
                    return Task::none();
                }
                self.confirm = Some(Confirmation::DeleteFiles {
                    id: console.id,
                    slot,
                    files,
                    all: scope == FileActionScope::All,
                });
            }
            Message::RequestFormatVmu(slot) => {
                if let Some(console) = self.active_console() {
                    self.confirm = Some(Confirmation::FormatVmu {
                        id: console.id,
                        slot,
                    });
                }
            }
            Message::OpenCustomizeVmu(slot) => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                let id = console.id;
                let app = console.slot_info(slot).appearance;
                console.customize_slot = Some(slot);
                console.vmu_view = VmuSubView::Customize;
                console.sync_customize_from_appearance(app);
                return self.fetch_bios_icon_if_needed(id, app.icon_shape);
            }
            Message::VmuShapeChoice(choice) => {
                let mut fetch = None;
                if let Some(console) = self.active_console_mut() {
                    console.customize_shape_choice = Some(choice.clone());
                    let num = choice
                        .strip_prefix('#')
                        .and_then(|rest| rest.split_whitespace().next())
                        .and_then(|s| s.parse::<u8>().ok());
                    if let (Some(shape), Some(app)) = (num, console.customize_appearance.as_mut()) {
                        app.icon_shape = shape;
                        fetch = Some((console.id, shape));
                    }
                }
                if let Some((id, shape)) = fetch {
                    return self.fetch_bios_icon_if_needed(id, shape);
                }
            }
            Message::VmuColorPreset(name) => {
                if let Some(console) = self.active_console_mut() {
                    if let Some(preset) = vmu_icon::COLOR_PRESETS.iter().find(|p| p.name == name) {
                        if let Some(app) = console.customize_appearance.as_mut() {
                            app.use_custom_color = preset.use_custom_color;
                            app.red = preset.red;
                            app.green = preset.green;
                            app.blue = preset.blue;
                            app.alpha = preset.alpha;
                        }
                        console.customize_color_input = if preset.use_custom_color {
                            format!("#{:02X}{:02X}{:02X}", preset.red, preset.green, preset.blue)
                        } else {
                            "default".into()
                        };
                    }
                }
            }
            Message::VmuColorInput(value) => {
                if let Some(console) = self.active_console_mut() {
                    console.customize_color_input = value.clone();
                    if let (Ok(spec), Some(app)) = (
                        vmu_icon::parse_color(&value),
                        console.customize_appearance.as_mut(),
                    ) {
                        match spec {
                            vmu_icon::ColorSpec::Default => {
                                app.use_custom_color = false;
                                app.red = 0;
                                app.green = 0;
                                app.blue = 0;
                                app.alpha = 0;
                            }
                            vmu_icon::ColorSpec::Rgba(r, g, b, a) => {
                                app.use_custom_color = true;
                                app.red = r;
                                app.green = g;
                                app.blue = b;
                                app.alpha = a.unwrap_or(vmu_icon::DEFAULT_ALPHA);
                            }
                        }
                    }
                }
            }
            Message::VmuClearIconData(clear) => {
                if let Some(console) = self.active_console_mut() {
                    console.customize_clear_icondata = clear;
                }
            }
            Message::VmuInvertLcd(invert) => {
                if let Some(console) = self.active_console_mut() {
                    console.vmu_invert_lcd = invert;
                }
            }
            Message::ApplyVmuAppearance => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let Some(slot) = console.customize_slot.or(console.active_slot) else {
                    return Task::none();
                };
                let Some(mut app) = console.customize_appearance else {
                    return Task::none();
                };
                let clear_icondata = console.customize_clear_icondata;
                let color_text = console.customize_color_input.trim().to_owned();
                if !color_text.is_empty() {
                    match vmu_icon::parse_color(&color_text) {
                        Ok(vmu_icon::ColorSpec::Default) => {
                            app.use_custom_color = false;
                            app.red = 0;
                            app.green = 0;
                            app.blue = 0;
                            app.alpha = 0;
                        }
                        Ok(vmu_icon::ColorSpec::Rgba(r, g, b, a)) => {
                            app.use_custom_color = true;
                            app.red = r;
                            app.green = g;
                            app.blue = b;
                            app.alpha = a.unwrap_or(if app.use_custom_color && app.alpha > 0 {
                                app.alpha
                            } else {
                                vmu_icon::DEFAULT_ALPHA
                            });
                        }
                        Err(error) => {
                            self.status(error, true);
                            return Task::none();
                        }
                    }
                }
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                if clear_icondata {
                    if let Some(c) = self.console_by_id_mut(id) {
                        c.cancel_prefetch();
                    }
                }
                return self.work("Saving VMU icon & color…", move || {
                    let updated =
                        vmu_icon::set_appearance(&mut endpoint, slot, &app, clear_icondata)?;
                    let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
                    let catalog = if clear_icondata {
                        vmu_ops::list_rich_with_icons(&mut endpoint, slot).ok()
                    } else {
                        None
                    };
                    Ok(Outcome::AppearanceUpdated {
                        id,
                        slot,
                        message: format!(
                            "{slot}: saved icon #{} ({}) and {}.",
                            updated.icon_shape,
                            updated.shape_name(),
                            updated.color_summary()
                        ),
                        appearance: Some(updated),
                        slots,
                        catalog,
                    })
                });
            }
            Message::BrowseCustomIcon => {
                self.busy = Some("Choosing custom VMU icon image…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose an image (PNG, JPEG, GIF, BMP, WebP, ICO, PPM) or ICONDATA_VMS")
                            .add_filter(
                                "Images & VMU icons",
                                &["png", "jpg", "jpeg", "gif", "bmp", "webp", "ico", "ppm", "pgm", "vms"],
                            )
                            .pick_file()
                            .await
                            .map(|file| file.path().to_owned())
                    },
                    Message::CustomIconChosen,
                );
            }
            Message::CustomIconChosen(path) => {
                self.busy = None;
                let Some(path) = path else {
                    return self.pump_prefetch();
                };
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                let Some(slot) = console.customize_slot.or(console.active_slot) else {
                    return Task::none();
                };
                console.cancel_prefetch();
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                let invert_lcd = console.vmu_invert_lcd;
                return self.work("Converting & uploading custom VMU icon…", move || {
                    let options = vmu_icon::IconOptions {
                        invert_lcd,
                        ..vmu_icon::IconOptions::default()
                    };
                    let icondata = vmu_icon::load_icon_file(&path, &options)?;
                    let message = vmu_icon::push_custom_icon(&mut endpoint, slot, &icondata)?;
                    let appearance = vmu_icon::query_appearance(&mut endpoint, slot).ok();
                    let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
                    let catalog = vmu_ops::list_rich_with_icons(&mut endpoint, slot).ok();
                    Ok(Outcome::AppearanceUpdated {
                        id,
                        slot,
                        message,
                        appearance,
                        slots,
                        catalog,
                    })
                });
            }
            Message::ClearCustomIconNow => {
                let Some(console) = self.active_console_mut() else {
                    return Task::none();
                };
                let Some(slot) = console.customize_slot.or(console.active_slot) else {
                    return Task::none();
                };
                let Some(app) = console.customize_appearance else {
                    return Task::none();
                };
                console.cancel_prefetch();
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Removing ICONDATA_VMS…", move || {
                    let updated = vmu_icon::set_appearance(&mut endpoint, slot, &app, true)?;
                    let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
                    let catalog = vmu_ops::list_rich_with_icons(&mut endpoint, slot).ok();
                    Ok(Outcome::AppearanceUpdated {
                        id,
                        slot,
                        message: format!("{slot}: removed custom ICONDATA_VMS."),
                        appearance: Some(updated),
                        slots,
                        catalog,
                    })
                });
            }

            // ---------- Copy / Move dialog ----------
            Message::OpenTransferDialog { move_files, scope } => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let Some(source_slot) = console.active_slot else {
                    return Task::none();
                };
                let all_files = scope == FileActionScope::All;
                let files = scope.resolve(console);
                if files.is_empty() {
                    self.status(
                        if all_files {
                            "This VMU has no files to copy."
                        } else {
                            "Select at least one file first."
                        },
                        true,
                    );
                    return Task::none();
                }
                let source_other = console
                    .readable_slots()
                    .into_iter()
                    .find(|&s| s != source_slot);
                let (default_target, default_dest) = if let Some(slot) = source_other {
                    (
                        TransferTargetChoice::Connected {
                            id: console.id,
                            label: console.long_label(),
                        },
                        Some(slot),
                    )
                } else if let Some((other_id, other_label, slot)) = self
                    .consoles
                    .iter()
                    .filter(|c| c.id != console.id)
                    .find_map(|c| {
                        c.readable_slots()
                            .into_iter()
                            .next()
                            .map(|slot| (c.id, c.long_label(), slot))
                    })
                {
                    (
                        TransferTargetChoice::Connected {
                            id: other_id,
                            label: other_label,
                        },
                        Some(slot),
                    )
                } else {
                    (
                        TransferTargetChoice::Connected {
                            id: console.id,
                            label: console.long_label(),
                        },
                        None,
                    )
                };
                self.dialog = Some(Dialog::Transfer(TransferDialog::new(
                    console.id,
                    default_target,
                    source_slot,
                    default_dest,
                    files,
                    all_files,
                    move_files,
                )));
                return self.start_transfer_scan();
            }
            Message::TransferScan => return self.start_transfer_scan(),
            Message::TransferPickTarget(choice) => {
                let connected_slots = match &choice {
                    TransferTargetChoice::Connected { id, .. } => {
                        self.console_by_id(*id).map(ConsoleSession::readable_slots)
                    }
                    _ => None,
                };
                let probe_discovered = match &choice {
                    TransferTargetChoice::Discovered(console) => Some(console.endpoint.clone()),
                    _ => None,
                };
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    let same = matches!(
                        &choice,
                        TransferTargetChoice::Connected { id, .. } if *id == dlg.source_id
                    );
                    dlg.target = choice;
                    dlg.error = None;
                    dlg.probed_dest_slots = None;
                    dlg.probing_dest_slots = probe_discovered.is_some();
                    if let Some(readable) = connected_slots {
                        dlg.dest_slot = readable
                            .into_iter()
                            .find(|&s| !same || s != dlg.source_slot);
                    } else if probe_discovered.is_some() {
                        dlg.dest_slot = None;
                    } else {
                        dlg.dest_slot = Some(Slot {
                            controller: 0,
                            number: 1,
                        });
                    }
                }
                if let Some(endpoint) = probe_discovered {
                    let mut ep = endpoint.clone();
                    return Self::work_background(move || {
                        let slots = match vmu_ops::query_slots_info(&mut ep, true) {
                            Ok(arr) => Ok(arr.into_iter().collect()),
                            Err(_) => crate::query_slots(&mut ep, "").map(|present| {
                                present.into_iter().map(SlotInfo::ready_legacy).collect()
                            }),
                        };
                        Ok(Outcome::TransferDestSlots { endpoint, slots })
                    });
                }
            }
            Message::TransferManualTransport(t) => {
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    dlg.manual_transport = t;
                    dlg.error = None;
                }
            }
            Message::TransferHostInput(v) => {
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    dlg.host = v;
                    dlg.error = None;
                }
            }
            Message::TransferPortInput(v) => {
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    if v.bytes().all(|b| b.is_ascii_digit()) && v.len() <= 5 {
                        dlg.port = v;
                    }
                }
            }
            Message::TransferSerialInput(v) => {
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    dlg.serial_device = v;
                    dlg.error = None;
                }
            }
            Message::TransferPickDestSlot(slot) => {
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    dlg.dest_slot = Some(slot);
                    dlg.error = None;
                }
            }
            Message::TransferToggleReplace(replace) => {
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    dlg.replace = replace;
                }
            }
            Message::TransferSubmit => {
                let Some(Dialog::Transfer(dlg)) = &self.dialog else {
                    return Task::none();
                };
                let Some(src_console) = self.console_by_id(dlg.source_id) else {
                    return Task::none();
                };
                let src_id = dlg.source_id;
                let src_slot = dlg.source_slot;
                let Some(dst_slot) = dlg.dest_slot else {
                    if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                        dlg.error = Some("No destination VMU slot available.".into());
                    }
                    return Task::none();
                };
                let files = dlg.files.clone();
                let all_files = dlg.all_files;
                let move_files = dlg.move_files;
                let replace = dlg.replace;
                let mut src_ep = src_console.endpoint.clone();

                let dest_spec: Result<(Option<ConsoleId>, Option<Endpoint>), String> =
                    match &dlg.target {
                        TransferTargetChoice::Connected { id, .. } if *id == src_id => {
                            if dst_slot == src_slot {
                                Err("Choose a different destination VMU slot.".into())
                            } else {
                                Ok((Some(src_id), None))
                            }
                        }
                        TransferTargetChoice::Connected { id, .. } => self
                            .console_by_id(*id)
                            .map(|c| (Some(*id), Some(c.endpoint.clone())))
                            .ok_or_else(|| "Destination console is no longer connected.".to_owned()),
                        TransferTargetChoice::Discovered(console) => {
                            Ok((None, Some(console.endpoint.clone())))
                        }
                        TransferTargetChoice::Manual => {
                            dlg.manual_endpoint().map(|ep| (None, Some(ep)))
                        }
                    };
                let (dest_id, dest_ep) = match dest_spec {
                    Ok(pair) => pair,
                    Err(error) => {
                        if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                            dlg.error = Some(error);
                        }
                        return Task::none();
                    }
                };
                if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                    dlg.busy = true;
                    dlg.error = None;
                }
                self.status(
                    if move_files {
                        "Moving VMU files…"
                    } else {
                        "Copying VMU files…"
                    },
                    false,
                );
                if let Some(c) = self.console_by_id_mut(src_id) {
                    c.cancel_prefetch();
                }
                if let Some(did) = dest_id.filter(|&d| d != src_id) {
                    if let Some(c) = self.console_by_id_mut(did) {
                        c.cancel_prefetch();
                    }
                }
                return Self::work_background(move || {
                    let mut dest_refresh = None;
                    let mut catalogs = Vec::new();
                    let message = if let Some(mut dst_ep) = dest_ep {
                        let msg = vmu_ops::transfer_cross_console(
                            &mut src_ep,
                            src_slot,
                            &mut dst_ep,
                            dst_slot,
                            &files,
                            move_files,
                            replace,
                        )?;
                        if let Some(did) = dest_id.filter(|&d| d != src_id) {
                            if let Ok(dslots) = vmu_ops::query_slots_info(&mut dst_ep, true) {
                                let dcat = vmu_ops::list_rich_with_icons(&mut dst_ep, dst_slot)
                                    .ok()
                                    .map(|c| (dst_slot, c));
                                dest_refresh = Some((did, dslots, dcat));
                            }
                        }
                        if move_files {
                            if let Ok(cat) = vmu_ops::list_rich_with_icons(&mut src_ep, src_slot) {
                                catalogs.push((src_slot, cat));
                            }
                        }
                        msg
                    } else {
                        let names: Vec<[u8; 12]> = files.iter().map(|f| f.raw_name).collect();
                        let op = if move_files {
                            ManageOp::Move
                        } else {
                            ManageOp::Copy
                        };
                        let msg = vmu_ops::manage_same_console(
                            &mut src_ep,
                            src_slot,
                            Some(dst_slot),
                            op,
                            &names,
                            all_files,
                            replace,
                        )?;
                        if move_files || dst_slot == src_slot {
                            if let Ok(cat) = vmu_ops::list_rich_with_icons(&mut src_ep, src_slot) {
                                catalogs.push((src_slot, cat));
                            }
                        }
                        if dst_slot != src_slot {
                            if let Ok(cat) = vmu_ops::list_rich_with_icons(&mut src_ep, dst_slot) {
                                catalogs.push((dst_slot, cat));
                            }
                        }
                        msg
                    };
                    let slots = vmu_ops::query_slots_info(&mut src_ep, true).ok();
                    Ok(Outcome::VmuMutated {
                        id: src_id,
                        message,
                        slots,
                        catalogs,
                        dest_refresh,
                    })
                });
            }

            // ---------- Upload / Download .vms ----------
            Message::MarkBatchSlot(slot, checked) => {
                if let Some(console) = self.active_console_mut() {
                    if checked {
                        if !console.batch_slots.contains(&slot) {
                            console.batch_slots.push(slot);
                        }
                    } else {
                        console.batch_slots.retain(|&s| s != slot);
                    }
                }
            }
            Message::BrowseUploads => {
                self.busy = Some("Choosing VMS files…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose VMS files to upload")
                            .add_filter("Dreamcast VMS", &["vms"])
                            .pick_files()
                            .await
                            .map(|files| files.into_iter().map(|f| f.path().to_owned()).collect())
                            .unwrap_or_default()
                    },
                    Message::UploadsChosen,
                );
            }
            Message::UploadsChosen(paths) => {
                self.busy = None;
                if let Some(console) = self.active_console_mut() {
                    let default_slot = console.active_slot;
                    for path in paths {
                        if console.uploads.len() >= MAX_VMUS {
                            break;
                        }
                        console.uploads.push(Upload {
                            path,
                            slot: default_slot,
                        });
                    }
                    if console.uploads.len() > 1 {
                        console.upload_name.clear();
                    }
                }
            }
            Message::UploadSlot(index, slot) => {
                if let Some(console) = self.active_console_mut() {
                    if let Some(upload) = console.uploads.get_mut(index) {
                        upload.slot = Some(slot);
                    }
                }
            }
            Message::RemoveUpload(index) => {
                if let Some(console) = self.active_console_mut() {
                    if index < console.uploads.len() {
                        console.uploads.remove(index);
                    }
                }
            }
            Message::UploadData(data) => {
                if let Some(console) = self.active_console_mut() {
                    console.upload_data = data;
                }
            }
            Message::UploadReplace(replace) => {
                if let Some(console) = self.active_console_mut() {
                    console.upload_replace = replace;
                }
            }
            Message::UploadName(name) => {
                if let Some(console) = self.active_console_mut() {
                    console.upload_name = name;
                }
            }
            Message::UploadRun => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                if console.uploads.is_empty() {
                    return Task::none();
                }
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                let active_slot = console.active_slot;
                let uploads = console.uploads.clone();
                let data = console.upload_data;
                let replace = console.upload_replace;
                let name = (uploads.len() == 1 && !console.upload_name.trim().is_empty())
                    .then(|| console.upload_name.trim().to_owned());
                let available: Vec<Slot> = if console.batch_slots.is_empty() {
                    console.readable_slots()
                } else {
                    console.batch_slots.clone()
                };
                let mut targets = Vec::with_capacity(uploads.len());
                let mut used = Vec::new();
                for upload in &uploads {
                    let chosen = upload
                        .slot
                        .or(active_slot)
                        .or_else(|| available.iter().copied().find(|s| !used.contains(s)));
                    let Some(slot) = chosen else {
                        self.status("Assign a readable VMU slot to every staged upload.", true);
                        return Task::none();
                    };
                    if uploads.len() > 1 && used.contains(&slot) && active_slot.is_none() {
                        self.status(format!("Multiple uploads target {slot}."), true);
                        return Task::none();
                    }
                    used.push(slot);
                    targets.push(slot);
                }
                if let Some(c) = self.console_by_id_mut(id) {
                    c.cancel_prefetch();
                }
                return self.work("Uploading VMS file(s)…", move || {
                    let mut remaining = Vec::new();
                    let mut touched = Vec::new();
                    let mut last_error = None;
                    let mut ok_count = 0usize;
                    for (upload, slot) in uploads.into_iter().zip(targets) {
                        match desktop::push(
                            &endpoint,
                            slot,
                            &upload.path,
                            data,
                            replace,
                            name.as_deref(),
                        ) {
                            Ok(_) => {
                                ok_count += 1;
                                if !touched.contains(&slot) {
                                    touched.push(slot);
                                }
                            }
                            Err(err) => {
                                last_error = Some(format!("{slot}: {err}"));
                                remaining.push(upload);
                            }
                        }
                    }
                    let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
                    let mut catalogs = Vec::new();
                    for slot in touched {
                        if let Ok(cat) = vmu_ops::list_rich_with_icons(&mut endpoint, slot) {
                            catalogs.push((slot, cat));
                        }
                    }
                    let message = if remaining.is_empty() {
                        format!("Uploaded {ok_count} VMS file(s).")
                    } else {
                        format!(
                            "Uploaded {ok_count}, {} failed ({}).",
                            remaining.len(),
                            last_error.unwrap_or_default()
                        )
                    };
                    Ok(Outcome::Uploaded {
                        id,
                        message,
                        remaining,
                        slots,
                        catalogs,
                    })
                });
            }
            Message::DownloadFiles(scope) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let Some(slot) = console.active_slot else {
                    return Task::none();
                };
                let files = scope.resolve(console);
                if files.is_empty() {
                    return Task::none();
                }
                let multiple = files.len() > 1;
                let default_name = (!multiple).then(|| crate::files::default_output(&files[0].raw_name));
                let target = DownloadTarget::Files { slot, files };
                self.busy = Some("Choosing download destination…");
                return Task::perform(
                    async move {
                        let path = if multiple {
                            rfd::AsyncFileDialog::new()
                                .set_title("Choose folder for downloaded VMS files")
                                .pick_folder()
                                .await
                                .map(|f| f.path().to_owned())
                        } else {
                            let mut dlg = rfd::AsyncFileDialog::new()
                                .set_title("Save VMS file")
                                .add_filter("Dreamcast VMS", &["vms"]);
                            if let Some(name) = default_name {
                                dlg = dlg.set_file_name(name.to_string_lossy());
                            }
                            dlg.save_file().await.map(|f| f.path().to_owned())
                        };
                        (path, target)
                    },
                    |(path, target)| Message::DownloadChosen { path, target },
                );
            }
            Message::DownloadInstalled => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let slots: Vec<Slot> = if console.vmu_view == VmuSubView::Grid && console.batch_slots.len() > 1 {
                    console.batch_slots.clone()
                } else if let Some(slot) = console.active_slot.or_else(|| console.batch_slots.first().copied()) {
                    vec![slot]
                } else {
                    return Task::none();
                };
                let multiple = slots.len() > 1;
                let target = DownloadTarget::Installed { slots };
                self.busy = Some("Choosing download destination…");
                return Task::perform(
                    async move {
                        let path = if multiple {
                            rfd::AsyncFileDialog::new()
                                .set_title("Choose folder for installed VMU games")
                                .pick_folder()
                                .await
                                .map(|f| f.path().to_owned())
                        } else {
                            rfd::AsyncFileDialog::new()
                                .set_title("Save installed VMU game")
                                .add_filter("Dreamcast VMS", &["vms"])
                                .set_file_name("GAME.vms")
                                .save_file()
                                .await
                                .map(|f| f.path().to_owned())
                        };
                        (path, target)
                    },
                    |(path, target)| Message::DownloadChosen { path, target },
                );
            }
            Message::DownloadChosen { path, target } => {
                self.busy = None;
                let Some(path) = path else {
                    return self.pump_prefetch();
                };
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let endpoint = console.endpoint.clone();
                match target {
                    DownloadTarget::Installed { slots } => {
                        let multiple = slots.len() > 1;
                        return self.work("Downloading installed VMU game(s)…", move || {
                            let mut saved = 0usize;
                            for slot in slots {
                                let dest = if multiple {
                                    path.join(format!("{slot}_GAME.vms"))
                                } else {
                                    path.clone()
                                };
                                desktop::pull(&endpoint, slot, None, &dest)?;
                                saved += 1;
                            }
                            Ok(Outcome::Downloaded(format!(
                                "Downloaded {saved} installed VMU game(s)."
                            )))
                        });
                    }
                    DownloadTarget::Files { slot, files } => {
                        if files.is_empty() {
                            return Task::none();
                        }
                        let multiple = files.len() > 1;
                        return self.work("Downloading VMS file(s)…", move || {
                            for file in &files {
                                let dest = if multiple {
                                    path.join(crate::files::default_output(&file.raw_name))
                                } else {
                                    path.clone()
                                };
                                desktop::pull(&endpoint, slot, Some(file.raw_name), &dest)?;
                            }
                            let msg = if files.len() == 1 {
                                format!("Downloaded {} from {slot}.", files[0].display_name)
                            } else {
                                format!("Downloaded {} files from {slot}.", files.len())
                            };
                            Ok(Outcome::Downloaded(msg))
                        });
                    }
                }
            }

            // ---------- Games tab ----------
            Message::RefreshGames => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let endpoint = console.endpoint.clone();
                return self.work("Loading Dreamcast game catalog…", move || {
                    desktop::games(&endpoint).map(|games| Outcome::Games { id, games })
                });
            }
            Message::SelectRemoteGame(index) => {
                let Some(id) = self.active_console().map(|c| c.id) else {
                    return Task::none();
                };
                if let Some(console) = self.console_by_id_mut(id) {
                    if let Some(game) = console.games.get(index) {
                        console.selected_game = Some(index);
                        console.selected_disc = 0;
                        console.launch_vga_override = None;
                        console.launch_fast_boot_override = None;
                        console.game_slot_input = game.slot.to_string();
                    }
                }
                return self.fetch_remote_cover(id, index, false);
            }
            Message::SelectRemoteDisc(disc_index) => {
                if let Some(console) = self.active_console_mut() {
                    if let Some(game) = console
                        .selected_game
                        .and_then(|idx| console.games.get(idx))
                    {
                        if let Some(disc) = game.discs.get(disc_index) {
                            console.selected_disc = disc_index;
                            console.game_slot_input = disc.slot.to_string();
                        }
                    }
                }
            }
            Message::LoadRemoteCover(index) => {
                if let Some(id) = self.active_console().map(|c| c.id) {
                    return self.fetch_remote_cover(id, index, true);
                }
            }
            Message::GameCoverFetched {
                id,
                game_index,
                result,
            } => {
                if let Some(console) = self.console_by_id_mut(id) {
                    if console.game_cover_loading == Some(game_index) {
                        console.game_cover_loading = None;
                    }
                    match result {
                        Ok(img) => {
                            console.game_covers.insert(game_index, img);
                            console.game_cover_failed.remove(&game_index);
                        }
                        Err(_) => {
                            console.game_cover_failed.insert(game_index);
                        }
                    }
                }
            }
            Message::GameSearch(search) => {
                if let Some(console) = self.active_console_mut() {
                    console.game_search = search;
                }
            }
            Message::GameFilter(filter) => {
                if let Some(console) = self.active_console_mut() {
                    console.game_filter = filter;
                }
            }
            Message::GameSort(sort) => {
                if let Some(console) = self.active_console_mut() {
                    console.game_sort = sort;
                }
            }
            Message::LaunchVgaOverride(choice) => {
                if let Some(console) = self.active_console_mut() {
                    console.launch_vga_override = choice.to_option();
                }
            }
            Message::LaunchFastBootOverride(choice) => {
                if let Some(console) = self.active_console_mut() {
                    console.launch_fast_boot_override = choice.to_option();
                }
            }
            Message::GameSlotInput(slot) => {
                if let Some(console) = self.active_console_mut() {
                    if slot.bytes().all(|b| b.is_ascii_digit()) && slot.len() <= 4 {
                        console.game_slot_input = slot;
                    }
                }
            }
            Message::RequestLaunchGame => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                match console.game_slot_input.parse::<u16>() {
                    Ok(slot @ 1..=9999) => {
                        self.confirm = Some(Confirmation::LaunchGame {
                            id: console.id,
                            slot,
                            vga_override: None,
                            fast_boot_override: None,
                        });
                    }
                    _ => self.status("Enter a GDEMU slot from 1 through 9999.", true),
                }
            }
            Message::RequestLaunchSlot(slot) => {
                if let Some(console) = self.active_console() {
                    if (1..=9999).contains(&slot) {
                        self.confirm = Some(Confirmation::LaunchGame {
                            id: console.id,
                            slot,
                            vga_override: console.launch_vga_override,
                            fast_boot_override: console.launch_fast_boot_override,
                        });
                    }
                }
            }

            // ---------- System tab ----------
            Message::ConsoleNameInput(value) => {
                if let Some(console) = self.active_console_mut() {
                    if value.len() <= system::MAX_NAME_LEN {
                        console.name_input = value;
                    }
                }
            }
            Message::ApplyConsoleName => {
                if !self.ready() {
                    return Task::none();
                }
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let value = match system::validate_console_name(&console.name_input) {
                    Ok(v) => v,
                    Err(error) => {
                        self.status(error, true);
                        return Task::none();
                    }
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving console name…", move || {
                    let state = system::set_name(&mut endpoint, &value)?;
                    let message = if value.is_empty() {
                        "Console name cleared.".into()
                    } else {
                        format!("Console name set to {value}.")
                    };
                    Ok(Outcome::SystemUpdated { id, state, message })
                });
            }
            Message::ClearConsoleName => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Clearing console name…", move || {
                    let state = system::set_name(&mut endpoint, "")?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: "Console name cleared.".into(),
                    })
                });
            }
            Message::HostnameInput(value) => {
                if let Some(console) = self.active_console_mut() {
                    if value.len() <= system::MAX_HOSTNAME_LEN {
                        console.hostname_input = value;
                    }
                }
            }
            Message::ApplyHostname => {
                if !self.ready() {
                    return Task::none();
                }
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let value = match system::validate_hostname(&console.hostname_input) {
                    Ok(v) => v,
                    Err(error) => {
                        self.status(error, true);
                        return Task::none();
                    }
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving hostname…", move || {
                    let state = system::set_hostname(&mut endpoint, &value)?;
                    let message = if value.is_empty() {
                        "Hostname cleared.".into()
                    } else {
                        format!("Hostname set to {value}.")
                    };
                    Ok(Outcome::SystemUpdated { id, state, message })
                });
            }
            Message::ClearHostname => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Clearing hostname…", move || {
                    let state = system::set_hostname(&mut endpoint, "")?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: "Hostname cleared.".into(),
                    })
                });
            }
            Message::SetClockNtp(enabled) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Updating clock sync mode…", move || {
                    let state = system::set_ntp(&mut endpoint, enabled)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: if enabled {
                            "Clock sync set to NTP.".into()
                        } else {
                            "Clock sync set to Manual.".into()
                        },
                    })
                });
            }
            Message::ClockInput(value) => {
                if let Some(console) = self.active_console_mut() {
                    console.clock_input = value;
                }
            }
            Message::ApplyManualClock => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let dt = match LocalDateTime::parse(&console.clock_input) {
                    Ok(dt) => dt,
                    Err(error) => {
                        self.status(error, true);
                        return Task::none();
                    }
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Setting Dreamcast clock…", move || {
                    let state = system::set_manual_clock(&mut endpoint, dt)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: format!("Set Dreamcast clock to {dt} (manual mode)."),
                    })
                });
            }
            Message::SyncClockToComputer => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let dt = match LocalDateTime::host_local_now() {
                    Ok(dt) => dt,
                    Err(error) => {
                        self.status(error, true);
                        return Task::none();
                    }
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Syncing Dreamcast clock to this computer…", move || {
                    let state = system::set_manual_clock(&mut endpoint, dt)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: format!("Set Dreamcast clock to {dt} (manual mode)."),
                    })
                });
            }
            Message::TimeZoneSearch(search) => {
                if let Some(console) = self.active_console_mut() {
                    console.timezone_search = search;
                }
            }
            Message::ChooseTimeZone(zone) => {
                if let Some(console) = self.active_console_mut() {
                    console.timezone_choice = Some(zone);
                }
            }
            Message::ApplyTimeZone => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let Some(zone) = console.timezone_choice.clone() else {
                    return Task::none();
                };
                let id = console.id;
                let has_syst = console.system.is_some();
                let mut endpoint = console.endpoint.clone();
                return self.work("Setting Dreamcast time zone…", move || {
                    let applied_name = timezone::receiver_zone(&mut endpoint, Some(&zone))?;
                    if has_syst {
                        if let Ok(state) = system::query(&mut endpoint) {
                            return Ok(Outcome::SystemUpdated {
                                id,
                                state,
                                message: format!("Set time zone to {applied_name}."),
                            });
                        }
                    }
                    let checkpoint = timezone::receiver_checkpoint(&mut endpoint, None).ok();
                    Ok(Outcome::LegacyTimeZone {
                        id,
                        name: applied_name,
                        applied: true,
                        checkpoint,
                    })
                });
            }
            Message::TimeZoneOffset(value) => {
                if let Some(console) = self.active_console_mut() {
                    console.timezone_offset = value;
                }
            }
            Message::ApplyTimeZoneOffset => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let offset = match timezone::parse_offset(&console.timezone_offset) {
                    Ok(offset) => offset,
                    Err(error) => {
                        self.status(error, true);
                        return Task::none();
                    }
                };
                let id = console.id;
                let has_syst = console.system.is_some();
                let mut endpoint = console.endpoint.clone();
                return self.work("Setting fixed UTC offset…", move || {
                    let applied_name = timezone::receiver_zone(&mut endpoint, Some(&offset))?;
                    if has_syst {
                        if let Ok(state) = system::query(&mut endpoint) {
                            return Ok(Outcome::SystemUpdated {
                                id,
                                state,
                                message: format!("Set time zone to {applied_name}."),
                            });
                        }
                    }
                    let checkpoint = timezone::receiver_checkpoint(&mut endpoint, None).ok();
                    Ok(Outcome::LegacyTimeZone {
                        id,
                        name: applied_name,
                        applied: true,
                        checkpoint,
                    })
                });
            }
            Message::SetCheckpoint(enabled) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let has_syst = console.system.is_some();
                let mut endpoint = console.endpoint.clone();
                return self.work("Updating BIOS clock checkpoint setting…", move || {
                    let actual = timezone::receiver_checkpoint(&mut endpoint, Some(enabled))?;
                    let message = if actual {
                        "BIOS clock checkpoint updates enabled."
                    } else {
                        "BIOS clock checkpoint updates disabled."
                    };
                    if has_syst {
                        if let Ok(state) = system::query(&mut endpoint) {
                            return Ok(Outcome::SystemUpdated {
                                id,
                                state,
                                message: message.into(),
                            });
                        }
                    }
                    Ok(Outcome::LegacyCheckpoint {
                        id,
                        enabled: actual,
                    })
                });
            }
            Message::SetBiosLanguage(language) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving BIOS language…", move || {
                    let state = system::set_language(&mut endpoint, language)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: format!("BIOS language set to {language}."),
                    })
                });
            }
            Message::SetBiosAudio(stereo) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving BIOS audio output…", move || {
                    let state = system::set_audio(&mut endpoint, stereo)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: if stereo {
                            "BIOS audio output set to Stereo.".into()
                        } else {
                            "BIOS audio output set to Mono.".into()
                        },
                    })
                });
            }
            Message::SetBiosAutostart(autostart) => {
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving BIOS auto start…", move || {
                    let state = system::set_autostart(&mut endpoint, autostart)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: if autostart {
                            "BIOS auto start enabled.".into()
                        } else {
                            "BIOS auto start disabled.".into()
                        },
                    })
                });
            }
            Message::SetForceVga(enabled) => {
                if !self.ready() {
                    return Task::none();
                }
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving Force VGA setting…", move || {
                    let state = system::set_force_vga(&mut endpoint, enabled)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: if enabled {
                            "Force VGA enabled for non-VGA discs.".into()
                        } else {
                            "Force VGA disabled.".into()
                        },
                    })
                });
            }
            Message::SetFastBoot(enabled) => {
                if !self.ready() {
                    return Task::none();
                }
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving Fast boot setting…", move || {
                    let state = system::set_fast_boot(&mut endpoint, enabled)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: if enabled {
                            "Fast boot enabled (skip BIOS swirl & license screen).".into()
                        } else {
                            "Fast boot disabled (using retail BIOS).".into()
                        },
                    })
                });
            }
            Message::SetGamesView(layout) => {
                if !self.ready() {
                    return Task::none();
                }
                let Some(console) = self.active_console() else {
                    return Task::none();
                };
                let id = console.id;
                let mut endpoint = console.endpoint.clone();
                return self.work("Saving default Dreamcast games view…", move || {
                    let state = system::set_games_view(&mut endpoint, layout)?;
                    Ok(Outcome::SystemUpdated {
                        id,
                        state,
                        message: format!("Default Dreamcast games view set to {layout}."),
                    })
                });
            }
            Message::RequestExitBios => {
                if let Some(console) = self.active_console() {
                    self.confirm = Some(Confirmation::ExitBios(console.id));
                }
            }

            // ---------- SD Card tab ----------
            Message::BrowseCard => {
                if self.dirty {
                    self.confirm = Some(Confirmation::OpenCard);
                    return Task::none();
                }
                return self.browse_card();
            }
            Message::CardChosen(path) => {
                self.busy = None;
                if let Some(path) = path {
                    return self.work("Reading GDEMU SD card…", move || {
                        Card::scan(&path).map(Outcome::OpenedCard)
                    });
                }
            }
            Message::ImportGames => {
                self.busy = Some("Choosing Dreamcast disc images…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose Dreamcast disc images or folders")
                            .add_filter("Dreamcast disc images", &["gdi", "cdi", "cue"])
                            .pick_files()
                            .await
                            .map(|files| files.into_iter().map(|f| f.path().to_owned()).collect())
                            .unwrap_or_default()
                    },
                    Message::ImagesChosen,
                );
            }
            Message::ImagesChosen(paths) => {
                self.busy = None;
                if let Some(mut card) = self.card.clone().filter(|_| !paths.is_empty()) {
                    return self.work("Reading game images…", move || {
                        card.import(&paths)?;
                        Ok(Outcome::ImportedCard(card))
                    });
                }
            }
            Message::SelectCardGame(index) => self.select_card_game(Some(index)),
            Message::CardSearch(search) => self.card_search = search,
            Message::CardFilter(filter) => self.card_filter = filter,
            Message::SortCardGames(sort) => {
                if !self.ready() {
                    return Task::none();
                }
                if let Some(card) = &mut self.card {
                    if card.games.len() > 1 {
                        let selected_slot = self
                            .card_game
                            .and_then(|idx| card.games.get(idx))
                            .map(|g| g.first_slot());
                        card.games.sort_by(|a, b| {
                            compare_game_meta(
                                sort,
                                a.first_slot(),
                                &a.title,
                                a.release_date.as_deref(),
                                a.region.as_deref(),
                                a.vga,
                                b.first_slot(),
                                &b.title,
                                b.release_date.as_deref(),
                                b.region.as_deref(),
                                b.vga,
                            )
                        });
                        let next = selected_slot.and_then(|slot| {
                            card.games.iter().position(|g| g.first_slot() == slot)
                        });
                        self.select_card_game(next);
                        self.dirty = true;
                        self.status(
                            format!("Reordered library ({sort}). Save the SD card to apply."),
                            false,
                        );
                    }
                }
            }
            Message::ChangeCardForceVga(choice) => {
                if let Some(game) = self
                    .card
                    .as_mut()
                    .and_then(|card| card.games.get_mut(self.card_game?))
                {
                    game.force_vga = choice.to_option();
                    self.dirty = true;
                }
            }
            Message::ChangeCardFastBoot(choice) => {
                if let Some(game) = self
                    .card
                    .as_mut()
                    .and_then(|card| card.games.get_mut(self.card_game?))
                {
                    game.fast_boot = choice.to_option();
                    self.dirty = true;
                }
            }
            Message::GroupMultiDisc => {
                if let Some(card) = &mut self.card {
                    let count = card.auto_group_multidisc();
                    if count > 0 {
                        let next = (!card.games.is_empty()).then_some(0);
                        self.select_card_game(next);
                        self.dirty = true;
                        self.status(
                            format!("Grouped {count} multi-disc game(s). Save the SD card to apply."),
                            false,
                        );
                    } else {
                        self.status("No ungrouped multi-disc games found.", false);
                    }
                }
            }
            Message::MergeGameWith(delta) => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    if let Some(other) = index
                        .checked_add_signed(delta)
                        .filter(|&o| o < card.games.len())
                    {
                        match card.merge_games(index, other) {
                            Ok(new_idx) => {
                                self.select_card_game(Some(new_idx));
                                self.dirty = true;
                                self.status("Merged discs into one multi-disc game.", false);
                            }
                            Err(err) => self.status(err, true),
                        }
                    }
                }
            }
            Message::UngroupCardGame => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    match card.ungroup_game(index) {
                        Ok(count) if count > 1 => {
                            self.select_card_game(Some(index));
                            self.dirty = true;
                            self.status(format!("Split into {count} separate entries."), false);
                        }
                        Ok(_) => {}
                        Err(err) => self.status(err, true),
                    }
                }
            }
            Message::MoveCardDisc(disc_idx, delta) => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    if let Err(err) = card.move_disc(index, disc_idx, delta) {
                        self.status(err, true);
                    } else {
                        self.dirty = true;
                    }
                }
            }
            Message::RemoveCardDisc(disc_idx) => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    match card.remove_disc(index, disc_idx) {
                        Ok(removed_game) => {
                            if removed_game {
                                let next = (!card.games.is_empty())
                                    .then(|| index.min(card.games.len() - 1));
                                self.select_card_game(next);
                            }
                            self.dirty = true;
                        }
                        Err(err) => self.status(err, true),
                    }
                }
            }
            Message::ReplaceCardDisc(disc_index) => {
                if let Some(game_index) = self.card_game {
                    self.busy = Some("Choosing replacement disc image…");
                    return Task::perform(
                        async move {
                            let path = rfd::AsyncFileDialog::new()
                                .set_title("Choose replacement Dreamcast disc image")
                                .add_filter("Dreamcast disc images", &["gdi", "cdi"])
                                .pick_file()
                                .await
                                .map(|file| file.path().to_owned());
                            Message::ReplaceDiscChosen {
                                game_index,
                                disc_index,
                                path,
                            }
                        },
                        |msg| msg,
                    );
                }
            }
            Message::ReplaceDiscChosen {
                game_index,
                disc_index,
                path,
            } => {
                self.busy = None;
                if let (Some(mut card), Some(path)) = (self.card.clone(), path) {
                    return self.work("Reading replacement disc image…", move || {
                        card.replace_disc(game_index, disc_index, &path)?;
                        let file_name = path
                            .file_name()
                            .and_then(|n| n.to_str())
                            .unwrap_or("new image");
                        let message = if let Some(game) = card.games.get(game_index) {
                            if game.is_multidisc() {
                                let disc_label = game
                                    .discs
                                    .get(disc_index)
                                    .map(|d| {
                                        if d.label.trim().is_empty() {
                                            format!("Disc {}", disc_index + 1)
                                        } else {
                                            d.label.trim().to_string()
                                        }
                                    })
                                    .unwrap_or_else(|| format!("Disc {}", disc_index + 1));
                                format!(
                                    "Staged {file_name} to replace {} ({disc_label}). Save the SD card to apply.",
                                    game.title
                                )
                            } else {
                                format!(
                                    "Staged {file_name} to replace {}. Save the SD card to apply.",
                                    game.title
                                )
                            }
                        } else {
                            format!("Staged {file_name}. Save the SD card to apply.")
                        };
                        Ok(Outcome::ReplacedCardDisc {
                            card,
                            game_index,
                            message,
                        })
                    });
                }
            }
            Message::ChangeDiscLabel(disc_idx, label) => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    card.set_disc_label(index, disc_idx, label);
                    self.dirty = true;
                }
            }
            Message::ExtractDiscCovers => {
                if let Some(mut card) = self.card.clone() {
                    return self.work("Extracting 0GDTEX.PVR covers from disc images…", move || {
                        let count = card.extract_missing_covers_from_discs();
                        let message = if count > 0 {
                            format!("Extracted {count} cover(s) from disc images.")
                        } else {
                            "No additional 0GDTEX.PVR covers found on discs.".into()
                        };
                        Ok(Outcome::CardCoversUpdated {
                            card,
                            message,
                            changed: count > 0,
                        })
                    });
                }
            }
            Message::ImportCoversBoxDat => {
                self.busy = Some("Choosing openMenu BOX.DAT / ICON.DAT…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose openMenu BOX.DAT or ICON.DAT")
                            .add_filter("openMenu artwork pack", &["dat", "DAT"])
                            .pick_file()
                            .await
                            .map(|file| file.path().to_owned())
                    },
                    Message::BoxDatChosen,
                );
            }
            Message::BoxDatChosen(path) => {
                self.busy = None;
                if let (Some(mut card), Some(path)) = (self.card.clone(), path) {
                    return self.work("Importing covers from BOX.DAT…", move || {
                        let count = card.import_covers_from_box_dat(&path)?;
                        let message = if count > 0 {
                            format!("Matched {count} cover(s) from {}.", path.display())
                        } else {
                            "No games matched product IDs in that BOX.DAT file.".into()
                        };
                        Ok(Outcome::CardCoversUpdated {
                            card,
                            message,
                            changed: count > 0,
                        })
                    });
                }
            }
            Message::ImportCoversFolder => {
                self.busy = Some("Choosing cover art folder…");
                return Task::perform(
                    async {
                        rfd::AsyncFileDialog::new()
                            .set_title("Choose folder of cover art images")
                            .pick_folder()
                            .await
                            .map(|dir| dir.path().to_owned())
                    },
                    Message::CoverFolderChosen,
                );
            }
            Message::CoverFolderChosen(path) => {
                self.busy = None;
                if let (Some(mut card), Some(path)) = (self.card.clone(), path) {
                    return self.work("Matching cover images from folder…", move || {
                        let count = card.import_covers_from_folder(&path)?;
                        let message = if count > 0 {
                            format!("Matched {count} cover(s) from {}.", path.display())
                        } else {
                            "No cover files matched game product IDs or titles in that folder."
                                .into()
                        };
                        Ok(Outcome::CardCoversUpdated {
                            card,
                            message,
                            changed: count > 0,
                        })
                    });
                }
            }
            Message::BrowseGameCover => {
                if self.card_game.is_some() {
                    self.busy = Some("Choosing game cover image…");
                    return Task::perform(
                        async {
                            rfd::AsyncFileDialog::new()
                                .set_title("Choose cover art image")
                                .add_filter(
                                    "Images",
                                    &["png", "jpg", "jpeg", "gif", "bmp", "webp", "pvr"],
                                )
                                .pick_file()
                                .await
                                .map(|file| file.path().to_owned())
                        },
                        Message::GameCoverChosen,
                    );
                }
            }
            Message::GameCoverChosen(path) => {
                self.busy = None;
                if let (Some(card), Some(index), Some(path)) =
                    (&mut self.card, self.card_game, path)
                {
                    match card.set_cover_from_file(index, &path) {
                        Ok(()) => {
                            self.dirty = true;
                            self.status("Updated cover art for selected game.", false);
                        }
                        Err(err) => self.status(err, true),
                    }
                }
            }
            Message::ExtractGameCover => {
                if let (Some(mut card), Some(index)) = (self.card.clone(), self.card_game) {
                    return self.work("Extracting 0GDTEX.PVR from disc…", move || {
                        let found = card.extract_cover_for_game(index)?;
                        let message = if found {
                            "Extracted cover art from disc image (0GDTEX.PVR).".into()
                        } else {
                            "No 0GDTEX.PVR texture found on this game's disc image(s).".into()
                        };
                        Ok(Outcome::CardCoversUpdated {
                            card,
                            message,
                            changed: found,
                        })
                    });
                }
            }
            Message::ClearGameCover => {
                if let (Some(card), Some(index)) = (&mut self.card, self.card_game) {
                    card.clear_cover(index);
                    self.dirty = true;
                    self.status("Removed cover art from selected game.", false);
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
            Message::RequestRemoveCardGame => {
                if let Some(index) = self.card_game {
                    self.confirm = Some(Confirmation::RemoveCardGame(index));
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
            Message::RequestSaveCard => self.confirm = Some(Confirmation::SaveCard),

            // ---------- Confirmations ----------
            Message::Accept => match self.confirm.take() {
                Some(Confirmation::RemoveCardGame(index)) => {
                    if let Some(card) = &mut self.card {
                        card.games.remove(index);
                        let next =
                            (!card.games.is_empty()).then(|| index.min(card.games.len() - 1));
                        self.select_card_game(next);
                        self.dirty = true;
                    }
                }
                Some(Confirmation::SaveCard) => {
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
                Some(Confirmation::LaunchGame {
                    id,
                    slot,
                    vga_override,
                    fast_boot_override,
                }) => {
                    if let Some(console) = self.console_by_id_mut(id) {
                        console.cancel_prefetch();
                        let endpoint = console.endpoint.clone();
                        return self.work("Preparing the selected Dreamcast game…", move || {
                            desktop::launch_with_options(
                                &endpoint,
                                slot,
                                vga_override,
                                fast_boot_override,
                            )
                            .map(|message| Outcome::Launched { id, slot, message })
                        });
                    }
                }
                Some(Confirmation::FormatVmu { id, slot }) => {
                    if let Some(console) = self.console_by_id_mut(id) {
                        console.cancel_prefetch();
                        let mut endpoint = console.endpoint.clone();
                        return self.work("Formatting VMU…", move || {
                            let message = vmu_ops::format_vmu(&mut endpoint, slot)?;
                            let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
                            let catalogs = vmu_ops::list_rich_with_icons(&mut endpoint, slot)
                                .ok()
                                .map(|cat| vec![(slot, cat)])
                                .unwrap_or_default();
                            Ok(Outcome::VmuMutated {
                                id,
                                message,
                                slots,
                                catalogs,
                                dest_refresh: None,
                            })
                        });
                    }
                }
                Some(Confirmation::DeleteFiles {
                    id,
                    slot,
                    files,
                    all,
                }) => {
                    if let Some(console) = self.console_by_id_mut(id) {
                        console.cancel_prefetch();
                        let mut endpoint = console.endpoint.clone();
                        let names: Vec<[u8; 12]> = files.iter().map(|f| f.raw_name).collect();
                        return self.work("Deleting VMU file(s)…", move || {
                            let message = vmu_ops::manage_same_console(
                                &mut endpoint,
                                slot,
                                None,
                                ManageOp::Delete,
                                &names,
                                all,
                                false,
                            )?;
                            let slots = vmu_ops::query_slots_info(&mut endpoint, true).ok();
                            let catalogs = vmu_ops::list_rich_with_icons(&mut endpoint, slot)
                                .ok()
                                .map(|cat| vec![(slot, cat)])
                                .unwrap_or_default();
                            Ok(Outcome::VmuMutated {
                                id,
                                message,
                                slots,
                                catalogs,
                                dest_refresh: None,
                            })
                        });
                    }
                }
                Some(Confirmation::ExitBios(id)) => {
                    if let Some(console) = self.console_by_id_mut(id) {
                        console.cancel_prefetch();
                        let mut endpoint = console.endpoint.clone();
                        return self.work("Exiting to Dreamcast BIOS…", move || {
                            system::exit_bios(&mut endpoint)
                                .map(|message| Outcome::ExitedBios { id, message })
                        });
                    }
                }
                None => {}
            },
            Message::Cancel => self.confirm = None,

            // ---------- Background completions ----------
            Message::Complete(result) => {
                match result {
                    Err(error) => {
                        self.busy = None;
                        match &mut self.dialog {
                            Some(Dialog::Connect(dlg)) => {
                                dlg.scanning = false;
                                dlg.connecting = false;
                                dlg.error = Some(error.clone());
                            }
                            Some(Dialog::Transfer(dlg)) => {
                                dlg.scanning = false;
                                dlg.busy = false;
                                dlg.error = Some(error.clone());
                            }
                            None => {}
                        }
                        self.status(error, true);
                    }
                    Ok(Outcome::DiscoveredForConnect(found)) => {
                        let unconnected: Vec<DiscoveredConsole> = found
                            .into_iter()
                            .filter(|cand| {
                                !self.consoles.iter().any(|c| {
                                    same_console(
                                        &c.endpoint,
                                        c.receiver_id,
                                        &cand.endpoint,
                                        cand.receiver_id,
                                    )
                                })
                            })
                            .collect();
                        if let Some(Dialog::Connect(dlg)) = &mut self.dialog {
                            dlg.scanning = false;
                            dlg.discovered = unconnected;
                            if !dlg
                                .selected
                                .as_ref()
                                .is_some_and(|s| dlg.discovered.contains(s))
                            {
                                dlg.selected = dlg.discovered.first().cloned();
                            }
                        }
                    }
                    Ok(Outcome::DiscoveredForTransfer(found)) => {
                        let unconnected: Vec<DiscoveredConsole> = found
                            .into_iter()
                            .filter(|cand| {
                                !self.consoles.iter().any(|c| {
                                    same_console(
                                        &c.endpoint,
                                        c.receiver_id,
                                        &cand.endpoint,
                                        cand.receiver_id,
                                    )
                                })
                            })
                            .collect();
                        if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                            dlg.scanning = false;
                            dlg.discovered = unconnected;
                        }
                    }
                    Ok(Outcome::TransferDestSlots { endpoint, slots }) => {
                        if let Some(Dialog::Transfer(dlg)) = &mut self.dialog {
                            let matches_target = matches!(
                                &dlg.target,
                                TransferTargetChoice::Discovered(c) if c.endpoint == endpoint
                            );
                            if matches_target {
                                dlg.probing_dest_slots = false;
                                match slots {
                                    Ok(list) => {
                                        let first = list
                                            .iter()
                                            .find(|s| {
                                                s.presence == SlotPresence::Ready && s.readable
                                            })
                                            .map(|s| s.slot);
                                        dlg.probed_dest_slots = Some(list);
                                        dlg.dest_slot = first;
                                    }
                                    Err(_) => {
                                        dlg.probed_dest_slots = None;
                                        dlg.dest_slot = Some(Slot {
                                            controller: 0,
                                            number: 1,
                                        });
                                    }
                                }
                            }
                        }
                    }
                    Ok(Outcome::Connected(probed)) => {
                        self.busy = None;
                        self.dialog = None;
                        if let Some(existing) = self.consoles.iter_mut().find(|c| {
                            same_console(
                                &c.endpoint,
                                c.receiver_id,
                                &probed.endpoint,
                                probed.receiver_id,
                            )
                        }) {
                            existing.endpoint = probed.endpoint;
                            existing.receiver_id = probed.receiver_id.or(existing.receiver_id);
                            existing.health = ConsoleHealth::Active;
                            if let Some(sys) = probed.system {
                                existing.apply_system(sys);
                            }
                            existing.apply_slots(probed.slots);
                            existing.reset_all_vmu_caches();
                            existing.apply_games(probed.games);
                            let id = existing.id;
                            let label = existing.label();
                            self.workspace = Workspace::Console(id);
                            self.status(format!("Reconnected to {label}."), false);
                        } else {
                            let id = ConsoleId(self.next_console_id);
                            self.next_console_id += 1;
                            let session = ConsoleSession::from_probe(id, probed);
                            let label = session.label();
                            self.consoles.push(session);
                            self.workspace = Workspace::Console(id);
                            self.status(format!("Connected to {label}."), false);
                        }
                    }
                    Ok(Outcome::RefreshedConsole { id, probed }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.endpoint = probed.endpoint;
                            console.receiver_id = probed.receiver_id.or(console.receiver_id);
                            console.health = ConsoleHealth::Active;
                            if let Some(sys) = probed.system {
                                console.apply_system(sys);
                            }
                            if probed.legacy_timezone.is_some() {
                                console.legacy_timezone = probed.legacy_timezone;
                            }
                            if probed.legacy_checkpoint.is_some() {
                                console.legacy_checkpoint = probed.legacy_checkpoint;
                            }
                            console.apply_slots(probed.slots);
                            console.reset_all_vmu_caches();
                            console.apply_games(probed.games);
                            let label = console.label();
                            self.status(format!("Refreshed {label}."), false);
                        }
                    }
                    Ok(Outcome::SlotsInfo { id, slots }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.apply_slots(slots);
                            console.reset_all_vmu_caches();
                            let count = console.readable_slots().len();
                            self.status(format!("{count} readable VMU(s) detected."), false);
                        }
                    }
                    Ok(Outcome::CatalogLoaded {
                        id,
                        slot,
                        slots,
                        catalog,
                        invalidate_details,
                    }) => {
                        self.busy = None;
                        let count = catalog.files.len();
                        if let Some(console) = self.console_by_id_mut(id) {
                            if let Some(slots) = slots {
                                console.apply_slots(slots);
                            }
                            console.apply_catalog(slot, catalog, invalidate_details);
                        }
                        self.status(format!("{count} file(s) on {slot}."), false);
                    }
                    Ok(Outcome::FileDetails { id, slot, details }) => {
                        self.busy = None;
                        let name = details.file.display_name.clone();
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.cache_file_details(slot, details);
                        }
                        self.status(format!("Loaded details for {name}."), false);
                    }
                    Ok(Outcome::PrefetchCatalog {
                        id,
                        gen,
                        slot,
                        result,
                    }) => {
                        if let Some(console) = self.console_by_id_mut(id) {
                            if console
                                .prefetch_in_flight
                                .as_ref()
                                .is_some_and(|&(active_gen, _)| active_gen == gen)
                            {
                                console.prefetch_in_flight = None;
                            }
                            if console.prefetch_gen == gen && console.health == ConsoleHealth::Active
                            {
                                match result {
                                    Ok(catalog) => console.apply_catalog(slot, catalog, false),
                                    Err(err)
                                        if err.contains("could not connect")
                                            || err.contains("timed out") =>
                                    {
                                        console.prefetch_queue.clear();
                                    }
                                    Err(_) => {}
                                }
                            }
                        }
                    }
                    Ok(Outcome::PrefetchDetails {
                        id,
                        gen,
                        slot,
                        result,
                    }) => {
                        if let Some(console) = self.console_by_id_mut(id) {
                            if console
                                .prefetch_in_flight
                                .as_ref()
                                .is_some_and(|&(active_gen, _)| active_gen == gen)
                            {
                                console.prefetch_in_flight = None;
                            }
                            if console.prefetch_gen == gen && console.health == ConsoleHealth::Active
                            {
                                match result {
                                    Ok(details) => console.cache_file_details(slot, details),
                                    Err(err)
                                        if err.contains("does not support VMU file details") =>
                                    {
                                        console.drop_all_detail_prefetches();
                                    }
                                    Err(err)
                                        if err.contains("could not connect")
                                            || err.contains("timed out") =>
                                    {
                                        console.prefetch_queue.clear();
                                    }
                                    Err(_) => {}
                                }
                            }
                        }
                    }
                    Ok(Outcome::BiosIcon { id, shape, bits }) => {
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.bios_icon_cache.insert(shape, bits);
                        }
                    }
                    Ok(Outcome::AppearanceUpdated {
                        id,
                        slot,
                        message,
                        appearance,
                        slots,
                        catalog,
                    }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            if let Some(slots) = slots {
                                console.apply_slots(slots);
                            }
                            if let Some(app) = appearance {
                                console.sync_customize_from_appearance(app);
                            }
                            if let Some(catalog) = catalog {
                                console.apply_catalog(slot, catalog, true);
                            }
                        }
                        self.status(message, false);
                    }
                    Ok(Outcome::VmuMutated {
                        id,
                        message,
                        slots,
                        catalogs,
                        dest_refresh,
                    }) => {
                        self.busy = None;
                        if matches!(self.dialog, Some(Dialog::Transfer(_))) {
                            self.dialog = None;
                        }
                        if let Some(console) = self.console_by_id_mut(id) {
                            if let Some(slots) = slots {
                                console.apply_slots(slots);
                            }
                            for (slot, cat) in catalogs {
                                console.apply_catalog(slot, cat, true);
                            }
                        }
                        if let Some((did, dslots, dcat)) = dest_refresh {
                            if let Some(dest) = self.console_by_id_mut(did) {
                                dest.apply_slots(dslots);
                                if let Some((slot, cat)) = dcat {
                                    dest.apply_catalog(slot, cat, true);
                                }
                            }
                        }
                        self.status(message, false);
                    }
                    Ok(Outcome::Uploaded {
                        id,
                        message,
                        remaining,
                        slots,
                        catalogs,
                    }) => {
                        self.busy = None;
                        let had_failures = !remaining.is_empty();
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.uploads = remaining;
                            if let Some(slots) = slots {
                                console.apply_slots(slots);
                            }
                            for (slot, cat) in catalogs {
                                console.apply_catalog(slot, cat, true);
                            }
                        }
                        self.status(message, had_failures);
                    }
                    Ok(Outcome::Downloaded(message)) => {
                        self.busy = None;
                        self.status(message, false);
                    }
                    Ok(Outcome::Games { id, games }) => {
                        self.busy = None;
                        let count = games.len();
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.apply_games(games);
                            if !filters(console.games.iter().flat_map(|g| &g.collections))
                                .contains(&console.game_filter)
                            {
                                console.game_filter = GameFilter::All;
                            }
                        }
                        self.status(format!("{count} Dreamcast game(s) available."), false);
                    }
                    Ok(Outcome::Launched { id, slot, message }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.health = ConsoleHealth::LaunchedGame(slot);
                            console.cancel_prefetch();
                        }
                        self.status(message, false);
                    }
                    Ok(Outcome::SystemUpdated { id, state, message }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.apply_system(state);
                        }
                        self.status(message, false);
                    }
                    Ok(Outcome::LegacyTimeZone {
                        id,
                        name,
                        applied,
                        checkpoint,
                    }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.legacy_timezone = Some(name.clone());
                            if checkpoint.is_some() {
                                console.legacy_checkpoint = checkpoint;
                            }
                            console.timezone_choice = timezone::names()
                                .find(|zone| *zone == name)
                                .map(str::to_owned);
                            console.timezone_offset =
                                timezone::parse_offset(&name).unwrap_or_default();
                        }
                        self.status(
                            if applied {
                                format!("Set time zone to {name}.")
                            } else {
                                format!("Dreamcast time zone: {name}.")
                            },
                            false,
                        );
                    }
                    Ok(Outcome::LegacyCheckpoint { id, enabled }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.legacy_checkpoint = Some(enabled);
                        }
                        self.status(
                            if enabled {
                                "BIOS clock checkpoint updates enabled."
                            } else {
                                "BIOS clock checkpoint updates disabled."
                            },
                            false,
                        );
                    }
                    Ok(Outcome::ExitedBios { id, message }) => {
                        self.busy = None;
                        if let Some(console) = self.console_by_id_mut(id) {
                            console.health = ConsoleHealth::ExitedToBios;
                            console.cancel_prefetch();
                        }
                        self.status(message, false);
                    }
                    Ok(Outcome::OpenedCard(card)) | Ok(Outcome::SavedCard(card)) => {
                        self.busy = None;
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
                    Ok(Outcome::ImportedCard(card)) => {
                        self.busy = None;
                        let count = card.games.len();
                        self.card = Some(card);
                        self.select_card_game((count > 0).then_some(count - 1));
                        self.dirty = true;
                        self.status(
                            "Images added to the draft. Save the SD card when ready.",
                            false,
                        );
                    }
                    Ok(Outcome::ReplacedCardDisc {
                        card,
                        game_index,
                        message,
                    }) => {
                        self.busy = None;
                        let sel = (game_index < card.games.len()).then_some(game_index);
                        self.card = Some(card);
                        self.select_card_game(sel);
                        self.dirty = true;
                        self.status(message, false);
                    }
                    Ok(Outcome::CardCoversUpdated {
                        card,
                        message,
                        changed,
                    }) => {
                        self.busy = None;
                        let count = card.games.len();
                        let next_sel = self
                            .card_game
                            .filter(|&i| i < count)
                            .or_else(|| (count > 0).then_some(0));
                        self.card = Some(card);
                        self.select_card_game(next_sel);
                        if changed {
                            self.dirty = true;
                        }
                        self.status(message, false);
                    }
                }
                return Task::batch([self.pump_prefetch(), self.maybe_fetch_active_game_cover()]);
            }
        }
        self.pump_prefetch()
    }

    // ==================== VIEWS ====================

    fn view(&self) -> Element<'_, Message> {
        if let Some(dialog) = &self.dialog {
            let modal = match dialog {
                Dialog::Connect(dlg) => self.connect_dialog_view(dlg),
                Dialog::Transfer(dlg) => self.transfer_dialog_view(dlg),
            };
            return container(modal)
                .width(Length::Fill)
                .height(Length::Fill)
                .center_x(Length::Fill)
                .center_y(Length::Fill)
                .padding(24)
                .style(|theme| {
                    container::Style::default().background(Appearance::for_theme(theme).background)
                })
                .into();
        }

        let sidebar = self.sidebar();
        let content = match self.workspace {
            Workspace::Card => self.card_page(),
            Workspace::Console(id) => match self.console_by_id(id) {
                Some(console) => self.console_page(console),
                None => self.card_page(),
            },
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
                .padding(20)
                .width(Length::Fill)
                .height(Length::Fill),
        ]
        .height(Length::Fill)
        .into()
    }

    fn sidebar(&self) -> Element<'_, Message> {
        let ready = self.ready();
        let card_selected = self.workspace == Workspace::Card;
        let card_btn = control("Manage GDEMU", Message::SelectWorkspace(Workspace::Card), ready)
            .style(if card_selected {
                button::primary
            } else {
                button::secondary
            })
            .width(Length::Fill);

        let mut console_list = Column::new().spacing(6);
        let can_rescan = ready && !self.startup_scanning && self.startup_probing == 0;
        let rescan_tip = container(
            text(if self.startup_scanning || self.startup_probing > 0 {
                "Scanning for Dreamcast consoles…"
            } else {
                "Rescan for Dreamcast consoles"
            })
            .size(12),
        )
        .padding([6, 9])
        .style(|theme| {
            let colors = Appearance::for_theme(theme);
            container::Style::default()
                .background(colors.panel)
                .border(border::rounded(6).width(1).color(colors.panel_border))
                .shadow(Shadow {
                    color: Color::from_rgba(0.0, 0.0, 0.0, 0.35),
                    offset: Vector::new(0.0, 2.0),
                    blur_radius: 8.0,
                })
        });
        let rescan_btn = tooltip(
            button(pixel_art::refresh_icon(16.0))
                .padding([8, 9])
                .style(button::secondary)
                .on_press_maybe(can_rescan.then_some(Message::SidebarRescan)),
            rescan_tip,
            tooltip::Position::Right,
        )
        .gap(6)
        .delay(std::time::Duration::from_millis(250));
        console_list = console_list.push(
            row![
                control("+ Connect Console", Message::OpenConnectDialog, ready)
                    .style(button::secondary)
                    .width(Length::Fill),
                rescan_btn,
            ]
            .spacing(6)
            .align_y(alignment::Vertical::Center),
        );
        if self.consoles.is_empty() {
            let empty_msg = if self.startup_scanning || self.startup_probing > 0 {
                "Searching for consoles…"
            } else {
                "No consoles connected"
            };
            console_list = console_list.push(text(empty_msg).size(12).style(muted_text));
        } else {
            for console in &self.consoles {
                let selected = self.workspace == Workspace::Console(console.id);
                let dot = match console.health {
                    ConsoleHealth::Active => "●",
                    ConsoleHealth::LaunchedGame(_) | ConsoleHealth::ExitedToBios => "○",
                };
                let label = match console.health {
                    ConsoleHealth::Active => format!("{dot} {}", console.label()),
                    ConsoleHealth::LaunchedGame(_) => format!("{dot} {} (In game)", console.label()),
                    ConsoleHealth::ExitedToBios => format!("{dot} {} (BIOS)", console.label()),
                };
                let mut tip = Column::new().spacing(3);
                if let Some(name) = console.console_name() {
                    tip = tip.push(text(format!("Name: {name}")).size(12));
                }
                if let Some(host) = console.hostname() {
                    tip = tip.push(text(format!("Hostname: {host}")).size(12));
                }
                if let Some(cid) = console.console_id_hex() {
                    tip = tip.push(text(format!("Console ID: {cid}")).size(12));
                }
                if let Some(mac) = console.mac() {
                    tip = tip.push(text(format!("MAC: {mac}")).size(12));
                }
                tip = tip.push(
                    text(format!("Address: {}", console.endpoint))
                        .size(12)
                        .style(muted_text),
                );
                let health_text = match console.health {
                    ConsoleHealth::Active => "Status: Connected".to_owned(),
                    ConsoleHealth::LaunchedGame(slot) => {
                        format!("Status: Launched slot {slot:02}")
                    }
                    ConsoleHealth::ExitedToBios => "Status: Exited to BIOS".to_owned(),
                };
                tip = tip.push(text(health_text).size(12).style(muted_text));

                let tip_box = container(tip).padding([8, 10]).style(|theme| {
                    let colors = Appearance::for_theme(theme);
                    container::Style::default()
                        .background(colors.panel)
                        .border(border::rounded(6).width(1).color(colors.panel_border))
                        .shadow(Shadow {
                            color: Color::from_rgba(0.0, 0.0, 0.0, 0.35),
                            offset: Vector::new(0.0, 2.0),
                            blur_radius: 8.0,
                        })
                });
                let btn = button(text(label).size(13))
                    .padding([8, 10])
                    .width(Length::Fill)
                    .style(if selected {
                        button::primary
                    } else {
                        button::secondary
                    })
                    .on_press_maybe(
                        ready.then_some(Message::SelectWorkspace(Workspace::Console(console.id))),
                    );
                console_list = console_list.push(
                    tooltip(btn, tip_box, tooltip::Position::Right)
                        .gap(6)
                        .delay(std::time::Duration::from_millis(250)),
                );
            }
            if self.startup_scanning || self.startup_probing > 0 {
                console_list = console_list.push(
                    text("Checking for more consoles…")
                        .size(11)
                        .style(muted_text),
                );
            }
        }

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
                iced::widget::space::vertical().height(12),
                text("SD CARD").size(11).style(muted_text),
                card_btn,
                iced::widget::space::vertical().height(14),
                text("CONNECTED CONSOLE(S)").size(11).style(muted_text),
                scrollable(console_list).height(Length::Fill),
            ]
            .spacing(8),
        )
        .padding([22, 16])
        .width(232)
        .height(Length::Fill)
        .style(|theme| container::Style::default().background(Appearance::for_theme(theme).sidebar))
        .into()
    }

    fn connect_dialog_view<'a>(&'a self, dlg: &'a ConnectDialog) -> Element<'a, Message> {
        let idle = !dlg.connecting;
        let discovered_placeholder = if dlg.scanning {
            "Scanning network and USB serial…"
        } else if dlg.discovered.is_empty() {
            "No new consoles discovered"
        } else {
            "Select a discovered Dreamcast"
        };
        let can_submit_manual = idle && dlg.manual_endpoint().is_ok();
        let manual_fields: Element<'a, Message> = match dlg.manual_transport {
            ManualTransport::Network => row![
                text_input("IP, hostname, or console name", &dlg.host)
                    .on_input(Message::ConnectHostInput)
                    .on_submit_maybe(can_submit_manual.then_some(Message::ConnectSubmitManual))
                    .width(Length::Fill),
                text_input("Port", &dlg.port)
                    .on_input(Message::ConnectPortInput)
                    .on_submit_maybe(can_submit_manual.then_some(Message::ConnectSubmitManual))
                    .width(72),
            ]
            .spacing(8)
            .into(),
            ManualTransport::Serial => {
                text_input("/dev/cu.usbserial-… or COM3", &dlg.serial_device)
                    .on_input(Message::ConnectSerialInput)
                    .on_submit_maybe(can_submit_manual.then_some(Message::ConnectSubmitManual))
                    .width(Length::Fill)
                    .into()
            }
        };

        let mut content = column![
            row![
                text("Connect Console")
                    .size(20)
                    .font(Font {
                        weight: iced::font::Weight::Semibold,
                        ..Font::DEFAULT
                    })
                    .width(Length::Fill),
                control("Close", Message::CloseDialog, idle).style(button::secondary),
            ]
            .align_y(alignment::Vertical::Center),
            text("Choose a discovered Dreamcast (network or USB serial), or enter an address manually.")
                .size(13)
                .style(muted_text),
            text("Discovered consoles").size(14),
            row![
                pick_list(
                    &dlg.discovered[..],
                    dlg.selected.as_ref(),
                    Message::ConnectPickDiscovered,
                )
                .placeholder(discovered_placeholder)
                .width(Length::Fill),
                control(
                    if dlg.scanning { "Scanning…" } else { "Rescan" },
                    Message::ConnectScan,
                    idle && !dlg.scanning,
                )
                .style(button::secondary),
                control(
                    "Connect",
                    Message::ConnectSubmitDiscovered,
                    idle && dlg.selected.is_some(),
                ),
            ]
            .spacing(8)
            .align_y(alignment::Vertical::Center),
            iced::widget::space::vertical().height(6),
            text("Manual connection").size(14),
            row![
                pick_list(
                    [ManualTransport::Network, ManualTransport::Serial],
                    Some(dlg.manual_transport),
                    Message::ConnectManualTransport,
                )
                .width(172),
                manual_fields,
                control(
                    "Connect",
                    Message::ConnectSubmitManual,
                    can_submit_manual,
                ),
            ]
            .spacing(8)
            .align_y(alignment::Vertical::Center),
        ]
        .spacing(10);

        if dlg.connecting {
            content = content.push(text("Connecting to Dreamcast…").size(13).style(muted_text));
        }
        if let Some(error) = &dlg.error {
            content = content.push(text(error).size(13).style(error_text));
        }

        panel(content).width(680).into()
    }

    fn transfer_dialog_view<'a>(&'a self, dlg: &'a TransferDialog) -> Element<'a, Message> {
        let idle = !dlg.busy;
        let verb = if dlg.move_files { "Move" } else { "Copy" };
        let total_blocks: u32 = dlg.files.iter().map(|f| f.blocks as u32).sum();
        let summary = if dlg.all_files {
            format!(
                "{verb} all {} file(s) ({total_blocks} blocks) from {}",
                dlg.files.len(),
                dlg.source_slot
            )
        } else if dlg.files.len() == 1 {
            format!(
                "{verb} {} ({total_blocks} blocks) from {}",
                dlg.files[0].display_name, dlg.source_slot
            )
        } else {
            format!(
                "{verb} {} selected files ({total_blocks} blocks) from {}",
                dlg.files.len(),
                dlg.source_slot
            )
        };

        let mut target_choices: Vec<TransferTargetChoice> = self
            .consoles
            .iter()
            .map(|c| TransferTargetChoice::Connected {
                id: c.id,
                label: c.long_label(),
            })
            .collect();
        for ep in &dlg.discovered {
            target_choices.push(TransferTargetChoice::Discovered(ep.clone()));
        }
        target_choices.push(TransferTargetChoice::Manual);

        let same_console = matches!(
            &dlg.target,
            TransferTargetChoice::Connected { id, .. } if *id == dlg.source_id
        );
        let dest_console = match &dlg.target {
            TransferTargetChoice::Connected { id, .. } => self.console_by_id(*id),
            _ => None,
        };
        let known_slots = dest_console.is_some() || dlg.probed_dest_slots.is_some();
        let slot_info_for = |slot: Slot| -> Option<&SlotInfo> {
            if let Some(c) = dest_console {
                Some(c.slot_info(slot))
            } else if let Some(probed) = &dlg.probed_dest_slots {
                probed.iter().find(|s| s.slot == slot)
            } else {
                None
            }
        };
        let slot_eligible = |slot: Slot| -> bool {
            if dlg.probing_dest_slots || (same_console && slot == dlg.source_slot) {
                return false;
            }
            if known_slots {
                slot_info_for(slot)
                    .is_some_and(|i| i.presence == SlotPresence::Ready && i.readable)
            } else {
                true
            }
        };
        let selected_slot = dlg.dest_slot.filter(|&s| slot_eligible(s));
        let any_eligible = all_slots().into_iter().any(&slot_eligible);
        let slot_hint = if dlg.probing_dest_slots {
            Some("Scanning destination VMUs…".to_owned())
        } else if let Some(slot) = selected_slot {
            match slot_info_for(slot) {
                Some(info) if info.capacity_known => Some(format!(
                    "Selected: {slot} ({}/{} blocks free)",
                    info.free_blocks, info.total_blocks
                )),
                _ => Some(format!("Selected: {slot}")),
            }
        } else if !any_eligible {
            Some(if same_console {
                "No other readable VMU plugged in on this console".to_owned()
            } else {
                "No readable VMU plugged in on this console".to_owned()
            })
        } else {
            Some("Choose a VMU slot".to_owned())
        };

        let default_app = VmuAppearance {
            use_custom_color: false,
            red: 0,
            green: 0,
            blue: 0,
            alpha: 0,
            icon_shape: 0,
            has_icondata: false,
        };
        let mut slot_grid = Column::new().spacing(8);
        for controller in 0..4u8 {
            let mut grid_row = Row::new().spacing(8);
            for slot_num in 1..=2u8 {
                let slot = Slot {
                    controller,
                    number: slot_num,
                };
                let info = slot_info_for(slot);
                let is_source = same_console && slot == dlg.source_slot;
                let eligible = slot_eligible(slot);
                let is_selected = selected_slot == Some(slot);

                let vmu_graphic = if dlg.probing_dest_slots {
                    pixel_art::vmu_shell_empty_view(false, 1.0, 0.0, None, None)
                } else if let Some(i) = info {
                    if i.presence == SlotPresence::Ready && i.readable {
                        pixel_art::vmu_shell_view(
                            &i.appearance,
                            i.vmu_icon.as_ref(),
                            false,
                            1.0,
                            0.0,
                            None,
                            None,
                        )
                    } else {
                        pixel_art::vmu_shell_empty_view(
                            i.presence == SlotPresence::Ready && !i.readable,
                            1.0,
                            0.0,
                            None,
                            None,
                        )
                    }
                } else if known_slots {
                    pixel_art::vmu_shell_empty_view(false, 1.0, 0.0, None, None)
                } else {
                    pixel_art::vmu_shell_view(&default_app, None, false, 1.0, 0.0, None, None)
                };

                let unreadable =
                    info.is_some_and(|i| i.presence == SlotPresence::Ready && !i.readable);
                let status_line = if is_source {
                    "Source VMU".to_owned()
                } else if dlg.probing_dest_slots {
                    "Checking…".to_owned()
                } else if let Some(i) = info {
                    match i.presence {
                        SlotPresence::NoController => "No controller".to_owned(),
                        SlotPresence::Empty => "Empty slot".to_owned(),
                        SlotPresence::Ready if !i.readable => {
                            "Unformatted / unreadable".to_owned()
                        }
                        SlotPresence::Ready if i.capacity_known => {
                            format!("{} / {} blocks free", i.free_blocks, i.total_blocks)
                        }
                        SlotPresence::Ready => "Readable VMU".to_owned(),
                    }
                } else if known_slots {
                    "Empty slot".to_owned()
                } else {
                    "Manual target".to_owned()
                };

                let sub_line = if let Some(i) = info.filter(|i| {
                    !dlg.probing_dest_slots && i.presence == SlotPresence::Ready && i.readable
                }) {
                    if !i.game_title.is_empty() {
                        i.game_title.clone()
                    } else if !i.game_name.is_empty() {
                        i.game_name.clone()
                    } else if i.appearance.has_icondata {
                        "Custom icon (ICONDATA_VMS)".to_owned()
                    } else {
                        format!("#{} {}", i.appearance.icon_shape, i.appearance.shape_name())
                    }
                } else {
                    String::new()
                };

                let status_text = if is_selected {
                    text(status_line).size(12)
                } else if unreadable {
                    text(status_line).size(12).style(warning_text)
                } else {
                    text(status_line).size(12).style(muted_text)
                };

                let mut info_col = column![
                    row![
                        text(slot.to_string()).size(15).font(Font {
                            weight: iced::font::Weight::Semibold,
                            ..Font::DEFAULT
                        }),
                        status_text,
                    ]
                    .spacing(8)
                    .align_y(alignment::Vertical::Center),
                ]
                .spacing(3)
                .width(Length::Fill);
                if !sub_line.is_empty() {
                    info_col = info_col.push(if is_selected {
                        text(sub_line).size(11)
                    } else {
                        text(sub_line).size(11).style(muted_text)
                    });
                }

                let mut tile_row = row![vmu_graphic, info_col]
                    .spacing(10)
                    .align_y(alignment::Vertical::Center);
                if let Some(frame) = info
                    .and_then(|i| i.game_icon.as_ref())
                    .and_then(|art| art.frames.first())
                {
                    tile_row = tile_row.push(pixel_art::view(
                        frame.clone(),
                        1.0,
                        2.0,
                        Some(Color::from_rgb8(24, 32, 46)),
                        Some(Color::from_rgb8(72, 92, 120)),
                    ));
                }

                let tile = button(tile_row)
                    .padding([6, 8])
                    .width(Length::Fill)
                    .style(if is_selected {
                        button::primary
                    } else {
                        button::secondary
                    })
                    .on_press_maybe(
                        (idle && eligible).then_some(Message::TransferPickDestSlot(slot)),
                    );

                grid_row = grid_row.push(tile);
            }
            slot_grid = slot_grid.push(grid_row);
        }

        let mut content = column![
            row![
                text(format!("{verb} VMU files"))
                    .size(20)
                    .font(Font {
                        weight: iced::font::Weight::Semibold,
                        ..Font::DEFAULT
                    })
                    .width(Length::Fill),
                control("Cancel", Message::CloseDialog, idle).style(button::secondary),
            ]
            .align_y(alignment::Vertical::Center),
            text(summary).size(13).style(muted_text),
            text("Destination console").size(14),
            row![
                pick_list(
                    target_choices,
                    Some(dlg.target.clone()),
                    Message::TransferPickTarget,
                )
                .width(Length::Fill),
                control(
                    if dlg.scanning { "Scanning…" } else { "Rescan" },
                    Message::TransferScan,
                    idle && !dlg.scanning,
                )
                .style(button::secondary),
            ]
            .spacing(8)
            .align_y(alignment::Vertical::Center),
        ]
        .spacing(10);

        if dlg.target == TransferTargetChoice::Manual {
            let manual_fields: Element<'a, Message> = match dlg.manual_transport {
                ManualTransport::Network => row![
                    text_input("IP, hostname, or console name", &dlg.host)
                        .on_input(Message::TransferHostInput)
                        .width(Length::Fill),
                    text_input("Port", &dlg.port)
                        .on_input(Message::TransferPortInput)
                        .width(72),
                ]
                .spacing(8)
                .into(),
                ManualTransport::Serial => {
                    text_input("/dev/cu.usbserial-… or COM3", &dlg.serial_device)
                        .on_input(Message::TransferSerialInput)
                        .width(Length::Fill)
                        .into()
                }
            };
            content = content.push(
                row![
                    pick_list(
                        [ManualTransport::Network, ManualTransport::Serial],
                        Some(dlg.manual_transport),
                        Message::TransferManualTransport,
                    )
                    .width(172),
                    manual_fields,
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
            );
        }

        content = content
            .push(
                row![
                    text("Destination VMU slot").size(14),
                    iced::widget::space::horizontal().width(Length::Fill),
                    text(slot_hint.unwrap_or_default()).size(12).style(muted_text),
                ]
                .spacing(10)
                .align_y(alignment::Vertical::Center),
            )
            .push(container(scrollable(slot_grid)).max_height(380))
            .push(
                checkbox(dlg.replace)
                    .label("Replace matching files on destination VMU")
                    .on_toggle_maybe(idle.then_some(Message::TransferToggleReplace)),
            );

        if !same_console {
            content = content.push(
                text("Cross-console transfers pull verified files through this computer and upload them to the destination Dreamcast.")
                    .size(12)
                    .style(muted_text),
            );
        }

        if dlg.busy {
            content = content.push(
                text(if dlg.move_files {
                    "Moving files…"
                } else {
                    "Copying files…"
                })
                .size(13)
                .style(muted_text),
            );
        }
        if let Some(error) = &dlg.error {
            content = content.push(text(error).size(13).style(error_text));
        }

        let can_submit = idle
            && !dlg.probing_dest_slots
            && selected_slot.is_some()
            && (!same_console || selected_slot != Some(dlg.source_slot))
            && (dlg.target != TransferTargetChoice::Manual || dlg.manual_endpoint().is_ok());

        content = content.push(
            row![
                iced::widget::space::horizontal().width(Length::Fill),
                control("Cancel", Message::CloseDialog, idle).style(button::secondary),
                control(verb, Message::TransferSubmit, can_submit),
            ]
            .spacing(8),
        );

        panel(content).width(680).into()
    }

    fn console_page<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let clock_label = console
            .system
            .as_ref()
            .and_then(|s| s.local_time)
            .map(|dt| format!("{:02}:{:02}", dt.hour, dt.minute))
            .unwrap_or_else(|| "--:--".into());
        let health_badge = match console.health {
            ConsoleHealth::Active => console
                .system
                .as_ref()
                .map(|s| s.clock_status.to_string())
                .unwrap_or_else(|| "Connected".into()),
            ConsoleHealth::LaunchedGame(slot) => {
                format!("Launched GDEMU slot {slot:02} — click Refresh when back in DreamPilot")
            }
            ConsoleHealth::ExitedToBios => {
                "Exited to Dreamcast BIOS — click Refresh when back in DreamPilot".into()
            }
        };

        let mut identity_parts = Vec::new();
        if let Some(name) = console.console_name() {
            identity_parts.push(format!("Name: {name}"));
        }
        if let Some(host) = console.hostname() {
            identity_parts.push(format!("Hostname: {host}"));
        }
        if let Some(cid) = console.console_id_hex() {
            identity_parts.push(format!("Console ID: {cid}"));
        }
        if let Some(mac) = console.mac() {
            identity_parts.push(format!("MAC: {mac}"));
        }
        identity_parts.push(format!("Address: {}", console.endpoint));
        let identity_line = identity_parts.join("  ·  ");

        let header = row![
            column![
                row![
                    text(console.label()).size(24).font(Font {
                        weight: iced::font::Weight::Semibold,
                        ..Font::DEFAULT
                    }),
                    text(health_badge)
                        .size(13)
                        .style(if console.health == ConsoleHealth::Active {
                            muted_text
                        } else {
                            warning_text
                        }),
                ]
                .spacing(12)
                .align_y(alignment::Vertical::Center),
                text(identity_line).size(12).style(muted_text),
            ]
            .spacing(3)
            .width(Length::Fill),
            text(clock_label).size(18).font(Font {
                weight: iced::font::Weight::Semibold,
                ..Font::DEFAULT
            }),
            control("Refresh", Message::RefreshConsole, ready).style(button::secondary),
        ]
        .spacing(12)
        .align_y(alignment::Vertical::Center);

        let show_games = console.has_games();
        let active_tab = if console.tab == ConsoleTab::Games && !show_games {
            ConsoleTab::Vmus
        } else {
            console.tab
        };
        let tab_btn = |label: &'static str, tab: ConsoleTab| {
            control(label, Message::SelectConsoleTab(tab), ready)
                .style(if active_tab == tab {
                    button::primary
                } else {
                    button::secondary
                })
                .width(Length::Fill)
        };
        let mut tabs = Row::new().spacing(8);
        if show_games {
            tabs = tabs.push(tab_btn("Games", ConsoleTab::Games));
        }
        tabs = tabs
            .push(tab_btn("VMUs", ConsoleTab::Vmus))
            .push(tab_btn("Connection", ConsoleTab::Connection))
            .push(tab_btn("System", ConsoleTab::System));

        let tab_body = match active_tab {
            ConsoleTab::Games => self.console_games_tab(console),
            ConsoleTab::Vmus => self.console_vmus_tab(console),
            ConsoleTab::Connection => self.console_connection_tab(console),
            ConsoleTab::System => self.console_system_tab(console),
        };

        column![header, tabs, tab_body]
            .spacing(12)
            .height(Length::Fill)
            .into()
    }

    fn console_games_tab<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let query = console.game_search.to_lowercase();
        let mut indices: Vec<usize> = console
            .games
            .iter()
            .enumerate()
            .filter_map(|(index, game)| {
                if !console.game_filter.matches_meta(
                    game.favorite,
                    game.vga,
                    game.wince,
                    game.is_multidisc(),
                    &game.collections,
                ) {
                    return None;
                }
                if !query.is_empty()
                    && !game.title.to_lowercase().contains(&query)
                    && !game
                        .product_id
                        .as_deref()
                        .is_some_and(|p| p.to_lowercase().contains(&query))
                    && !game
                        .maker
                        .as_deref()
                        .is_some_and(|m| m.to_lowercase().contains(&query))
                    && !game
                        .release_date
                        .as_deref()
                        .is_some_and(|d| d.to_lowercase().contains(&query))
                    && !game
                        .version
                        .as_deref()
                        .is_some_and(|v| v.to_lowercase().contains(&query))
                    && !game
                        .discs
                        .iter()
                        .any(|d| d.slot.to_string().contains(&query))
                    && !game
                        .collections
                        .iter()
                        .any(|c| c.to_lowercase().contains(&query))
                {
                    return None;
                }
                Some(index)
            })
            .collect();
        indices.sort_by(|&ia, &ib| {
            let a = &console.games[ia];
            let b = &console.games[ib];
            compare_game_meta(
                console.game_sort,
                a.slot,
                &a.title,
                a.release_date.as_deref(),
                a.region.as_deref(),
                a.vga,
                b.slot,
                &b.title,
                b.release_date.as_deref(),
                b.region.as_deref(),
                b.vga,
            )
        });

        let visible = indices.len();
        let mut games = Column::new().spacing(3);
        for index in indices {
            let game = &console.games[index];
            let selected = console.selected_game == Some(index);
            let mut label = column![text(&game.title).size(15)]
                .spacing(2)
                .width(Length::Fill);
            let mut meta_parts = Vec::new();
            if game.is_multidisc() {
                meta_parts.push(format!("{} discs", game.discs.len()));
            }
            if let Some(region) = &game.region {
                meta_parts.push(region.clone());
            }
            if let Some(year) = game
                .release_date
                .as_deref()
                .and_then(|d| d.get(..4))
                .filter(|y| y.bytes().all(|b| b.is_ascii_digit()))
            {
                meta_parts.push(year.to_owned());
            }
            if game.vga == Some(false) {
                meta_parts.push("No VGA".to_owned());
            }
            if game.wince {
                meta_parts.push("WinCE".to_owned());
            }
            if !game.collections.is_empty() {
                meta_parts.push(game.collections.join(" · "));
            }
            if !meta_parts.is_empty() {
                label = label.push(text(meta_parts.join("  ·  ")).size(12).style(muted_text));
            }
            games = games.push(
                button(
                    row![
                        text(game.slot_range_label()).size(12).width(58),
                        label,
                        text(if game.favorite { "★" } else { "" }).size(14).width(18),
                    ]
                    .spacing(6)
                    .align_y(alignment::Vertical::Center),
                )
                .on_press_maybe(ready.then_some(Message::SelectRemoteGame(index)))
                .style(if selected {
                    button::primary
                } else {
                    button::text
                })
                .padding([8, 8])
                .width(Length::Fill),
            );
        }
        if visible == 0 {
            let empty_msg = if console.system.as_ref().is_some_and(|s| !s.gdemu) {
                "No GDEMU detected on this Dreamcast."
            } else if console.games.is_empty() {
                "No games loaded. Click Refresh games or launch by slot number."
            } else {
                "No games match this filter."
            };
            games = games.push(text(empty_msg).size(14).style(muted_text));
        }

        let count_label = format!("{visible} of {}", console.games.len());
        let left = panel(
            column![
                row![
                    text_input(
                        "Search titles, makers, dates, serials, slots, or collections",
                        &console.game_search
                    )
                    .on_input(Message::GameSearch)
                    .width(Length::Fill),
                    control("Refresh", Message::RefreshGames, ready).style(button::secondary),
                ]
                .spacing(8),
                row![
                    pick_list(
                        filters(console.games.iter().flat_map(|g| &g.collections)),
                        Some(console.game_filter.clone()),
                        Message::GameFilter,
                    )
                    .width(150),
                    pick_list(
                        &GameSort::ALL[..],
                        Some(console.game_sort),
                        Message::GameSort,
                    )
                    .width(178),
                    iced::widget::space::horizontal().width(Length::Fill),
                    text(count_label).size(12).style(muted_text),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                scrollable(games).height(Length::Fill),
                row![
                    text("Launch slot").size(13).style(muted_text),
                    text_input("01–9999", &console.game_slot_input)
                        .on_input(Message::GameSlotInput)
                        .width(86),
                    iced::widget::space::horizontal().width(Length::Fill),
                    control(
                        "Launch slot",
                        Message::RequestLaunchGame,
                        ready && !console.game_slot_input.is_empty(),
                    )
                    .style(button::secondary),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
            ]
            .spacing(10)
            .height(Length::Fill),
        )
        .width(Length::Fill)
        .height(Length::Fill);

        let right = panel(self.console_game_details(console))
            .width(305)
            .height(Length::Fill);

        row![left, right]
            .spacing(12)
            .height(Length::Fill)
            .into()
    }

    fn console_game_details<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let Some(index) = console.selected_game else {
            return text("Select a game to view details and launch.")
                .size(14)
                .style(muted_text)
                .into();
        };
        let Some(game) = console.games.get(index) else {
            return text("Select a game to view details and launch.")
                .size(14)
                .style(muted_text)
                .into();
        };

        let mut col: Column<'a, Message> = Column::new().spacing(9);

        if let Some(cover) = console.game_covers.get(&index) {
            col = col.push(
                container(pixel_art::cover_view(
                    cover,
                    256.0,
                    2.0,
                    Some(Color::from_rgb(0.28, 0.33, 0.42)),
                    Some(Color::from_rgb(0.12, 0.15, 0.21)),
                ))
                .width(Length::Fill)
                .center_x(Length::Fill),
            );
        } else if console.game_cover_loading == Some(index) {
            col = col.push(
                text("Loading cover art…")
                    .size(12)
                    .style(muted_text),
            );
        } else if game.has_cover {
            col = col.push(
                control("Load cover art", Message::LoadRemoteCover(index), ready)
                    .style(button::secondary)
                    .width(Length::Fill),
            );
        }

        col = col.push(text(&game.title).size(17));

        let mut meta = Vec::new();
        if game.is_multidisc() {
            meta.push(format!(
                "Slots {} ({} discs)",
                game.slot_range_label(),
                game.discs.len()
            ));
        } else {
            meta.push(format!("Slot {:02}", game.slot));
        }
        if let Some(region) = &game.region {
            meta.push(format!("Region {region}"));
        }
        if let Some(pid) = &game.product_id {
            meta.push(pid.clone());
        }
        col = col.push(text(meta.join(" · ")).size(12).style(muted_text));

        let mut release_bits = Vec::new();
        if let Some(date) = &game.release_date {
            release_bits.push(date.clone());
        }
        if let Some(version) = &game.version {
            release_bits.push(version.clone());
        }
        if !release_bits.is_empty() {
            col = col.push(text(release_bits.join(" · ")).size(12).style(muted_text));
        }
        if let Some(maker) = &game.maker {
            col = col.push(text(format!("Maker: {maker}")).size(12).style(muted_text));
        }
        if let Some(video) = format_video_summary(game.vga, game.wince) {
            let style = if game.vga == Some(false) {
                warning_text
            } else {
                muted_text
            };
            col = col.push(text(format!("Video: {video}")).size(12).style(style));
        }
        if let Some(mask) = game.peripherals {
            let names = card::peripheral_names(mask);
            if !names.is_empty() {
                col = col.push(
                    text(format!("Peripherals: {}", names.join(", ")))
                        .size(12)
                        .style(muted_text),
                );
            }
        }
        if let Some(force) = game.force_vga {
            col = col.push(
                text(format!(
                    "Catalog Force VGA: {}",
                    if force { "Force on" } else { "Never force" }
                ))
                .size(12)
                .style(muted_text),
            );
        }
        if let Some(fast) = game.fast_boot {
            col = col.push(
                text(format!(
                    "Catalog Fast boot: {}",
                    if fast { "Fast boot" } else { "Retail BIOS" }
                ))
                .size(12)
                .style(muted_text),
            );
        }

        if game.favorite {
            col = col.push(text("★ Favorite").size(12).style(warning_text));
        }
        if !game.collections.is_empty() {
            col = col.push(
                text(format!("Collections: {}", game.collections.join(", ")))
                    .size(12)
                    .style(muted_text),
            );
        }

        let active_disc_idx = console.selected_disc.min(game.discs.len().saturating_sub(1));
        let active_disc = game.discs.get(active_disc_idx);
        let launch_slot = active_disc.map_or(game.slot, |d| d.slot);

        if game.is_multidisc() {
            col = col.push(text("Select disc").size(13));
            let mut disc_list = Column::new().spacing(4);
            for (di, disc) in game.discs.iter().enumerate() {
                let is_sel = di == active_disc_idx;
                let lbl = if disc.label.trim().is_empty() {
                    format!("Disc {}", disc.disc)
                } else {
                    disc.label.clone()
                };
                disc_list = disc_list.push(
                    button(
                        row![
                            text(lbl).size(13).width(Length::Fill),
                            text(format!("Slot {:02}", disc.slot)).size(12).style(muted_text),
                        ]
                        .align_y(alignment::Vertical::Center),
                    )
                    .on_press_maybe(ready.then_some(Message::SelectRemoteDisc(di)))
                    .style(if is_sel {
                        button::primary
                    } else {
                        button::secondary
                    })
                    .padding([6, 8])
                    .width(Length::Fill),
                );
            }
            col = col.push(disc_list);
        }

        col = col.push(text("Force VGA (this launch)").size(12).style(muted_text));
        col = col.push(
            pick_list(
                &ForceVgaChoice::ALL[..],
                Some(ForceVgaChoice::from_option(console.launch_vga_override)),
                Message::LaunchVgaOverride,
            )
            .width(Length::Fill),
        );
        if game.wince {
            col = col.push(
                text("Windows CE discs cannot be VGA-patched.")
                    .size(11)
                    .style(muted_text),
            );
        } else if game.vga == Some(false) || console.launch_vga_override.is_some() {
            let console_default = console.system.as_ref().and_then(|s| s.force_vga).unwrap_or(false);
            let effective = console
                .launch_vga_override
                .or(game.force_vga)
                .unwrap_or(console_default);
            let vga_cable = console.system.as_ref().and_then(|s| s.vga_cable);
            let note = if effective && vga_cable == Some(false) {
                "Effective: On (non-VGA cable attached; won't patch)"
            } else if effective {
                "Effective: On (will patch IP.BIN over VGA cable)"
            } else {
                "Effective: Off"
            };
            col = col.push(text(note).size(11).style(muted_text));
        }

        col = col.push(text("Fast boot (this launch)").size(12).style(muted_text));
        col = col.push(
            pick_list(
                &FastBootChoice::ALL[..],
                Some(FastBootChoice::from_option(
                    console.launch_fast_boot_override,
                )),
                Message::LaunchFastBootOverride,
            )
            .width(Length::Fill),
        );
        if game.wince {
            col = col.push(
                text("Windows CE discs always boot via retail BIOS.")
                    .size(11)
                    .style(muted_text),
            );
        } else {
            let console_default = console
                .system
                .as_ref()
                .and_then(|s| s.fast_boot)
                .unwrap_or(false);
            let effective = console
                .launch_fast_boot_override
                .or(game.fast_boot)
                .unwrap_or(console_default);
            let note = if effective {
                "Effective: Fast boot (skips BIOS swirl & license screen)"
            } else {
                "Effective: Retail BIOS (region-free auto-applied if needed)"
            };
            col = col.push(text(note).size(11).style(muted_text));
        }

        let launch_label = if game.is_multidisc() {
            let lbl = active_disc
                .map(|d| {
                    if d.label.trim().is_empty() {
                        format!("Disc {}", d.disc)
                    } else {
                        d.label.clone()
                    }
                })
                .unwrap_or_else(|| "Disc 1".into());
            format!("Launch {lbl} (slot {launch_slot:02})")
        } else {
            format!("Launch game (slot {launch_slot:02})")
        };

        column![
            scrollable(col).height(Length::Fill),
            control(launch_label, Message::RequestLaunchSlot(launch_slot), ready)
                .width(Length::Fill),
        ]
        .spacing(10)
        .height(Length::Fill)
        .into()
    }

    fn console_vmus_tab<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        match console.vmu_view {
            VmuSubView::Grid => self.vmu_grid_view(console),
            VmuSubView::Files => self.vmu_files_view(console),
            VmuSubView::Customize => self.vmu_customize_view(console),
        }
    }

    fn vmu_grid_view<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let mut grid = Column::new().spacing(10);
        for port in 0..4usize {
            let left = self.vmu_grid_card(console, &console.slots[port * 2]);
            let right = self.vmu_grid_card(console, &console.slots[port * 2 + 1]);
            grid = grid.push(row![left, right].spacing(10));
        }

        let readable = console.readable_slots();
        let mut batch_checks = row![text("Batch slots:").size(13).style(muted_text)]
            .spacing(10)
            .align_y(alignment::Vertical::Center);
        for slot in &readable {
            let s = *slot;
            batch_checks = batch_checks.push(
                checkbox(console.batch_slots.contains(&s))
                    .label(s.to_string())
                    .on_toggle_maybe(ready.then_some(move |c| Message::MarkBatchSlot(s, c)))
                    .size(15)
                    .text_size(13),
            );
        }
        if readable.is_empty() {
            batch_checks = batch_checks.push(text("No readable VMUs").size(12).style(muted_text));
        }

        let upload_slot = console
            .batch_slots
            .first()
            .copied()
            .or_else(|| readable.first().copied());
        let batch_bar = panel(
            row![
                batch_checks,
                iced::widget::space::horizontal().width(Length::Fill),
                control(
                    "Upload .vms…",
                    Message::OpenVmuUpload(upload_slot.unwrap_or(Slot { controller: 0, number: 1 })),
                    ready && upload_slot.is_some(),
                )
                .style(button::secondary),
                control(
                    "Download installed game(s)…",
                    Message::DownloadInstalled,
                    ready && !console.batch_slots.is_empty(),
                )
                .style(button::secondary),
                control("Scan VMUs", Message::RefreshSlots, ready).style(button::secondary),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
        );

        column![scrollable(grid).height(Length::Fill), batch_bar]
            .spacing(10)
            .height(Length::Fill)
            .into()
    }

    fn vmu_grid_card<'a>(
        &'a self,
        _console: &'a ConsoleSession,
        info: &'a SlotInfo,
    ) -> Element<'a, Message> {
        let ready = self.ready();
        let slot = info.slot;

        let vmu_graphic: Element<'a, Message> = if info.presence == SlotPresence::Ready && info.readable
        {
            pixel_art::vmu_shell_view(
                &info.appearance,
                info.vmu_icon.as_ref(),
                false,
                1.5,
                0.0,
                None,
                None,
            )
        } else {
            let warning = info.presence == SlotPresence::Ready && !info.readable;
            pixel_art::vmu_shell_empty_view(warning, 1.5, 0.0, None, None)
        };

        let status_line = match info.presence {
            SlotPresence::NoController => "No controller".into(),
            SlotPresence::Empty => "Empty slot".into(),
            SlotPresence::Ready if !info.readable => "Unformatted / unreadable".into(),
            SlotPresence::Ready if info.capacity_known => {
                format!("{} / {} blocks free", info.free_blocks, info.total_blocks)
            }
            SlotPresence::Ready => "Readable VMU".into(),
        };
        let sub_line = if info.presence == SlotPresence::Ready && info.readable {
            if !info.game_title.is_empty() {
                info.game_title.clone()
            } else if !info.game_name.is_empty() {
                info.game_name.clone()
            } else if info.appearance.has_icondata {
                "Custom icon (ICONDATA_VMS)".into()
            } else {
                format!(
                    "#{} {}",
                    info.appearance.icon_shape,
                    info.appearance.shape_name()
                )
            }
        } else {
            String::new()
        };

        let mut mid = column![
            row![
                text(slot.to_string()).size(16).font(Font {
                    weight: iced::font::Weight::Semibold,
                    ..Font::DEFAULT
                }),
                text(status_line)
                    .size(13)
                    .style(if info.presence == SlotPresence::Ready && !info.readable {
                        warning_text
                    } else {
                        muted_text
                    }),
            ]
            .spacing(8)
            .align_y(alignment::Vertical::Center),
        ]
        .spacing(4)
        .width(Length::Fill);

        if !sub_line.is_empty() {
            mid = mid.push(text(sub_line).size(12).style(muted_text));
        }

        let mut actions = row![].spacing(6);
        if info.presence == SlotPresence::Ready && info.readable {
            actions = actions
                .push(control("Open", Message::OpenVmuSlot(slot), ready))
                .push(
                    control("Customize", Message::OpenCustomizeVmu(slot), ready)
                        .style(button::secondary),
                )
                .push(
                    control("Format", Message::RequestFormatVmu(slot), ready)
                        .style(button::secondary),
                );
        } else if info.presence == SlotPresence::Ready {
            actions = actions.push(
                control("Format VMU", Message::RequestFormatVmu(slot), ready)
                    .style(button::danger),
            );
        }
        mid = mid.push(actions);

        let mut card_row = row![vmu_graphic, mid]
            .spacing(12)
            .align_y(alignment::Vertical::Center);

        if let Some(game_art) = &info.game_icon {
            let frame_idx =
                animation_frame(self.anim_ticks, game_art.frames.len(), game_art.anim_speed);
            if let Some(frame) = game_art.frames.get(frame_idx) {
                card_row = card_row.push(pixel_art::view(
                    frame.clone(),
                    1.5,
                    3.0,
                    Some(Color::from_rgb8(24, 32, 46)),
                    Some(Color::from_rgb8(72, 92, 120)),
                ));
            }
        }

        panel(card_row).width(Length::Fill).into()
    }

    fn vmu_files_view<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let Some(slot) = console.active_slot else {
            return self.vmu_grid_view(console);
        };
        let info = console.slot_info(slot);
        let catalog = console.active_catalog();
        let capacity = match catalog
            .and_then(|c| c.free_blocks.zip(c.total_blocks))
            .or_else(|| info.capacity_known.then_some((info.free_blocks, info.total_blocks)))
        {
            Some((free, total)) => format!("{free} / {total} blocks free"),
            None => "Connected".into(),
        };

        let top_bar = panel(
            row![
                control("← All VMUs", Message::BackToVmuGrid, ready).style(button::secondary),
                text(format!("VMU {slot}")).size(17).font(Font {
                    weight: iced::font::Weight::Semibold,
                    ..Font::DEFAULT
                }),
                text(capacity).size(13).style(muted_text),
                iced::widget::space::horizontal().width(Length::Fill),
                control("Refresh", Message::RefreshFiles, ready).style(button::secondary),
                control("Customize", Message::OpenCustomizeVmu(slot), ready)
                    .style(button::secondary),
                control("Format", Message::RequestFormatVmu(slot), ready).style(button::danger),
            ]
            .spacing(8)
            .align_y(alignment::Vertical::Center),
        );

        let files = catalog.map(|c| c.files.as_slice()).unwrap_or(&[]);
        let show_icons = catalog.is_some_and(|c| {
            c.icons_supported
                || c.files
                    .iter()
                    .any(|f| console.file_list_icon(slot, f, 0).is_some())
        });
        let mut list = Column::new().spacing(4);
        for (index, file) in files.iter().enumerate() {
            let marked = console.selected_files.contains(&index);
            let inspected = console.inspected_file == Some(index);
            let prot = if file.protected { " [Prot]" } else { "" };
            let meta = if file.modified.is_empty() {
                format!("{} · {} blk{prot}", file.kind_label(), file.blocks)
            } else {
                format!(
                    "{} · {} blk{prot} · {}",
                    file.kind_label(),
                    file.blocks,
                    file.modified
                )
            };
            let mut item_row = row![]
                .spacing(8)
                .align_y(alignment::Vertical::Center)
                .width(Length::Fill);
            if show_icons {
                let icon_view: Element<'a, Message> =
                    match console.file_list_icon(slot, file, self.anim_ticks) {
                        Some(icon) => pixel_art::view(
                            icon.clone(),
                            1.0,
                            2.0,
                            Some(Color::from_rgb8(24, 32, 46)),
                            Some(Color::from_rgb8(72, 92, 120)),
                        ),
                    None => container(iced::widget::space::horizontal())
                        .width(36)
                        .height(36)
                        .style(|_| {
                            container::Style::default()
                                .background(Color::from_rgb8(24, 32, 46))
                                .border(
                                    border::rounded(5)
                                        .width(1)
                                        .color(Color::from_rgb8(58, 74, 96)),
                                )
                        })
                        .into(),
                };
                item_row = item_row.push(icon_view);
            }
            item_row = item_row.push(
                column![
                    text(&file.display_name).size(14),
                    text(meta).size(11).style(muted_text),
                ]
                .spacing(2)
                .width(Length::Fill),
            );
            list = list.push(
                row![
                    checkbox(marked)
                        .on_toggle_maybe(ready.then_some(move |c| Message::ToggleMarkFile(index, c)))
                        .size(16),
                    button(item_row)
                        .padding([5, 8])
                        .width(Length::Fill)
                        .style(if inspected {
                            button::primary
                        } else {
                            button::text
                        })
                        .on_press_maybe(ready.then_some(Message::InspectFile(index))),
                ]
                .spacing(6)
                .align_y(alignment::Vertical::Center),
            );
        }
        if files.is_empty() {
            list = list.push(text("No files on this VMU.").size(14).style(muted_text));
        }

        let has_sel = !console.selected_files.is_empty();
        let has_files = !files.is_empty();
        let left_panel = panel(
            column![
                row![
                    text(format!("Files ({})", files.len())).size(15),
                    iced::widget::space::horizontal().width(Length::Fill),
                    control("Select all", Message::MarkAllFiles(true), ready && has_files)
                        .style(button::secondary),
                    control("Clear", Message::MarkAllFiles(false), ready && has_sel)
                        .style(button::secondary),
                ]
                .spacing(6)
                .align_y(alignment::Vertical::Center),
                scrollable(list).height(Length::Fill),
                row![
                    control(
                        "Copy…",
                        Message::OpenTransferDialog {
                            move_files: false,
                            scope: FileActionScope::Checked,
                        },
                        ready && has_sel,
                    )
                    .style(button::secondary),
                    control(
                        "Move…",
                        Message::OpenTransferDialog {
                            move_files: true,
                            scope: FileActionScope::Checked,
                        },
                        ready && has_sel,
                    )
                    .style(button::secondary),
                    control(
                        "Copy all…",
                        Message::OpenTransferDialog {
                            move_files: false,
                            scope: FileActionScope::All,
                        },
                        ready && has_files,
                    )
                    .style(button::secondary),
                    control(
                        "Delete",
                        Message::RequestDeleteFiles(FileActionScope::Checked),
                        ready && has_sel,
                    )
                    .style(button::danger),
                ]
                .spacing(6),
                row![
                    control(
                        "Download selected…",
                        Message::DownloadFiles(FileActionScope::Checked),
                        ready && has_sel,
                    )
                    .style(button::secondary),
                    control(
                        "Download installed game…",
                        Message::DownloadInstalled,
                        ready && files.iter().any(RichFile::is_game),
                    )
                    .style(button::secondary),
                ]
                .spacing(6),
            ]
            .spacing(8)
            .height(Length::Fill),
        )
        .width(Length::FillPortion(6))
        .height(Length::Fill);

        let right_tabs = row![
            control(
                "Details",
                Message::SelectVmuRightPane(VmuRightPane::Details),
                ready,
            )
            .style(if console.vmu_right_pane == VmuRightPane::Details {
                button::primary
            } else {
                button::secondary
            }),
            control(
                "VMS Header",
                Message::SelectVmuRightPane(VmuRightPane::Header),
                ready,
            )
            .style(if console.vmu_right_pane == VmuRightPane::Header {
                button::primary
            } else {
                button::secondary
            }),
            control(
                format!("Upload ({})", console.uploads.len()),
                Message::SelectVmuRightPane(VmuRightPane::Upload),
                ready,
            )
            .style(if console.vmu_right_pane == VmuRightPane::Upload {
                button::primary
            } else {
                button::secondary
            }),
        ]
        .spacing(6);

        let right_body = match console.vmu_right_pane {
            VmuRightPane::Details => self.vmu_details_pane(console),
            VmuRightPane::Header => self.vmu_header_pane(console),
            VmuRightPane::Upload => self.vmu_upload_pane(console),
        };

        let has_inspected = console
            .inspected_file
            .and_then(|i| files.get(i))
            .is_some();
        let mut right_col = column![right_tabs, scrollable(right_body).height(Length::Fill)]
            .spacing(10)
            .height(Length::Fill);
        if console.vmu_right_pane != VmuRightPane::Upload {
            right_col = right_col.push(
                row![
                    control(
                        "Copy…",
                        Message::OpenTransferDialog {
                            move_files: false,
                            scope: FileActionScope::Inspected,
                        },
                        ready && has_inspected,
                    )
                    .style(button::secondary),
                    control(
                        "Move…",
                        Message::OpenTransferDialog {
                            move_files: true,
                            scope: FileActionScope::Inspected,
                        },
                        ready && has_inspected,
                    )
                    .style(button::secondary),
                    control(
                        "Download…",
                        Message::DownloadFiles(FileActionScope::Inspected),
                        ready && has_inspected,
                    )
                    .style(button::secondary),
                    control(
                        "Delete",
                        Message::RequestDeleteFiles(FileActionScope::Inspected),
                        ready && has_inspected,
                    )
                    .style(button::danger),
                ]
                .spacing(6),
            );
        }

        let right_panel = panel(right_col)
            .width(Length::FillPortion(5))
            .height(Length::Fill);

        column![
            top_bar,
            row![left_panel, right_panel]
                .spacing(10)
                .height(Length::Fill),
        ]
        .spacing(10)
        .height(Length::Fill)
        .into()
    }

    fn vmu_details_pane<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let Some(details) = console.active_file_details() else {
            let msg = if console.inspected_file.is_some() {
                "Loading VMS artwork and metadata…"
            } else {
                "Click any file on the left to inspect its VMS artwork and metadata."
            };
            return text(msg).size(13).style(muted_text).into();
        };
        let ready = self.ready();

        let mut col = Column::new().spacing(8);

        let mut art_row = row![].spacing(12).align_y(alignment::Vertical::Center);
        if !details.icons.is_empty() {
            let frame_idx = animation_frame(
                self.anim_ticks,
                details.icons.len(),
                details.icon_anim_speed,
            );
            let mut icon_menu = Column::new().spacing(2).push(context_menu_item(
                "Save As…",
                Message::SaveArtAs(SaveArtTarget::Icon {
                    frame: frame_idx,
                    animated_gif: false,
                }),
            ));
            if details.icons.len() > 1 {
                icon_menu = icon_menu.push(context_menu_item(
                    "Save Animated GIF…",
                    Message::SaveArtAs(SaveArtTarget::Icon {
                        frame: frame_idx,
                        animated_gif: true,
                    }),
                ));
            }
            art_row = art_row.push(context_menu::view(
                pixel_art::view(
                    details.icons[frame_idx].clone(),
                    2.0,
                    4.0,
                    Some(Color::from_rgb8(26, 34, 48)),
                    Some(Color::from_rgb8(82, 100, 126)),
                ),
                context_menu_card(icon_menu),
                ready,
            ));
        }
        if let Some(eye) = &details.eyecatch {
            let eye_menu = Column::new().spacing(2).push(context_menu_item(
                "Save As…",
                Message::SaveArtAs(SaveArtTarget::Eyecatch),
            ));
            art_row = art_row.push(context_menu::view(
                pixel_art::view(
                    eye.clone(),
                    2.0,
                    4.0,
                    Some(Color::from_rgb8(26, 34, 48)),
                    Some(Color::from_rgb8(82, 100, 126)),
                ),
                context_menu_card(eye_menu),
                ready,
            ));
        }
        if !details.icons.is_empty() || details.eyecatch.is_some() {
            col = col.push(art_row).push(
                text("Right-click artwork to save as an image.")
                    .size(11)
                    .style(muted_text),
            );
        }

        col = col
            .push(text(&details.file.display_name).size(16).font(Font {
                weight: iced::font::Weight::Semibold,
                ..Font::DEFAULT
            }))
            .push(
                text(format!(
                    "{} · {} block(s) · {}",
                    details.file.kind_label(),
                    details.file.blocks,
                    if details.file.protected {
                        "Copy protected"
                    } else {
                        "Copyable"
                    }
                ))
                .size(13)
                .style(muted_text),
            );

        if !details.file.modified.is_empty() {
            col = col.push(text(format!("Modified: {}", details.file.modified)).size(13));
        }
        if !details.short_description.is_empty() {
            col = col.push(text(format!("Short title: {}", details.short_description)).size(13));
        }
        if !details.long_description.is_empty() {
            col = col.push(text(format!("Description: {}", details.long_description)).size(13));
        }
        if !details.application.is_empty() {
            col = col.push(text(format!("Application: {}", details.application)).size(13));
        }
        if details.kind == DetailsKind::IconData {
            col = col.push(
                text("Format: Dreamcast BIOS custom VMU icon (ICONDATA_VMS)")
                    .size(12)
                    .style(muted_text),
            );
        } else if !details.has_header {
            col = col.push(
                text("This file does not have a standard 128-byte VMS header.")
                    .size(12)
                    .style(muted_text),
            );
        }
        if details.artwork_truncated {
            col = col.push(
                text("Note: VMS artwork appears truncated or invalid.")
                    .size(12)
                    .style(warning_text),
            );
        }
        col.into()
    }

    fn vmu_header_pane<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let Some(details) = console.active_file_details() else {
            let msg = if console.inspected_file.is_some() {
                "Loading VMS header…"
            } else {
                "Click any file on the left to inspect its raw VMS header fields."
            };
            return text(msg).size(13).style(muted_text).into();
        };
        if !details.has_header {
            return text("No standard VMS header for this file.")
                .size(13)
                .style(muted_text)
                .into();
        }
        let eye_desc = match details.eyecatch_type {
            0 => "None (0)",
            1 => "16-bit ARGB4444 (1)",
            2 => "256-color paletted (2)",
            3 => "16-color paletted (3)",
            _ => "Unknown",
        };
        let reserved_hex: String = details
            .reserved
            .iter()
            .map(|b| format!("{b:02X}"))
            .collect::<Vec<_>>()
            .join(" ");
        let palette_hex: String = details
            .icon_palette
            .iter()
            .map(|w| format!("{w:04X}"))
            .collect::<Vec<_>>()
            .join(" ");

        column![
            text(format!("Filename hex: {}", details.file.name_hex())).size(12),
            text(format!("Header offset: {} block(s)", details.header_offset)).size(13),
            text(format!("Icon frames: {}", details.icon_count)).size(13),
            text(format!(
                "Animation speed: {} tick(s) (1/30s)",
                details.icon_anim_speed
            ))
            .size(13),
            text(format!("Eyecatch type: {eye_desc}")).size(13),
            text(format!("CRC-16: 0x{:04X}", details.crc)).size(13),
            text(format!("Data length: {} bytes", details.data_length)).size(13),
            text("Palette (ARGB4444):").size(12).style(muted_text),
            text(palette_hex).size(11),
            text("Reserved (20 bytes):").size(12).style(muted_text),
            text(reserved_hex).size(11),
        ]
        .spacing(6)
        .into()
    }

    fn vmu_upload_pane<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let readable = console.readable_slots();
        let mut staged = Column::new().spacing(6);
        for (index, upload) in console.uploads.iter().enumerate() {
            let fname = upload
                .path
                .file_name()
                .map(|n| n.to_string_lossy().into_owned())
                .unwrap_or_else(|| upload.path.display().to_string());
            staged = staged.push(
                row![
                    text(fname).size(13).width(Length::Fill),
                    pick_list(readable.clone(), upload.slot, move |slot| {
                        Message::UploadSlot(index, slot)
                    })
                    .placeholder("Auto")
                    .width(78),
                    control("×", Message::RemoveUpload(index), ready).style(button::secondary),
                ]
                .spacing(6)
                .align_y(alignment::Vertical::Center),
            );
        }
        if console.uploads.is_empty() {
            staged = staged.push(
                text("Choose one or more .vms files to upload to this Dreamcast.")
                    .size(13)
                    .style(muted_text),
            );
        }

        let mut col = column![
            control("Choose .vms files…", Message::BrowseUploads, ready).style(button::secondary),
            staged,
            checkbox(console.upload_data)
                .label("Install as data file")
                .on_toggle_maybe(ready.then_some(Message::UploadData)),
            checkbox(console.upload_replace)
                .label("Replace existing file or game")
                .on_toggle_maybe(ready.then_some(Message::UploadReplace)),
        ]
        .spacing(8);

        if console.uploads.len() <= 1 {
            col = col.push(
                text_input("Optional on-card filename (max 12 ASCII)", &console.upload_name)
                    .on_input(Message::UploadName),
            );
        }

        col = col.push(control(
            "Upload to VMU",
            Message::UploadRun,
            ready && !console.uploads.is_empty(),
        ));
        col.into()
    }

    fn vmu_customize_view<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let Some(slot) = console.customize_slot.or(console.active_slot) else {
            return self.vmu_grid_view(console);
        };
        let info = console.slot_info(slot);
        let app = console.customize_appearance.unwrap_or(info.appearance);

        let show_custom = app.has_icondata && !console.customize_clear_icondata;
        let preview_icon = if show_custom {
            info.vmu_icon.clone()
        } else {
            console
                .bios_icon_cache
                .get(&app.icon_shape)
                .copied()
                .map(VmuIconArt::Mono)
        };

        let preview_widget: Element<'a, Message> = pixel_art::vmu_shell_view(
            &app,
            preview_icon.as_ref(),
            true,
            2.0,
            1.0,
            Some(Color::from_rgb8(38, 46, 60)),
            Some(Color::from_rgb8(90, 108, 134)),
        );

        let back_msg = if console.active_slot == Some(slot) {
            Message::OpenVmuSlot(slot)
        } else {
            Message::BackToVmuGrid
        };

        let current_preset = if !app.use_custom_color {
            Some("Default".to_owned())
        } else {
            vmu_icon::COLOR_PRESETS
                .iter()
                .skip(1)
                .find(|p| {
                    p.red == app.red
                        && p.green == app.green
                        && p.blue == app.blue
                        && p.alpha == app.alpha
                })
                .map(|p| p.name.to_owned())
        };

        let mut controls = column![
            row![
                text("Built-in BIOS icon").size(14).width(150),
                pick_list(
                    &self.vmu_shape_options[..],
                    console.customize_shape_choice.as_ref(),
                    Message::VmuShapeChoice,
                )
                .width(240),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
            row![
                text("Color preset").size(14).width(150),
                pick_list(
                    &self.vmu_preset_options[..],
                    current_preset,
                    Message::VmuColorPreset,
                )
                .placeholder("Custom")
                .width(200),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
            row![
                text("Custom color").size(14).width(150),
                text_input("#RRGGBB, #RRGGBBAA, or default", &console.customize_color_input)
                    .on_input(Message::VmuColorInput)
                    .width(240),
            ]
            .spacing(10)
            .align_y(alignment::Vertical::Center),
        ]
        .spacing(10);

        if app.has_icondata {
            controls = controls.push(
                checkbox(console.customize_clear_icondata)
                    .label("Remove ICONDATA_VMS on Apply (restore built-in BIOS icon)")
                    .on_toggle_maybe(ready.then_some(Message::VmuClearIconData)),
            );
        }

        controls = controls
            .push(
                row![
                    control("Apply icon & color", Message::ApplyVmuAppearance, ready),
                    control(
                        "Remove ICONDATA_VMS now",
                        Message::ClearCustomIconNow,
                        ready && app.has_icondata,
                    )
                    .style(button::secondary),
                ]
                .spacing(8),
            )
            .push(iced::widget::space::vertical().height(10))
            .push(text("Custom image icon (ICONDATA_VMS)").size(15))
            .push(
                text("Import PNG, JPEG, GIF, BMP, WebP, ICO, PPM/PGM, or a raw ICONDATA_VMS file. Converted automatically to a 16-color icon + 1-bit VMU LCD bitmap.")
                    .size(12)
                    .style(muted_text),
            )
            .push(
                row![
                    checkbox(console.vmu_invert_lcd)
                        .label("Invert monochrome LCD")
                        .on_toggle_maybe(ready.then_some(Message::VmuInvertLcd)),
                    control("Import custom image…", Message::BrowseCustomIcon, ready)
                        .style(button::secondary),
                ]
                .spacing(12)
                .align_y(alignment::Vertical::Center),
            );

        column![
            panel(
                row![
                    control("← Back", back_msg, ready).style(button::secondary),
                    text(format!("Customize VMU {slot}")).size(17).font(Font {
                        weight: iced::font::Weight::Semibold,
                        ..Font::DEFAULT
                    }),
                    iced::widget::space::horizontal().width(Length::Fill),
                ]
                .spacing(10)
                .align_y(alignment::Vertical::Center),
            ),
            panel(
                row![
                    column![
                        preview_widget,
                        text(if show_custom {
                            "ICONDATA_VMS".into()
                        } else {
                            format!("#{} {}", app.icon_shape, app.shape_name())
                        })
                        .size(13),
                        text(app.color_summary()).size(12).style(muted_text),
                    ]
                    .spacing(6)
                    .align_x(alignment::Horizontal::Center)
                    .width(180),
                    controls.width(Length::Fill),
                ]
                .spacing(20)
                .align_y(alignment::Vertical::Top),
            )
            .height(Length::Fill),
        ]
        .spacing(10)
        .height(Length::Fill)
        .into()
    }

    fn console_connection_tab<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let net_card = if let Some(sys) = &console.system {
            let state = if sys.net_ready {
                "Ready"
            } else if sys.waiting_dial {
                "Ready to dial DreamPi"
            } else if sys.network == NetworkKind::Modem && sys.modem_connected {
                "Connecting"
            } else if sys.network == NetworkKind::Ethernet {
                "No IP address"
            } else {
                "Unavailable"
            };
            let detail = if let Some(ip) = &sys.ip {
                format!("IP address: {ip} (TCP {DEFAULT_PORT})")
            } else if sys.waiting_dial {
                "Press A on the Dreamcast controller to dial DreamPi.".into()
            } else {
                "No active IPv4 address.".into()
            };
            let mut net_col = column![
                row![
                    text(sys.network.to_string()).size(16).width(Length::Fill),
                    text(state).size(13).style(muted_text),
                ],
                text(detail).size(13).style(muted_text),
            ]
            .spacing(6);
            if let Some(mac) = &sys.mac {
                net_col = net_col.push(
                    text(format!("MAC address: {mac}"))
                        .size(13)
                        .style(muted_text),
                );
            }
            if let Some(host) = &sys.hostname {
                net_col = net_col.push(
                    text(format!("Hostname (Flash 0xE0): {host}"))
                        .size(13)
                        .style(muted_text),
                );
            }
            panel(net_col)
        } else {
            panel(
                column![
                    text("Network").size(16),
                    text("Detailed receiver status requires a current DreamPilot receiver.")
                        .size(13)
                        .style(muted_text),
                ]
                .spacing(6),
            )
        };

        let serial_card = panel(
            column![
                text("Dreamcast rear serial port").size(16),
                text(
                    console
                        .system
                        .as_ref()
                        .map(|s| s.serial.to_string())
                        .unwrap_or_else(|| "Unknown (older receiver)".into())
                )
                .size(13)
                .style(muted_text),
            ]
            .spacing(6),
        );

        let id_text = console
            .receiver_id
            .map(|id| id.iter().map(|b| format!("{b:02x}")).collect::<String>())
            .unwrap_or_else(|| "Unavailable".into());

        let mut session_col = column![
            text("Console & connection").size(16),
            text(format!("Endpoint: {}", console.endpoint)).size(13),
        ]
        .spacing(6);
        if let Some(name) = console.console_name() {
            session_col = session_col.push(text(format!("DreamPilot name: {name}")).size(13));
        }
        if let Some(host) = console.hostname() {
            session_col = session_col.push(text(format!("Hostname: {host}")).size(13));
        }
        if let Some(cid) = console.console_id_hex() {
            session_col = session_col.push(
                text(format!("64-bit Console ID: {cid}"))
                    .size(13)
                    .style(muted_text),
            );
        }
        if let Some(mac) = console.mac() {
            session_col = session_col.push(
                text(format!("MAC address: {mac}"))
                    .size(13)
                    .style(muted_text),
            );
        }
        session_col = session_col
            .push(
                text(format!("Session ID: {id_text}"))
                    .size(13)
                    .style(muted_text),
            )
            .push(
                text(format!(
                    "GDEMU: {}",
                    console.system.as_ref().map_or("Unknown", |s| if s.gdemu {
                        "Detected"
                    } else {
                        "Not detected"
                    })
                ))
                .size(13)
                .style(muted_text),
            )
            .push(
                row![
                    control("Reconnect / Refresh", Message::RefreshConsole, ready)
                        .style(button::secondary),
                    control(
                        "Disconnect console",
                        Message::DisconnectConsole(console.id),
                        ready,
                    )
                    .style(button::danger),
                ]
                .spacing(8),
            );
        let session_card = panel(session_col);

        scrollable(column![net_card, serial_card, session_card].spacing(10))
            .height(Length::Fill)
            .into()
    }

    fn console_system_tab<'a>(&'a self, console: &'a ConsoleSession) -> Element<'a, Message> {
        let ready = self.ready();
        let has_syst = console.system.is_some();
        let sys = console.system.as_ref();

        let clock_status = sys
            .map(|s| s.clock_status.to_string())
            .unwrap_or_else(|| "Unknown (older receiver)".into());
        let ntp_enabled = sys.map(|s| s.ntp_enabled);
        let current_time = sys
            .and_then(|s| s.local_time)
            .map_or_else(|| "Unknown".into(), |dt| dt.to_string());
        let cp_enabled = console.current_checkpoint();
        let cp_summary = sys
            .map(SystemState::checkpoint_summary)
            .unwrap_or_else(|| match cp_enabled {
                Some(true) => "On",
                Some(false) => "Off",
                None => "Unknown",
            });

        let valid_name = system::validate_console_name(&console.name_input).is_ok();
        let name_changed = system::validate_console_name(&console.name_input)
            .ok()
            .as_deref()
            != Some(console.console_name().unwrap_or(""));
        let valid_host = system::validate_hostname(&console.hostname_input).is_ok();
        let host_changed = system::validate_hostname(&console.hostname_input)
            .ok()
            .as_deref()
            != Some(console.hostname().unwrap_or(""));

        let identity_panel = panel(
            column![
                text("Console identity").size(16),
                row![
                    text("DreamPilot name").size(14).width(140),
                    text_input("Optional display name (up to 32 chars)", &console.name_input)
                        .on_input(Message::ConsoleNameInput)
                        .on_submit_maybe(
                            (ready && has_syst && valid_name && name_changed)
                                .then_some(Message::ApplyConsoleName),
                        )
                        .width(Length::Fill),
                    control(
                        "Save",
                        Message::ApplyConsoleName,
                        ready && has_syst && valid_name && name_changed,
                    ),
                    control(
                        "Clear",
                        Message::ClearConsoleName,
                        ready && has_syst && console.console_name().is_some(),
                    )
                    .style(button::secondary),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Hostname").size(14).width(140),
                    text_input("Optional ISP/KOS hostname (up to 23 chars)", &console.hostname_input)
                        .on_input(Message::HostnameInput)
                        .on_submit_maybe(
                            (ready && has_syst && valid_host && host_changed)
                                .then_some(Message::ApplyHostname),
                        )
                        .width(Length::Fill),
                    control(
                        "Save",
                        Message::ApplyHostname,
                        ready && has_syst && valid_host && host_changed,
                    ),
                    control(
                        "Clear",
                        Message::ClearHostname,
                        ready && has_syst && console.hostname().is_some(),
                    )
                    .style(button::secondary),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                text("DreamPilot name is stored in game settings flash (partition 3). Hostname is stored in Sega/KOS ISP flash block 0xE0 (partition 2).")
                    .size(12)
                    .style(muted_text),
            ]
            .spacing(10),
        );

        let clock_panel = panel(
            column![
                text("Clock").size(16),
                row![
                    text("Clock sync").size(14).width(140),
                    text(clock_status).size(14).width(Length::Fill),
                    control(
                        "NTP",
                        Message::SetClockNtp(true),
                        ready && has_syst && ntp_enabled != Some(true),
                    )
                    .style(if ntp_enabled == Some(true) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    control(
                        "Manual",
                        Message::SetClockNtp(false),
                        ready && has_syst && ntp_enabled != Some(false),
                    )
                    .style(if ntp_enabled == Some(false) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Date & time").size(14).width(140),
                    text(current_time).size(14).width(140),
                    text_input("YYYY-MM-DD HH:MM", &console.clock_input)
                        .on_input(Message::ClockInput)
                        .width(Length::Fill),
                    control(
                        "Set manual time",
                        Message::ApplyManualClock,
                        ready && has_syst && LocalDateTime::parse(&console.clock_input).is_ok(),
                    )
                    .style(button::secondary),
                    control(
                        "Use computer time",
                        Message::SyncClockToComputer,
                        ready && has_syst,
                    )
                    .style(button::secondary),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("BIOS checkpoint").size(14).width(140),
                    text(cp_summary).size(14).style(muted_text).width(Length::Fill),
                    control(
                        "On",
                        Message::SetCheckpoint(true),
                        ready && cp_enabled != Some(true),
                    )
                    .style(if cp_enabled == Some(true) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    control(
                        "Off",
                        Message::SetCheckpoint(false),
                        ready && cp_enabled != Some(false),
                    )
                    .style(if cp_enabled == Some(false) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
            ]
            .spacing(10),
        );

        let bios_ok = sys.is_some_and(|s| s.bios_available);
        let bios_panel = panel(
            column![
                text("BIOS settings").size(16),
                row![
                    text("Language").size(14).width(140),
                    pick_list(
                        &BiosLanguage::ALL[..],
                        sys.filter(|s| s.bios_available).map(|s| s.language),
                        Message::SetBiosLanguage,
                    )
                    .placeholder(if has_syst { "Unavailable" } else { "Older receiver" })
                    .width(160),
                    iced::widget::space::horizontal().width(Length::Fill),
                    text("Audio").size(14),
                    control(
                        "Stereo",
                        Message::SetBiosAudio(true),
                        ready && bios_ok && sys.is_some_and(|s| !s.stereo),
                    )
                    .style(if bios_ok && sys.is_some_and(|s| s.stereo) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    control(
                        "Mono",
                        Message::SetBiosAudio(false),
                        ready && bios_ok && sys.is_some_and(|s| s.stereo),
                    )
                    .style(if bios_ok && sys.is_some_and(|s| !s.stereo) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Auto start").size(14).width(140),
                    control(
                        "On",
                        Message::SetBiosAutostart(true),
                        ready && bios_ok && sys.is_some_and(|s| !s.autostart),
                    )
                    .style(if bios_ok && sys.is_some_and(|s| s.autostart) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    control(
                        "Off",
                        Message::SetBiosAutostart(false),
                        ready && bios_ok && sys.is_some_and(|s| s.autostart),
                    )
                    .style(if bios_ok && sys.is_some_and(|s| !s.autostart) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    iced::widget::space::horizontal().width(Length::Fill),
                    control(
                        "Exit to Dreamcast BIOS",
                        Message::RequestExitBios,
                        ready && has_syst,
                    )
                    .style(button::danger),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
            ]
            .spacing(10),
        );

        let force_vga = sys.and_then(|s| s.force_vga);
        let fast_boot = sys.and_then(|s| s.fast_boot);
        let games_view = sys.and_then(|s| s.games_view);
        let vga_cable_label = match sys.and_then(|s| s.vga_cable) {
            Some(true) => "VGA cable detected",
            Some(false) => "Non-VGA cable (Composite / RGB / S-Video)",
            None => "Unknown (older receiver)",
        };
        let display_panel = panel(
            column![
                text("Display & GDEMU").size(16),
                row![
                    text("AV cable").size(14).width(140),
                    text(vga_cable_label).size(14).style(muted_text),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Force VGA").size(14).width(140),
                    text(match force_vga {
                        Some(true) => "On (non-VGA discs)",
                        Some(false) => "Off",
                        None => "Unavailable (older receiver)",
                    })
                    .size(14)
                    .style(muted_text)
                    .width(Length::Fill),
                    control(
                        "On",
                        Message::SetForceVga(true),
                        ready && force_vga.is_some_and(|v| !v),
                    )
                    .style(if force_vga == Some(true) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    control(
                        "Off",
                        Message::SetForceVga(false),
                        ready && force_vga == Some(true),
                    )
                    .style(if force_vga == Some(false) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Fast boot").size(14).width(140),
                    text(match fast_boot {
                        Some(true) => "On (skip intro)",
                        Some(false) => "Off (retail BIOS)",
                        None => "Unavailable (older receiver)",
                    })
                    .size(14)
                    .style(muted_text)
                    .width(Length::Fill),
                    control(
                        "On",
                        Message::SetFastBoot(true),
                        ready && fast_boot.is_some_and(|v| !v),
                    )
                    .style(if fast_boot == Some(true) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                    control(
                        "Off",
                        Message::SetFastBoot(false),
                        ready && fast_boot == Some(true),
                    )
                    .style(if fast_boot == Some(false) {
                        button::primary
                    } else {
                        button::secondary
                    }),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Default games view").size(14).width(140),
                    pick_list(
                        &GamesLayout::ALL[..],
                        games_view,
                        Message::SetGamesView,
                    )
                    .placeholder(if has_syst {
                        "Older receiver"
                    } else {
                        "Unavailable"
                    })
                    .width(160),
                    text("Default Dreamcast Games tab layout (press Start on controller to switch temporarily).")
                        .size(12)
                        .style(muted_text)
                        .width(Length::Fill),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                text("Region-free patching is automatic for out-of-region discs. Fast boot skips the BIOS swirl and license screen (Windows CE discs automatically use the retail BIOS). Force VGA patches IP.BIN in RAM when launching non-VGA discs over a VGA cable.")
                    .size(12)
                    .style(muted_text),
            ]
            .spacing(10),
        );

        let mut zones = Column::new().spacing(2);
        let valid_offset = timezone::parse_offset(&console.timezone_offset).is_ok();
        let mut visible = 0;
        for name in timezone::names()
            .filter(|zone| timezone::matches_search(zone, &console.timezone_search))
        {
            visible += 1;
            let selected = console.timezone_choice.as_deref() == Some(name);
            zones = zones.push(
                control(name, Message::ChooseTimeZone(name.to_owned()), ready)
                    .style(if selected {
                        button::primary
                    } else {
                        button::text
                    })
                    .width(Length::Fill),
            );
        }
        if visible == 0 {
            zones = zones.push(
                text("No time zones match your search.")
                    .size(13)
                    .style(muted_text),
            );
        }

        let tz_panel = panel(
            column![
                row![
                    text("Time zone").size(16),
                    text(console.current_timezone().unwrap_or("Unknown"))
                        .size(14)
                        .style(muted_text),
                    iced::widget::space::horizontal().width(Length::Fill),
                    text_input("+05:30", &console.timezone_offset)
                        .on_input(Message::TimeZoneOffset)
                        .width(100),
                    control(
                        "Apply offset",
                        Message::ApplyTimeZoneOffset,
                        ready && valid_offset,
                    )
                    .style(button::secondary),
                ]
                .spacing(8)
                .align_y(alignment::Vertical::Center),
                row![
                    text_input("Search IANA time zones", &console.timezone_search)
                        .on_input(Message::TimeZoneSearch)
                        .width(Length::Fill),
                    control(
                        "Apply zone",
                        Message::ApplyTimeZone,
                        ready && console.timezone_choice.is_some(),
                    ),
                ]
                .spacing(8),
                scrollable(zones).height(Length::Fill),
            ]
            .spacing(8)
            .height(Length::Fill),
        )
        .height(Length::Fixed(240.0));

        scrollable(
            column![identity_panel, clock_panel, bios_panel, display_panel, tz_panel].spacing(10),
        )
        .height(Length::Fill)
        .into()
    }

    // ---------- SD Card page (preserved from previous GUI) ----------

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
        let has_any_cover = card.games.iter().any(|g| g.cover.is_some());
        for (index, game) in card.games.iter().enumerate() {
            if !self.card_filter.matches_meta(
                game.favorite,
                game.vga,
                game.wince,
                game.is_multidisc(),
                &game.collections,
            ) {
                continue;
            }
            let (s0, s1) = card.slot_range(index);
            if !query.is_empty()
                && !game.title.to_lowercase().contains(&query)
                && !game
                    .product_id
                    .as_deref()
                    .is_some_and(|p| p.to_lowercase().contains(&query))
                && !game
                    .maker
                    .as_deref()
                    .is_some_and(|m| m.to_lowercase().contains(&query))
                && !game
                    .release_date
                    .as_deref()
                    .is_some_and(|d| d.to_lowercase().contains(&query))
                && !game
                    .version
                    .as_deref()
                    .is_some_and(|v| v.to_lowercase().contains(&query))
                && !game
                    .collections
                    .iter()
                    .any(|collection| collection.to_lowercase().contains(&query))
                && !(s0..=s1).any(|s| s.to_string().contains(&query))
            {
                continue;
            }
            visible += 1;
            let selected = self.card_game == Some(index);
            let slot_text = if s0 == s1 {
                format!("{s0:02}")
            } else {
                format!("{s0:02}–{s1:02}")
            };
            let mut label = column![text(&game.title).size(15)]
                .spacing(2)
                .width(Length::Fill);
            let mut meta = Vec::new();
            if game.is_multidisc() {
                meta.push(format!("{} discs", game.discs.len()));
            }
            if let Some(region) = &game.region {
                meta.push(region.clone());
            }
            if let Some(year) = game
                .release_date
                .as_deref()
                .and_then(|d| d.get(..4))
                .filter(|y| y.bytes().all(|b| b.is_ascii_digit()))
            {
                meta.push(year.to_owned());
            }
            if game.vga == Some(false) {
                meta.push("No VGA".to_owned());
            }
            if game.wince {
                meta.push("WinCE".to_owned());
            }
            if let Some(pid) = &game.product_id {
                meta.push(pid.clone());
            }
            if !game.collections.is_empty() {
                meta.push(game.collections.join(" · "));
            }
            if game.discs.iter().any(|d| d.pending_import().is_some()) {
                meta.push("Staged".to_owned());
            }
            if !meta.is_empty() {
                label = label.push(text(meta.join("  ·  ")).size(12).style(muted_text));
            }
            let mut row_items = row![text(slot_text).size(12).width(52)]
                .spacing(6)
                .align_y(alignment::Vertical::Center);
            if has_any_cover {
                let thumb: Element<'_, Message> = if let Some(cover) = &game.cover {
                    pixel_art::view(
                        cover.thumb.clone(),
                        1.0,
                        0.0,
                        Some(Color::from_rgb(0.28, 0.33, 0.42)),
                        None,
                    )
                } else {
                    iced::widget::space::horizontal().width(28).into()
                };
                row_items = row_items.push(thumb);
            }
            row_items = row_items.push(label).push(
                text(if game.favorite { "★" } else { "" })
                    .size(14)
                    .width(18),
            );
            games = games.push(
                button(row_items)
                    .on_press_maybe(ready.then_some(Message::SelectCardGame(index)))
                    .style(if selected {
                        button::primary
                    } else {
                        button::text
                    })
                    .width(Length::Fill)
                    .padding([7, 7]),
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
        let total_slots = card.total_slots();
        let count_label = if total_slots != card.games.len() {
            format!("{visible} of {} ({total_slots} discs)", card.games.len())
        } else {
            format!("{visible} of {}", card.games.len())
        };
        let library = panel(
            column![
                row![
                    text_input(
                        "Search titles, makers, dates, serials, slots, or collections",
                        &self.card_search
                    )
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
                    .width(142),
                    pick_list(
                        if ready && card.games.len() > 1 {
                            &CARD_SORTS[..]
                        } else {
                            &[]
                        },
                        None::<GameSort>,
                        Message::SortCardGames,
                    )
                    .placeholder("Sort card…")
                    .width(132),
                    control(
                        "Group multi-disc",
                        Message::GroupMultiDisc,
                        ready && card.games.len() > 1
                    )
                    .style(button::secondary),
                    iced::widget::space::horizontal().width(Length::Fill),
                    text(count_label).size(12).style(muted_text),
                ]
                .spacing(6)
                .align_y(alignment::Vertical::Center),
                row![
                    text("Covers:").size(12).style(muted_text),
                    control(
                        "From discs",
                        Message::ExtractDiscCovers,
                        ready && !card.games.is_empty()
                    )
                    .style(button::secondary),
                    control(
                        "BOX.DAT…",
                        Message::ImportCoversBoxDat,
                        ready && !card.games.is_empty()
                    )
                    .style(button::secondary),
                    control(
                        "Folder…",
                        Message::ImportCoversFolder,
                        ready && !card.games.is_empty()
                    )
                    .style(button::secondary),
                ]
                .spacing(6)
                .align_y(alignment::Vertical::Center),
                scrollable(games).height(Length::Fill),
            ]
            .height(Length::Fill)
            .spacing(8),
        )
        .width(Length::Fill);
        let inspector = panel(self.card_inspector(card))
            .width(305)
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
                    Message::RequestSaveCard,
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
                    .style(if self.dirty { warning_text } else { muted_text }),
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
        let (s0, s1) = card.slot_range(index);
        let slot_summary = if s0 == s1 {
            let orig = game.first_slot();
            if orig != s0 {
                format!("Slot {s0:02} (was {orig:02})")
            } else {
                format!("Slot {s0:02}")
            }
        } else {
            format!("Slots {s0:02}–{s1:02} ({} discs)", game.discs.len())
        };

        let mut meta_bits = vec![slot_summary];
        if let Some(pid) = &game.product_id {
            meta_bits.push(pid.clone());
        }
        if let Some(region) = &game.region {
            meta_bits.push(format!("Region {region}"));
        }

        let mut body = Column::new()
            .spacing(9)
            .push(text("Game details").size(18))
            .push(text(meta_bits.join(" · ")).size(12).style(muted_text));

        if !game.is_multidisc() {
            if let Some(pending) = game.discs.first().and_then(|d| d.pending_import()) {
                let name = pending
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or("new image");
                body = body.push(
                    text(format!("Pending image: {name}"))
                        .size(12)
                        .style(warning_text),
                );
            }
        }

        let mut release_bits = Vec::new();
        if let Some(date) = &game.release_date {
            release_bits.push(date.clone());
        }
        if let Some(version) = &game.version {
            release_bits.push(version.clone());
        }
        if !release_bits.is_empty() {
            body = body.push(text(release_bits.join(" · ")).size(12).style(muted_text));
        }
        if let Some(maker) = &game.maker {
            body = body.push(text(format!("Maker: {maker}")).size(12).style(muted_text));
        }
        if let Some(video) = format_video_summary(game.vga, game.wince) {
            let style = if game.vga == Some(false) {
                warning_text
            } else {
                muted_text
            };
            body = body.push(text(format!("Video: {video}")).size(12).style(style));
        }
        if let Some(mask) = game.peripherals {
            let names = card::peripheral_names(mask);
            if !names.is_empty() {
                body = body.push(
                    text(format!("Peripherals: {}", names.join(", ")))
                        .size(12)
                        .style(muted_text),
                );
            }
        }

        // Cover art preview & controls
        if let Some(cover) = &game.cover {
            body = body.push(
                container(pixel_art::cover_view(
                    &cover.preview,
                    256.0,
                    2.0,
                    Some(Color::from_rgb(0.28, 0.33, 0.42)),
                    Some(Color::from_rgb(0.12, 0.15, 0.21)),
                ))
                .width(Length::Fill)
                .center_x(Length::Fill),
            );
        } else {
            body = body.push(
                text("No cover art")
                    .size(12)
                    .style(muted_text),
            );
        }
        body = body.push(
            row![
                control("Set…", Message::BrowseGameCover, ready).style(button::secondary),
                control("From disc", Message::ExtractGameCover, ready).style(button::secondary),
                control(
                    "Clear",
                    Message::ClearGameCover,
                    ready && game.cover.is_some()
                )
                .style(button::secondary),
            ]
            .spacing(6),
        );

        body = body
            .push(text("Title").size(13))
            .push(text_input("Game title", &game.title).on_input(Message::ChangeTitle))
            .push(
                checkbox(game.favorite)
                    .label("Favorite")
                    .on_toggle(Message::ChangeFavorite),
            )
            .push(text("Collections").size(13))
            .push(
                text_input("Racing, Multiplayer", &self.collections_input)
                    .on_input(Message::ChangeCollections),
            )
            .push(
                text("Separate collection names with commas.")
                    .size(12)
                    .style(muted_text),
            )
            .push(text("Force VGA (VGA cable)").size(13))
            .push(
                pick_list(
                    &ForceVgaChoice::ALL[..],
                    Some(ForceVgaChoice::from_option(game.force_vga)),
                    Message::ChangeCardForceVga,
                )
                .width(Length::Fill),
            )
            .push(text("Fast boot").size(13))
            .push(
                pick_list(
                    &FastBootChoice::ALL[..],
                    Some(FastBootChoice::from_option(game.fast_boot)),
                    Message::ChangeCardFastBoot,
                )
                .width(Length::Fill),
            );
        if game.wince {
            body = body.push(
                text("Windows CE discs cannot be VGA-patched and always boot via retail BIOS.")
                    .size(12)
                    .style(muted_text),
            );
        }

        // Multi-disc management
        if game.is_multidisc() {
            let mut disc_col = Column::new().spacing(5).push(
                row![
                    text(format!("Discs ({})", game.discs.len())).size(13),
                    iced::widget::space::horizontal().width(Length::Fill),
                    control("Ungroup", Message::UngroupCardGame, ready).style(button::secondary),
                ]
                .align_y(alignment::Vertical::Center),
            );
            for (di, disc) in game.discs.iter().enumerate() {
                let planned_slot = s0 + di as u16;
                let mut disc_actions = row![
                    iced::widget::space::horizontal().width(24),
                    control("Replace…", Message::ReplaceCardDisc(di), ready)
                        .style(button::secondary),
                ]
                .spacing(6)
                .align_y(alignment::Vertical::Center);
                if let Some(pending) = disc.pending_import() {
                    let name = pending
                        .file_name()
                        .and_then(|n| n.to_str())
                        .unwrap_or("new image");
                    disc_actions =
                        disc_actions.push(text(format!("→ {name}")).size(11).style(warning_text));
                }
                disc_col = disc_col.push(
                    column![
                        row![
                            text(format!("{planned_slot:02}")).size(12).width(24),
                            text_input("Disc label", &disc.label)
                                .on_input(move |v| Message::ChangeDiscLabel(di, v))
                                .width(Length::Fill),
                            control("↑", Message::MoveCardDisc(di, -1), ready && di > 0)
                                .style(button::secondary),
                            control(
                                "↓",
                                Message::MoveCardDisc(di, 1),
                                ready && di + 1 < game.discs.len()
                            )
                            .style(button::secondary),
                            control("×", Message::RemoveCardDisc(di), ready)
                                .style(button::danger),
                        ]
                        .spacing(4)
                        .align_y(alignment::Vertical::Center),
                        disc_actions,
                    ]
                    .spacing(4),
                );
            }
            body = body.push(disc_col);
        }

        body = body.push(text("Merge / Order").size(13)).push(
            row![
                control("Merge ↑", Message::MergeGameWith(-1), ready && index > 0)
                    .style(button::secondary),
                control(
                    "Merge ↓",
                    Message::MergeGameWith(1),
                    ready && index + 1 < card.games.len()
                )
                .style(button::secondary),
            ]
            .spacing(6),
        );

        body = body.push(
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
            .spacing(6),
        );

        let footer_actions: Element<'_, Message> = if game.is_multidisc() {
            control("Remove game", Message::RequestRemoveCardGame, ready)
                .style(button::danger)
                .width(Length::Fill)
                .into()
        } else {
            row![
                control("Replace image…", Message::ReplaceCardDisc(0), ready)
                    .style(button::secondary)
                    .width(Length::Fill),
                control("Remove game", Message::RequestRemoveCardGame, ready)
                    .style(button::danger)
                    .width(Length::Fill),
            ]
            .spacing(8)
            .into()
        };

        column![scrollable(body).height(Length::Fill), footer_actions]
            .spacing(10)
            .height(Length::Fill)
            .into()
    }

    fn confirmation(&self) -> Element<'_, Message> {
        let Some(confirmation) = &self.confirm else {
            return iced::widget::space::vertical().height(0).into();
        };
        let text_message = match confirmation {
            Confirmation::RemoveCardGame(index) => format!(
                "Remove {} from the draft library?",
                self.card
                    .as_ref()
                    .and_then(|card| card.games.get(*index))
                    .map_or("this game", |game| &game.title)
            ),
            Confirmation::SaveCard => "Write games and install DreamPilot at slot 01? Existing Redump GDIs will also be converted. Their verified replacements will take the place of the originals to conserve card space. Existing menu files and removed or replaced game folders will be kept in a recovery backup.".into(),
            Confirmation::OpenCard => "Open another card and discard the current unsaved draft?".into(),
            Confirmation::Close(_) => "Close DreamPilot and discard the unsaved draft?".into(),
            Confirmation::LaunchGame {
                id,
                slot,
                vga_override,
                fast_boot_override,
            } => {
                let title = self
                    .console_by_id(*id)
                    .and_then(|c| {
                        c.games.iter().find_map(|g| {
                            g.discs.iter().find(|d| d.slot == *slot).map(|d| {
                                if g.is_multidisc() {
                                    let lbl = if d.label.trim().is_empty() {
                                        format!("Disc {}", d.disc)
                                    } else {
                                        d.label.clone()
                                    };
                                    format!("{} ({lbl})", g.title)
                                } else {
                                    g.title.clone()
                                }
                            })
                        })
                    });
                let vga_note = match vga_override {
                    Some(true) => " Force VGA will be applied for this launch.",
                    Some(false) => " Force VGA will be skipped for this launch.",
                    None => "",
                };
                let fast_note = match fast_boot_override {
                    Some(true) => " Fast boot will skip the BIOS swirl and license screen.",
                    Some(false) => " Retail BIOS boot will be used for this launch.",
                    None => "",
                };
                match title {
                    Some(name) => format!(
                        "Launch {name} (slot {slot:02})?{vga_note}{fast_note} The receiver will exit to the game."
                    ),
                    None => format!(
                        "Launch game in slot {slot:02}?{vga_note}{fast_note} The receiver will exit to the game."
                    ),
                }
            }
            Confirmation::FormatVmu { slot, .. } => format!(
                "Format VMU {slot}? This permanently erases all files on {slot} and initializes a clean 200-block Dreamcast filesystem."
            ),
            Confirmation::DeleteFiles { slot, files, all, .. } => {
                if *all {
                    format!("Permanently delete all {} file(s) from {slot}?", files.len())
                } else if files.len() == 1 {
                    format!("Permanently delete {} from {slot}?", files[0].display_name)
                } else {
                    format!("Permanently delete {} selected files from {slot}?", files.len())
                }
            }
            Confirmation::ExitBios(_) => {
                "Exit to the Dreamcast BIOS? Remote transfers and the GDEMU menu will stop until DreamPilot is started again.".into()
            }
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

fn control<'a>(label: impl Into<String>, message: Message, enabled: bool) -> Button<'a, Message> {
    button(text(label.into()).size(13))
        .padding([8, 11])
        .on_press_maybe(enabled.then_some(message))
}

fn context_menu_item(label: &'static str, message: Message) -> Element<'static, Message> {
    button(text(label).size(13))
        .padding([6, 12])
        .width(Length::Fill)
        .style(|theme, status| {
            let colors = Appearance::for_theme(theme);
            let palette = theme.extended_palette();
            match status {
                button::Status::Hovered | button::Status::Pressed => button::Style {
                    background: Some(palette.primary.strong.color.into()),
                    text_color: palette.primary.strong.text,
                    border: border::rounded(4),
                    ..button::Style::default()
                },
                _ => button::Style {
                    background: None,
                    text_color: colors.text,
                    border: border::rounded(4),
                    ..button::Style::default()
                },
            }
        })
        .on_press(message)
        .into()
}

fn context_menu_card<'a>(items: Column<'a, Message>) -> Element<'a, Message> {
    container(items.width(168))
        .padding(4)
        .style(|theme| {
            let colors = Appearance::for_theme(theme);
            container::Style {
                background: Some(colors.panel.into()),
                border: border::rounded(6).width(1).color(colors.panel_border),
                shadow: Shadow {
                    color: Color::from_rgba(0.0, 0.0, 0.0, 0.35),
                    offset: Vector::new(0.0, 4.0),
                    blur_radius: 12.0,
                },
                ..container::Style::default()
            }
        })
        .into()
}

fn heading<'a>(title: &'a str, subtitle: &'a str) -> Element<'a, Message> {
    column![
        text(title).size(28).font(Font {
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
