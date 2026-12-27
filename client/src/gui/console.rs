use crate::connection::{self, DiscoveredConsole, Endpoint};
use crate::desktop::DesktopGame;
use crate::system::{self, SystemState};
use crate::timezone;
use crate::vmu_icon::{self, VmuAppearance};
use crate::vmu_ops::{
    self, FileDetails, PixelImage, RichCatalog, RichFile, SlotInfo, SlotPresence,
};
use crate::{query_slots, Slot, DEFAULT_PORT, MAX_VMUS};
use std::collections::{HashMap, HashSet, VecDeque};
use std::fmt;
use std::path::PathBuf;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(super) struct ConsoleId(pub u64);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum ConsoleTab {
    Games,
    Vmus,
    Connection,
    System,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum VmuSubView {
    Grid,
    Files,
    Customize,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum VmuRightPane {
    Details,
    Header,
    Upload,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum ConsoleHealth {
    Active,
    LaunchedGame(u16),
    ExitedToBios,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(super) enum GameFilter {
    #[default]
    All,
    Favorites,
    NonVga,
    VgaSupported,
    MultiDisc,
    WinCe,
    Collection(String),
}

impl fmt::Display for GameFilter {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::All => f.write_str("All games"),
            Self::Favorites => f.write_str("Favorites"),
            Self::NonVga => f.write_str("Non-VGA"),
            Self::VgaSupported => f.write_str("VGA supported"),
            Self::MultiDisc => f.write_str("Multi-disc"),
            Self::WinCe => f.write_str("Windows CE"),
            Self::Collection(name) => f.write_str(name),
        }
    }
}

impl GameFilter {
    pub(super) fn matches_meta(
        &self,
        favorite: bool,
        vga: Option<bool>,
        wince: bool,
        multidisc: bool,
        collections: &[String],
    ) -> bool {
        match self {
            Self::All => true,
            Self::Favorites => favorite,
            Self::NonVga => vga == Some(false),
            Self::VgaSupported => vga == Some(true),
            Self::MultiDisc => multidisc,
            Self::WinCe => wince,
            Self::Collection(name) => collections.contains(name),
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum GameSort {
    #[default]
    Slot,
    TitleAsc,
    TitleDesc,
    DateAsc,
    DateDesc,
    Region,
    NonVga,
    Vga,
}

impl GameSort {
    pub(super) const ALL: [Self; 8] = [
        Self::Slot,
        Self::TitleAsc,
        Self::TitleDesc,
        Self::DateAsc,
        Self::DateDesc,
        Self::Region,
        Self::NonVga,
        Self::Vga,
    ];
}

impl fmt::Display for GameSort {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Slot => f.write_str("Sort: Catalog"),
            Self::TitleAsc => f.write_str("Sort: Title (A–Z)"),
            Self::TitleDesc => f.write_str("Sort: Title (Z–A)"),
            Self::DateAsc => f.write_str("Sort: Date (oldest)"),
            Self::DateDesc => f.write_str("Sort: Date (newest)"),
            Self::Region => f.write_str("Sort: Region"),
            Self::NonVga => f.write_str("Sort: Non-VGA first"),
            Self::Vga => f.write_str("Sort: VGA first"),
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum ForceVgaChoice {
    #[default]
    Default,
    ForceOn,
    ForceOff,
}

impl ForceVgaChoice {
    pub(super) const ALL: [Self; 3] = [Self::Default, Self::ForceOn, Self::ForceOff];

    pub(super) fn from_option(v: Option<bool>) -> Self {
        match v {
            None => Self::Default,
            Some(true) => Self::ForceOn,
            Some(false) => Self::ForceOff,
        }
    }

    pub(super) fn to_option(self) -> Option<bool> {
        match self {
            Self::Default => None,
            Self::ForceOn => Some(true),
            Self::ForceOff => Some(false),
        }
    }
}

impl fmt::Display for ForceVgaChoice {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Default => f.write_str("Console default"),
            Self::ForceOn => f.write_str("Force VGA"),
            Self::ForceOff => f.write_str("Never force VGA"),
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum FastBootChoice {
    #[default]
    Default,
    ForceOn,
    ForceOff,
}

impl FastBootChoice {
    pub(super) const ALL: [Self; 3] = [Self::Default, Self::ForceOn, Self::ForceOff];

    pub(super) fn from_option(v: Option<bool>) -> Self {
        match v {
            None => Self::Default,
            Some(true) => Self::ForceOn,
            Some(false) => Self::ForceOff,
        }
    }

    pub(super) fn to_option(self) -> Option<bool> {
        match self {
            Self::Default => None,
            Self::ForceOn => Some(true),
            Self::ForceOff => Some(false),
        }
    }
}

impl fmt::Display for FastBootChoice {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Default => f.write_str("Console default"),
            Self::ForceOn => f.write_str("Fast boot (skip intro)"),
            Self::ForceOff => f.write_str("Retail BIOS"),
        }
    }
}

#[derive(Clone, Debug)]
pub(super) struct Upload {
    pub path: PathBuf,
    pub slot: Option<Slot>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) enum PrefetchItem {
    SlotCatalog(Slot),
    FileDetails(Slot, [u8; 12]),
}

#[derive(Clone, Debug)]
pub(super) struct ProbedConsole {
    pub endpoint: Endpoint,
    pub receiver_id: Option<[u8; 8]>,
    pub system: Option<SystemState>,
    pub legacy_timezone: Option<String>,
    pub legacy_checkpoint: Option<bool>,
    pub slots: [SlotInfo; MAX_VMUS],
    pub games: Vec<DesktopGame>,
}

pub(super) fn all_slots() -> [Slot; MAX_VMUS] {
    [
        Slot { controller: 0, number: 1 },
        Slot { controller: 0, number: 2 },
        Slot { controller: 1, number: 1 },
        Slot { controller: 1, number: 2 },
        Slot { controller: 2, number: 1 },
        Slot { controller: 2, number: 2 },
        Slot { controller: 3, number: 1 },
        Slot { controller: 3, number: 2 },
    ]
}

pub(super) fn empty_slots() -> [SlotInfo; MAX_VMUS] {
    all_slots().map(SlotInfo::empty)
}

pub(super) fn slot_index(slot: Slot) -> usize {
    slot.controller as usize * 2 + (slot.number as usize - 1)
}

pub(super) fn endpoint_label(endpoint: &Endpoint) -> String {
    match endpoint {
        Endpoint::Network(addr) if addr.port() == DEFAULT_PORT => addr.ip().to_string(),
        Endpoint::Host(host, port) if *port == DEFAULT_PORT => host.clone(),
        other => other.to_string(),
    }
}

pub(super) fn endpoint_id(endpoint: &Endpoint) -> Option<[u8; 8]> {
    match endpoint {
        Endpoint::Serial { id, .. } => *id,
        Endpoint::Host(..) | Endpoint::Network(_) => None,
    }
}

pub(super) fn same_console(
    a: &Endpoint,
    id_a: Option<[u8; 8]>,
    b: &Endpoint,
    id_b: Option<[u8; 8]>,
) -> bool {
    if let (Some(left), Some(right)) = (id_a.or_else(|| endpoint_id(a)), id_b.or_else(|| endpoint_id(b))) {
        if left == right {
            return true;
        }
    }
    match (a, b) {
        (Endpoint::Network(x), Endpoint::Network(y)) => x == y,
        (Endpoint::Host(hx, px), Endpoint::Host(hy, py)) => {
            px == py && hx.eq_ignore_ascii_case(hy)
        }
        (Endpoint::Serial { path: px, .. }, Endpoint::Serial { path: py, .. }) => px == py,
        _ => false,
    }
}

pub(super) fn probe_console(mut endpoint: Endpoint) -> Result<ProbedConsole, String> {
    // Try SYST first; if it fails due to an older receiver, fall back to VMUS.
    let mut system_state = None;
    let mut legacy_timezone = None;
    let mut legacy_checkpoint = None;
    match system::query(&mut endpoint) {
        Ok(state) => system_state = Some(state),
        Err(error) if error.contains("does not support system settings") => {
            // Confirm reachability via VMUS on older receivers.
            let _ = query_slots(&mut endpoint, "Boot the current DreamPilot receiver.")?;
            legacy_timezone = timezone::receiver_zone(&mut endpoint, None).ok();
            legacy_checkpoint = timezone::receiver_checkpoint(&mut endpoint, None).ok();
        }
        Err(error) => return Err(error),
    }

    let slots = match vmu_ops::query_slots_info(&mut endpoint, true) {
        Ok(slots) => slots,
        Err(_) => {
            let mut fallback = empty_slots();
            if let Ok(present) = query_slots(&mut endpoint, "") {
                for slot in present {
                    fallback[slot_index(slot)] = SlotInfo::ready_legacy(slot);
                }
            }
            fallback
        }
    };

    let want_games = system_state.as_ref().map_or(true, |s| s.gdemu);
    let games = if want_games {
        crate::desktop::games(&endpoint).unwrap_or_default()
    } else {
        Vec::new()
    };

    let receiver_id = system_state
        .as_ref()
        .and_then(|s| s.receiver_id)
        .or_else(|| endpoint_id(&endpoint));

    Ok(ProbedConsole {
        endpoint,
        receiver_id,
        system: system_state,
        legacy_timezone,
        legacy_checkpoint,
        slots,
        games,
    })
}

pub(super) struct ConsoleSession {
    pub id: ConsoleId,
    pub endpoint: Endpoint,
    pub receiver_id: Option<[u8; 8]>,
    pub health: ConsoleHealth,
    pub tab: ConsoleTab,
    pub system: Option<SystemState>,
    pub legacy_timezone: Option<String>,
    pub legacy_checkpoint: Option<bool>,
    pub slots: [SlotInfo; MAX_VMUS],
    pub bios_icon_cache: HashMap<u8, [u8; 128]>,
    pub vmu_view: VmuSubView,
    pub vmu_right_pane: VmuRightPane,
    pub active_slot: Option<Slot>,
    pub catalogs: [Option<RichCatalog>; MAX_VMUS],
    pub details_cache: HashMap<(Slot, [u8; 12]), FileDetails>,
    pub prefetch_queue: VecDeque<PrefetchItem>,
    pub prefetch_gen: u64,
    pub prefetch_in_flight: Option<(u64, PrefetchItem)>,
    pub selected_files: Vec<usize>,
    pub inspected_file: Option<usize>,
    pub customize_slot: Option<Slot>,
    pub customize_appearance: Option<VmuAppearance>,
    pub customize_shape_choice: Option<String>,
    pub customize_color_input: String,
    pub customize_clear_icondata: bool,
    pub vmu_invert_lcd: bool,
    pub uploads: Vec<Upload>,
    pub upload_data: bool,
    pub upload_replace: bool,
    pub upload_name: String,
    pub batch_slots: Vec<Slot>,
    pub games: Vec<DesktopGame>,
    pub selected_game: Option<usize>,
    pub selected_disc: usize,
    pub game_covers: HashMap<usize, PixelImage>,
    pub game_cover_loading: Option<usize>,
    pub game_cover_failed: HashSet<usize>,
    pub game_search: String,
    pub game_filter: GameFilter,
    pub game_sort: GameSort,
    pub launch_vga_override: Option<bool>,
    pub launch_fast_boot_override: Option<bool>,
    pub game_slot_input: String,
    pub timezone_search: String,
    pub timezone_choice: Option<String>,
    pub timezone_offset: String,
    pub clock_input: String,
    pub name_input: String,
    pub hostname_input: String,
}

impl ConsoleSession {
    pub(super) fn from_probe(id: ConsoleId, probed: ProbedConsole) -> Self {
        let initial_tab = if !probed.games.is_empty()
            || probed.system.as_ref().is_some_and(|s| s.gdemu)
        {
            ConsoleTab::Games
        } else {
            ConsoleTab::Vmus
        };
        let tz_name = probed
            .system
            .as_ref()
            .map(|s| s.timezone.as_str())
            .or(probed.legacy_timezone.as_deref());
        let timezone_choice = tz_name.and_then(|name| {
            timezone::names()
                .find(|zone| *zone == name)
                .map(str::to_owned)
        });
        let timezone_offset = tz_name
            .and_then(|name| timezone::parse_offset(name).ok())
            .unwrap_or_default();
        let clock_input = probed
            .system
            .as_ref()
            .and_then(|s| s.local_time)
            .map(|dt| dt.to_string())
            .unwrap_or_default();
        let name_input = probed
            .system
            .as_ref()
            .and_then(|s| s.name.clone())
            .unwrap_or_default();
        let hostname_input = probed
            .system
            .as_ref()
            .and_then(|s| s.hostname.clone())
            .unwrap_or_default();

        let mut bios_icon_cache = HashMap::new();
        for slot in &probed.slots {
            if slot.presence == SlotPresence::Ready && slot.readable && !slot.appearance.has_icondata
            {
                if let Some(vmu_ops::VmuIconArt::Mono(bits)) = &slot.vmu_icon {
                    bios_icon_cache.insert(slot.appearance.icon_shape, *bits);
                }
            }
        }

        let mut session = Self {
            id,
            endpoint: probed.endpoint,
            receiver_id: probed.receiver_id,
            health: ConsoleHealth::Active,
            tab: initial_tab,
            system: probed.system,
            legacy_timezone: probed.legacy_timezone,
            legacy_checkpoint: probed.legacy_checkpoint,
            slots: probed.slots,
            bios_icon_cache,
            vmu_view: VmuSubView::Grid,
            vmu_right_pane: VmuRightPane::Details,
            active_slot: None,
            catalogs: std::array::from_fn(|_| None),
            details_cache: HashMap::new(),
            prefetch_queue: VecDeque::new(),
            prefetch_gen: 1,
            prefetch_in_flight: None,
            selected_files: Vec::new(),
            inspected_file: None,
            customize_slot: None,
            customize_appearance: None,
            customize_shape_choice: None,
            customize_color_input: String::new(),
            customize_clear_icondata: false,
            vmu_invert_lcd: false,
            uploads: Vec::new(),
            upload_data: false,
            upload_replace: true,
            upload_name: String::new(),
            batch_slots: Vec::new(),
            selected_game: (!probed.games.is_empty()).then_some(0),
            selected_disc: 0,
            game_covers: HashMap::new(),
            game_cover_loading: None,
            game_cover_failed: HashSet::new(),
            games: probed.games,
            game_search: String::new(),
            game_filter: GameFilter::All,
            game_sort: GameSort::Slot,
            launch_vga_override: None,
            launch_fast_boot_override: None,
            game_slot_input: String::new(),
            timezone_search: String::new(),
            timezone_choice,
            timezone_offset,
            clock_input,
            name_input,
            hostname_input,
        };
        session.queue_all_readable_slots();
        session
    }

    pub(super) fn console_name(&self) -> Option<&str> {
        self.system.as_ref().and_then(|s| s.name.as_deref())
    }

    pub(super) fn hostname(&self) -> Option<&str> {
        self.system.as_ref().and_then(|s| s.hostname.as_deref())
    }

    pub(super) fn console_id(&self) -> Option<u64> {
        self.system.as_ref().and_then(|s| s.console_id)
    }

    pub(super) fn console_id_hex(&self) -> Option<String> {
        self.console_id().map(connection::format_console_id)
    }

    pub(super) fn mac(&self) -> Option<&str> {
        self.system.as_ref().and_then(|s| s.mac.as_deref())
    }

    pub(super) fn label(&self) -> String {
        connection::primary_console_name(
            self.console_name(),
            self.hostname(),
            self.console_id(),
        )
        .unwrap_or_else(|| endpoint_label(&self.endpoint))
    }

    pub(super) fn long_label(&self) -> String {
        connection::long_console_label(
            self.console_name(),
            self.hostname(),
            self.console_id(),
            &self.endpoint,
        )
    }

    pub(super) fn apply_games(&mut self, games: Vec<DesktopGame>) {
        self.games = games;
        self.game_covers.clear();
        self.game_cover_loading = None;
        self.game_cover_failed.clear();
        self.selected_disc = 0;
        if let Some(sel) = self.selected_game {
            if sel >= self.games.len() {
                self.selected_game = (!self.games.is_empty()).then_some(0);
            }
        } else {
            self.selected_game = (!self.games.is_empty()).then_some(0);
        }
        self.normalize_tab();
    }

    pub(super) fn has_games(&self) -> bool {
        self.system.as_ref().is_some_and(|s| s.gdemu) || !self.games.is_empty()
    }

    pub(super) fn normalize_tab(&mut self) {
        if self.tab == ConsoleTab::Games && !self.has_games() {
            self.tab = ConsoleTab::Vmus;
        }
    }

    pub(super) fn apply_system(&mut self, state: SystemState) {
        if state.receiver_id.is_some() {
            self.receiver_id = state.receiver_id;
        }
        self.timezone_choice = timezone::names()
            .find(|zone| *zone == state.timezone)
            .map(str::to_owned);
        self.timezone_offset = timezone::parse_offset(&state.timezone).unwrap_or_default();
        if let Some(dt) = state.local_time {
            self.clock_input = dt.to_string();
        }
        self.name_input = state.name.clone().unwrap_or_default();
        self.hostname_input = state.hostname.clone().unwrap_or_default();
        self.system = Some(state);
        self.normalize_tab();
    }

    pub(super) fn apply_slots(&mut self, slots: [SlotInfo; MAX_VMUS]) {
        for slot in &slots {
            if slot.presence == SlotPresence::Ready && slot.readable && !slot.appearance.has_icondata
            {
                if let Some(vmu_ops::VmuIconArt::Mono(bits)) = &slot.vmu_icon {
                    self.bios_icon_cache.insert(slot.appearance.icon_shape, *bits);
                }
            }
            if slot.presence != SlotPresence::Ready || !slot.readable {
                self.clear_slot_cache(slot.slot);
            }
        }
        self.slots = slots;
        self.batch_slots
            .retain(|slot| self.slots[slot_index(*slot)].readable);
        for upload in &mut self.uploads {
            if upload
                .slot
                .is_some_and(|slot| !self.slots[slot_index(slot)].readable)
            {
                upload.slot = None;
            }
        }
    }

    pub(super) fn active_catalog(&self) -> Option<&RichCatalog> {
        let slot = self.active_slot?;
        self.catalogs[slot_index(slot)].as_ref()
    }

    pub(super) fn active_file_details(&self) -> Option<&FileDetails> {
        let slot = self.active_slot?;
        let index = self.inspected_file?;
        let raw_name = self.catalogs[slot_index(slot)]
            .as_ref()?
            .files
            .get(index)?
            .raw_name;
        self.details_cache.get(&(slot, raw_name))
    }

    pub(super) fn clear_slot_cache(&mut self, slot: Slot) {
        self.catalogs[slot_index(slot)] = None;
        self.details_cache.retain(|&(s, _), _| s != slot);
        self.prefetch_queue.retain(|item| match item {
            PrefetchItem::SlotCatalog(s) | PrefetchItem::FileDetails(s, _) => *s != slot,
        });
        if self.active_slot == Some(slot) {
            self.selected_files.clear();
            self.inspected_file = None;
        }
    }

    pub(super) fn is_slow_link(&self) -> bool {
        matches!(self.endpoint, Endpoint::Serial { .. })
            || self
                .system
                .as_ref()
                .is_some_and(|s| s.network == system::NetworkKind::Modem)
    }

    pub(super) fn cancel_prefetch(&mut self) {
        self.prefetch_gen = self.prefetch_gen.wrapping_add(1);
        self.prefetch_queue.clear();
    }

    pub(super) fn queue_all_readable_slots(&mut self) {
        self.cancel_prefetch();
        let readable = self.readable_slots();
        if self.is_slow_link() {
            // Avoid saturating 56k DreamPi or serial links by prefetching unopened VMUs.
            if let Some(active) = self.active_slot.filter(|s| readable.contains(s)) {
                if self.catalogs[slot_index(active)].is_none() {
                    self.prefetch_queue
                        .push_back(PrefetchItem::SlotCatalog(active));
                } else {
                    self.queue_missing_details(active);
                }
            }
            return;
        }
        for slot in readable {
            if self.catalogs[slot_index(slot)].is_none() {
                self.prefetch_queue.push_back(PrefetchItem::SlotCatalog(slot));
            }
        }
        if let Some(active) = self.active_slot {
            self.prioritize_slot_prefetch(active);
        }
    }

    pub(super) fn queue_missing_details(&mut self, slot: Slot) {
        let Some(catalog) = &self.catalogs[slot_index(slot)] else {
            return;
        };
        let mut missing = Vec::new();
        for file in &catalog.files {
            if !self.details_cache.contains_key(&(slot, file.raw_name)) {
                let item = PrefetchItem::FileDetails(slot, file.raw_name);
                let in_flight = self
                    .prefetch_in_flight
                    .as_ref()
                    .is_some_and(|&(gen, ref active)| gen == self.prefetch_gen && *active == item);
                if !in_flight && !self.prefetch_queue.contains(&item) {
                    missing.push(item);
                }
            }
        }
        for item in missing.into_iter().rev() {
            self.prefetch_queue.push_front(item);
        }
    }

    pub(super) fn reset_all_vmu_caches(&mut self) {
        self.catalogs = std::array::from_fn(|_| None);
        self.details_cache.clear();
        self.selected_files.clear();
        self.inspected_file = None;
        self.queue_all_readable_slots();
    }

    pub(super) fn invalidate_slot_details(&mut self, slot: Slot) {
        self.details_cache.retain(|&(s, _), _| s != slot);
        self.prefetch_queue
            .retain(|item| !matches!(item, PrefetchItem::FileDetails(s, _) if *s == slot));
    }

    pub(super) fn apply_catalog(
        &mut self,
        slot: Slot,
        mut catalog: RichCatalog,
        invalidate_details: bool,
    ) {
        let prev_inspected_name = if self.active_slot == Some(slot) {
            self.inspected_file.and_then(|idx| {
                self.catalogs[slot_index(slot)]
                    .as_ref()
                    .and_then(|c| c.files.get(idx))
                    .map(|f| f.raw_name)
            })
        } else {
            None
        };
        if invalidate_details {
            self.invalidate_slot_details(slot);
        } else {
            let live: Vec<[u8; 12]> = catalog.files.iter().map(|f| f.raw_name).collect();
            self.details_cache
                .retain(|&(s, raw), _| s != slot || live.contains(&raw));
            for file in &mut catalog.files {
                if file.icon.is_none() {
                    if let Some(icon) = self
                        .details_cache
                        .get(&(slot, file.raw_name))
                        .and_then(|d| d.icons.first())
                    {
                        file.icon = Some(icon.clone());
                        catalog.icons_supported = true;
                    }
                }
            }
        }
        self.prefetch_queue
            .retain(|item| *item != PrefetchItem::SlotCatalog(slot));

        let mut missing_details = Vec::new();
        for file in &catalog.files {
            if !self.details_cache.contains_key(&(slot, file.raw_name)) {
                let item = PrefetchItem::FileDetails(slot, file.raw_name);
                if !self.prefetch_queue.contains(&item) {
                    missing_details.push(item);
                }
            }
        }
        let next_inspected = prev_inspected_name
            .and_then(|raw| catalog.files.iter().position(|f| f.raw_name == raw));
        self.catalogs[slot_index(slot)] = Some(catalog);
        if self.active_slot == Some(slot) {
            self.selected_files.clear();
            self.inspected_file = next_inspected;
            for item in missing_details.into_iter().rev() {
                self.prefetch_queue.push_front(item);
            }
        } else if !self.is_slow_link() {
            for item in missing_details {
                self.prefetch_queue.push_back(item);
            }
        }
    }

    pub(super) fn prioritize_slot_prefetch(&mut self, slot: Slot) {
        let mut front = Vec::new();
        let mut rest = VecDeque::with_capacity(self.prefetch_queue.len());
        while let Some(item) = self.prefetch_queue.pop_front() {
            let matches = match item {
                PrefetchItem::SlotCatalog(s) | PrefetchItem::FileDetails(s, _) => s == slot,
            };
            if matches {
                front.push(item);
            } else {
                rest.push_back(item);
            }
        }
        for item in front.into_iter().rev() {
            rest.push_front(item);
        }
        self.prefetch_queue = rest;
    }

    pub(super) fn drop_all_detail_prefetches(&mut self) {
        self.prefetch_queue
            .retain(|item| !matches!(item, PrefetchItem::FileDetails(..)));
    }

    pub(super) fn cache_file_details(&mut self, slot: Slot, details: FileDetails) {
        let raw_name = details.file.raw_name;
        self.prefetch_queue
            .retain(|item| *item != PrefetchItem::FileDetails(slot, raw_name));
        if let Some(catalog) = &mut self.catalogs[slot_index(slot)] {
            if let Some(file) = catalog.files.iter_mut().find(|f| f.raw_name == raw_name) {
                if file.icon.is_none() {
                    if let Some(icon) = details.icons.first() {
                        file.icon = Some(icon.clone());
                        catalog.icons_supported = true;
                    }
                }
            }
        }
        self.details_cache.insert((slot, raw_name), details);
    }

    pub(super) fn slot_info(&self, slot: Slot) -> &SlotInfo {
        &self.slots[slot_index(slot)]
    }

    pub(super) fn readable_slots(&self) -> Vec<Slot> {
        self.slots
            .iter()
            .filter(|s| s.presence == SlotPresence::Ready && s.readable)
            .map(|s| s.slot)
            .collect()
    }

    pub(super) fn current_timezone(&self) -> Option<&str> {
        self.system
            .as_ref()
            .map(|s| s.timezone.as_str())
            .or(self.legacy_timezone.as_deref())
    }

    pub(super) fn current_checkpoint(&self) -> Option<bool> {
        self.system
            .as_ref()
            .map(|s| s.checkpoint)
            .or(self.legacy_checkpoint)
    }

    pub(super) fn sync_customize_from_appearance(&mut self, app: VmuAppearance) {
        self.customize_appearance = Some(app);
        self.customize_shape_choice = vmu_icon::BIOS_ICON_NAMES
            .get(app.icon_shape as usize)
            .map(|name| format!("#{} {name}", app.icon_shape));
        self.customize_color_input = if app.use_custom_color {
            if app.alpha == vmu_icon::DEFAULT_ALPHA {
                format!("#{:02X}{:02X}{:02X}", app.red, app.green, app.blue)
            } else {
                format!(
                    "#{:02X}{:02X}{:02X}{:02X}",
                    app.red, app.green, app.blue, app.alpha
                )
            }
        } else {
            "default".into()
        };
        self.customize_clear_icondata = false;
    }

    pub(super) fn file_list_icon<'a>(
        &'a self,
        slot: Slot,
        file: &'a RichFile,
        anim_ticks: u64,
    ) -> Option<&'a PixelImage> {
        self.details_cache
            .get(&(slot, file.raw_name))
            .and_then(|d| {
                let frame_idx = animation_frame(anim_ticks, d.icons.len(), d.icon_anim_speed);
                d.icons.get(frame_idx)
            })
            .or(file.icon.as_ref())
    }

    pub(super) fn min_visible_anim_speed(&self) -> Option<u16> {
        if self.tab != ConsoleTab::Vmus {
            return None;
        }
        let mut min_speed: Option<u16> = None;
        let mut note = |speed: u16| {
            if speed > 0 {
                min_speed = Some(min_speed.map_or(speed, |cur| cur.min(speed)));
            }
        };
        match self.vmu_view {
            VmuSubView::Grid => {
                for s in &self.slots {
                    if let Some(g) = s.game_icon.as_ref().filter(|g| g.frames.len() >= 2) {
                        note(g.anim_speed);
                    }
                }
            }
            VmuSubView::Files => {
                if let Some((slot, cat)) = self.active_slot.zip(self.active_catalog()) {
                    for f in &cat.files {
                        if let Some(d) = self
                            .details_cache
                            .get(&(slot, f.raw_name))
                            .filter(|d| d.icons.len() >= 2)
                        {
                            note(d.icon_anim_speed);
                        }
                    }
                }
                if self.vmu_right_pane == VmuRightPane::Details {
                    if let Some(d) = self
                        .active_file_details()
                        .filter(|d| d.icons.len() >= 2)
                    {
                        note(d.icon_anim_speed);
                    }
                }
            }
            VmuSubView::Customize => {}
        }
        min_speed
    }

    #[cfg(test)]
    pub(super) fn has_visible_animation(&self) -> bool {
        self.min_visible_anim_speed().is_some()
    }
}

pub(super) fn animation_frame(ticks_30hz: u64, frame_count: usize, anim_speed: u16) -> usize {
    if frame_count <= 1 || anim_speed == 0 {
        return 0;
    }
    ((ticks_30hz / anim_speed as u64) % frame_count as u64) as usize
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum ManualTransport {
    Network,
    Serial,
}

impl fmt::Display for ManualTransport {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Network => f.write_str("Network (Host / IP)"),
            Self::Serial => f.write_str("USB serial"),
        }
    }
}

#[derive(Clone, Debug)]
pub(super) struct ConnectDialog {
    pub discovered: Vec<DiscoveredConsole>,
    pub selected: Option<DiscoveredConsole>,
    pub manual_transport: ManualTransport,
    pub host: String,
    pub port: String,
    pub serial_device: String,
    pub scanning: bool,
    pub connecting: bool,
    pub error: Option<String>,
}

impl ConnectDialog {
    pub(super) fn new() -> Self {
        Self {
            discovered: Vec::new(),
            selected: None,
            manual_transport: ManualTransport::Network,
            host: String::new(),
            port: DEFAULT_PORT.to_string(),
            serial_device: String::new(),
            scanning: false,
            connecting: false,
            error: None,
        }
    }

    pub(super) fn manual_endpoint(&self) -> Result<Endpoint, String> {
        match self.manual_transport {
            ManualTransport::Network => {
                let host = self.host.trim();
                if host.is_empty() {
                    return Err("Enter a Dreamcast IP address or hostname.".into());
                }
                let port = self
                    .port
                    .trim()
                    .parse::<u16>()
                    .ok()
                    .filter(|&p| p > 0)
                    .ok_or_else(|| "Enter a port from 1 through 65535.".to_owned())?;
                Ok(Endpoint::Host(host.into(), port))
            }
            ManualTransport::Serial => {
                let path = self.serial_device.trim();
                if path.is_empty() {
                    return Err("Enter a USB serial device path or COM port.".into());
                }
                Ok(Endpoint::Serial {
                    path: path.into(),
                    id: None,
                })
            }
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub(super) enum TransferTargetChoice {
    Connected { id: ConsoleId, label: String },
    Discovered(DiscoveredConsole),
    Manual,
}

impl fmt::Display for TransferTargetChoice {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Connected { label, .. } => write!(f, "{label} (connected)"),
            Self::Discovered(console) => write!(f, "{console} (discovered)"),
            Self::Manual => f.write_str("Enter host / IP / serial manually…"),
        }
    }
}

#[derive(Clone, Debug)]
pub(super) struct TransferDialog {
    pub source_id: ConsoleId,
    pub source_slot: Slot,
    pub files: Vec<RichFile>,
    pub all_files: bool,
    pub move_files: bool,
    pub target: TransferTargetChoice,
    pub discovered: Vec<DiscoveredConsole>,
    pub manual_transport: ManualTransport,
    pub host: String,
    pub port: String,
    pub serial_device: String,
    pub dest_slot: Option<Slot>,
    pub probed_dest_slots: Option<Vec<SlotInfo>>,
    pub probing_dest_slots: bool,
    pub replace: bool,
    pub scanning: bool,
    pub busy: bool,
    pub error: Option<String>,
}

impl TransferDialog {
    #[allow(clippy::too_many_arguments)]
    pub(super) fn new(
        source_id: ConsoleId,
        target: TransferTargetChoice,
        source_slot: Slot,
        default_dest_slot: Option<Slot>,
        files: Vec<RichFile>,
        all_files: bool,
        move_files: bool,
    ) -> Self {
        Self {
            source_id,
            source_slot,
            files,
            all_files,
            move_files,
            target,
            discovered: Vec::new(),
            manual_transport: ManualTransport::Network,
            host: String::new(),
            port: DEFAULT_PORT.to_string(),
            serial_device: String::new(),
            dest_slot: default_dest_slot,
            probed_dest_slots: None,
            probing_dest_slots: false,
            replace: false,
            scanning: false,
            busy: false,
            error: None,
        }
    }

    pub(super) fn manual_endpoint(&self) -> Result<Endpoint, String> {
        match self.manual_transport {
            ManualTransport::Network => {
                let host = self.host.trim();
                if host.is_empty() {
                    return Err("Enter the destination Dreamcast IP or hostname.".into());
                }
                let port = self
                    .port
                    .trim()
                    .parse::<u16>()
                    .ok()
                    .filter(|&p| p > 0)
                    .ok_or_else(|| "Enter a port from 1 through 65535.".to_owned())?;
                Ok(Endpoint::Host(host.into(), port))
            }
            ManualTransport::Serial => {
                let path = self.serial_device.trim();
                if path.is_empty() {
                    return Err("Enter the destination USB serial device.".into());
                }
                Ok(Endpoint::Serial {
                    path: path.into(),
                    id: None,
                })
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::Ipv4Addr;

    #[test]
    fn deduplicates_consoles_by_endpoint_and_receiver_id() {
        let net1 = Endpoint::Network((Ipv4Addr::new(192, 168, 1, 10), 17421).into());
        let net2 = Endpoint::Network((Ipv4Addr::new(192, 168, 1, 11), 17421).into());
        let ser1 = Endpoint::Serial {
            path: "/dev/cu.usbserial".into(),
            id: Some(*b"console1"),
        };
        assert!(same_console(&net1, Some(*b"console1"), &ser1, None));
        assert!(!same_console(&net1, Some(*b"console1"), &net2, Some(*b"console2")));
        assert!(same_console(&net1, None, &net1, None));
        assert_eq!(endpoint_label(&net1), "192.168.1.10");
    }

    #[test]
    fn resolves_short_and_long_console_labels_across_fallback_chain() {
        let ep = Endpoint::Network((Ipv4Addr::new(192, 168, 1, 10), 17421).into());
        let make_state = |name: Option<&str>, hostname: Option<&str>, cid: Option<u64>| SystemState {
            receiver_id: None,
            console_id: cid,
            mac: Some("00:D0:F1:12:34:56".into()),
            name: name.map(str::to_owned),
            hostname: hostname.map(str::to_owned),
            network: system::NetworkKind::Ethernet,
            net_ready: true,
            waiting_dial: false,
            modem_connected: false,
            ip: Some("192.168.1.10".into()),
            serial: system::SerialKind::Ready,
            gdemu: true,
            ntp_enabled: true,
            clock_status: system::ClockStatus::Synced,
            local_time: None,
            timezone: "UTC".into(),
            checkpoint: true,
            checkpoint_status: system::CheckpointFlashStatus::Ok,
            bios_available: true,
            language: system::BiosLanguage::English,
            stereo: true,
            autostart: true,
            vga_cable: Some(true),
            force_vga: Some(false),
            fast_boot: Some(false),
            games_view: Some(system::GamesLayout::List),
        };
        let mut session = ConsoleSession::from_probe(
            ConsoleId(1),
            ProbedConsole {
                endpoint: ep,
                receiver_id: None,
                system: Some(make_state(
                    Some("Living Room"),
                    Some("dc-living"),
                    Some(0x0123_4567_89ab_cdef),
                )),
                legacy_timezone: None,
                legacy_checkpoint: None,
                slots: empty_slots(),
                games: Vec::new(),
            },
        );
        assert_eq!(session.label(), "Living Room");
        assert_eq!(session.long_label(), "Living Room - 192.168.1.10:17421");

        session.apply_system(make_state(
            None,
            Some("dc-living"),
            Some(0x0123_4567_89ab_cdef),
        ));
        assert_eq!(session.label(), "dc-living");
        assert_eq!(session.long_label(), "dc-living - 192.168.1.10:17421");

        session.apply_system(make_state(None, None, Some(0x0123_4567_89ab_cdef)));
        assert_eq!(session.label(), "0123456789ABCDEF");
        assert_eq!(session.long_label(), "0123456789ABCDEF - 192.168.1.10:17421");

        session.apply_system(make_state(None, None, None));
        assert_eq!(session.label(), "192.168.1.10");
        assert_eq!(session.long_label(), "192.168.1.10:17421");
    }

    #[test]
    fn computes_native_30hz_animation_frames() {
        assert_eq!(animation_frame(0, 3, 2), 0);
        assert_eq!(animation_frame(1, 3, 2), 0);
        assert_eq!(animation_frame(2, 3, 2), 1);
        assert_eq!(animation_frame(4, 3, 2), 2);
        assert_eq!(animation_frame(6, 3, 2), 0);
        assert_eq!(animation_frame(100, 1, 2), 0);
        assert_eq!(animation_frame(100, 3, 0), 0);
    }

    #[test]
    fn caches_slot_catalogs_details_and_clears_unplugged_slots() {
        let a1 = Slot { controller: 0, number: 1 };
        let raw_name = *b"SAVE01\0\0\0\0\0\0";
        let file = RichFile {
            raw_name,
            display_name: "SAVE01".into(),
            file_type: 0x33,
            protected: false,
            blocks: 4,
            directory_index: 0,
            modified: "2026-12-23 12:00:00".into(),
            icon: None,
        };
        let icon = vmu_ops::PixelImage {
            width: 32,
            height: 32,
            rgba: vec![0xff; 32 * 32 * 4],
        };
        let det = FileDetails {
            file: file.clone(),
            kind: vmu_ops::DetailsKind::Vms,
            header_offset: 0,
            has_header: true,
            short_description: "Save".into(),
            long_description: "Long".into(),
            application: "App".into(),
            icon_count: 1,
            icon_anim_speed: 10,
            eyecatch_type: 0,
            crc: 0,
            data_length: 0,
            reserved: [0; 20],
            icon_palette: [0; 16],
            artwork_truncated: false,
            icons: vec![icon.clone()],
            eyecatch: None,
        };
        let mut slots = empty_slots();
        slots[0] = SlotInfo::ready_legacy(a1);
        let probed = ProbedConsole {
            endpoint: Endpoint::Network((Ipv4Addr::new(192, 168, 1, 10), 17421).into()),
            receiver_id: None,
            system: None,
            legacy_timezone: None,
            legacy_checkpoint: None,
            slots,
            games: Vec::new(),
        };
        let mut session = ConsoleSession::from_probe(ConsoleId(1), probed);
        // On connect, readable slots are queued for background prefetch rather than blocking connect.
        assert_eq!(
            session.prefetch_queue.front(),
            Some(&PrefetchItem::SlotCatalog(a1))
        );

        session.active_slot = Some(a1);
        session.apply_catalog(
            a1,
            RichCatalog {
                total_blocks: Some(200),
                free_blocks: Some(196),
                icons_supported: false,
                files: vec![file.clone()],
            },
            false,
        );
        session.inspected_file = Some(0);
        assert!(session.active_catalog().is_some());
        assert!(session.active_file_details().is_none());
        assert_eq!(
            session.prefetch_queue.front(),
            Some(&PrefetchItem::FileDetails(a1, raw_name))
        );

        // Caching details backfills the missing inline icon and removes the queued prefetch item.
        session.cache_file_details(a1, det);
        assert!(session.active_file_details().is_some());
        assert!(session.prefetch_queue.is_empty());
        assert_eq!(session.active_catalog().unwrap().files[0].icon, Some(icon));
        assert!(session.active_catalog().unwrap().icons_supported);

        // Unplugging the slot clears its cached catalog and details.
        session.apply_slots(empty_slots());
        assert!(session.active_catalog().is_none());
        assert!(session.active_file_details().is_none());
    }

    #[test]
    fn animates_file_list_icons_from_cached_details() {
        let a1 = Slot {
            controller: 0,
            number: 1,
        };
        let raw_name = *b"ANIM01\0\0\0\0\0\0";
        let frame0 = PixelImage {
            width: 32,
            height: 32,
            rgba: vec![0x11; 32 * 32 * 4],
        };
        let frame1 = PixelImage {
            width: 32,
            height: 32,
            rgba: vec![0x22; 32 * 32 * 4],
        };
        let file = RichFile {
            raw_name,
            display_name: "ANIM01".into(),
            file_type: 0x33,
            protected: false,
            blocks: 4,
            directory_index: 0,
            modified: String::new(),
            icon: Some(frame0.clone()),
        };
        let mut slots = empty_slots();
        slots[0] = SlotInfo::ready_legacy(a1);
        let probed = ProbedConsole {
            endpoint: Endpoint::Network((Ipv4Addr::new(192, 168, 1, 10), 17421).into()),
            receiver_id: None,
            system: None,
            legacy_timezone: None,
            legacy_checkpoint: None,
            slots,
            games: Vec::new(),
        };
        let mut session = ConsoleSession::from_probe(ConsoleId(1), probed);
        session.tab = ConsoleTab::Vmus;
        session.vmu_view = VmuSubView::Files;
        session.vmu_right_pane = VmuRightPane::Upload;
        session.active_slot = Some(a1);
        session.apply_catalog(
            a1,
            RichCatalog {
                total_blocks: Some(200),
                free_blocks: Some(196),
                icons_supported: true,
                files: vec![file.clone()],
            },
            false,
        );

        // Before details arrive, fall back to static frame 0 and don't tick animations.
        assert!(!session.has_visible_animation());
        assert_eq!(session.file_list_icon(a1, &file, 5), Some(&frame0));

        session.cache_file_details(
            a1,
            FileDetails {
                file: file.clone(),
                kind: vmu_ops::DetailsKind::Vms,
                header_offset: 0,
                has_header: true,
                short_description: "Anim".into(),
                long_description: String::new(),
                application: String::new(),
                icon_count: 2,
                icon_anim_speed: 3,
                eyecatch_type: 0,
                crc: 0,
                data_length: 0,
                reserved: [0; 20],
                icon_palette: [0; 16],
                artwork_truncated: false,
                icons: vec![frame0.clone(), frame1.clone()],
                eyecatch: None,
            },
        );

        // Animated list icon drives the animation timer even without a selected file or Details tab.
        assert!(session.has_visible_animation());
        assert_eq!(session.file_list_icon(a1, &file, 0), Some(&frame0));
        assert_eq!(session.file_list_icon(a1, &file, 3), Some(&frame1));
        assert_eq!(session.file_list_icon(a1, &file, 6), Some(&frame0));
    }

    #[test]
    fn slow_links_avoid_eagerly_prefetching_unopened_slots() {
        let a1 = Slot {
            controller: 0,
            number: 1,
        };
        let b1 = Slot {
            controller: 1,
            number: 1,
        };
        let mut slots = empty_slots();
        slots[slot_index(a1)] = SlotInfo::ready_legacy(a1);
        slots[slot_index(b1)] = SlotInfo::ready_legacy(b1);
        let state = SystemState {
            receiver_id: None,
            console_id: None,
            mac: None,
            name: None,
            hostname: None,
            network: system::NetworkKind::Modem,
            net_ready: true,
            waiting_dial: false,
            modem_connected: true,
            ip: Some("192.168.2.98".into()),
            serial: system::SerialKind::None,
            gdemu: false,
            ntp_enabled: true,
            clock_status: system::ClockStatus::Synced,
            local_time: None,
            timezone: "UTC".into(),
            checkpoint: true,
            checkpoint_status: system::CheckpointFlashStatus::Ok,
            bios_available: true,
            language: system::BiosLanguage::English,
            stereo: true,
            autostart: true,
            vga_cable: Some(true),
            force_vga: Some(false),
            fast_boot: Some(false),
            games_view: Some(system::GamesLayout::List),
        };
        let probed = ProbedConsole {
            endpoint: Endpoint::Network((Ipv4Addr::new(192, 168, 2, 98), 17421).into()),
            receiver_id: None,
            system: Some(state),
            legacy_timezone: None,
            legacy_checkpoint: None,
            slots,
            games: Vec::new(),
        };
        let mut session = ConsoleSession::from_probe(ConsoleId(1), probed);
        assert!(session.is_slow_link());
        assert!(session.prefetch_queue.is_empty());

        // Opening A1 queues its missing file details once its catalog is loaded.
        let raw_name = *b"SAVE01\0\0\0\0\0\0";
        session.active_slot = Some(a1);
        session.apply_catalog(
            a1,
            RichCatalog {
                total_blocks: Some(200),
                free_blocks: Some(196),
                icons_supported: true,
                files: vec![RichFile {
                    raw_name,
                    display_name: "SAVE01".into(),
                    file_type: 0x33,
                    protected: false,
                    blocks: 4,
                    directory_index: 0,
                    modified: String::new(),
                    icon: None,
                }],
            },
            false,
        );
        assert_eq!(
            session.prefetch_queue.front(),
            Some(&PrefetchItem::FileDetails(a1, raw_name))
        );
    }
}
