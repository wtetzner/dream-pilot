use iced::{window, Size};

#[cfg(target_os = "macos")]
pub(super) fn companion_bundle() -> Option<std::path::PathBuf> {
    find_companion_bundle(&std::env::current_exe().ok()?)
}

#[cfg(target_os = "macos")]
fn find_companion_bundle(executable: &std::path::Path) -> Option<std::path::PathBuf> {
    use std::fs;
    use std::os::unix::fs::MetadataExt;

    let directory = executable.parent()?;
    if directory.ends_with("Contents/MacOS") {
        return None;
    }
    let original = fs::metadata(executable).ok()?;
    [
        directory.join("DreamPilot.app"),
        directory.join("build/DreamPilot.app"),
    ]
    .into_iter()
    .find(|bundle| {
        let binary = bundle.join("Contents/MacOS/dream-pilot");
        let Ok(candidate) = fs::metadata(&binary) else {
            return false;
        };
        if !bundle.join("Contents/Info.plist").is_file() || !candidate.is_file() {
            return false;
        }
        // Local builds and release archives use hard links, but an archive
        // extractor may materialize independent copies. Only open the app
        // if it contains the same executable as the CLI being invoked.
        (original.dev() == candidate.dev() && original.ino() == candidate.ino())
            || (original.len() == candidate.len()
                && fs::read(executable)
                    .ok()
                    .zip(fs::read(&binary).ok())
                    .is_some_and(|(original, candidate)| original == candidate))
    })
}

#[cfg(all(test, target_os = "macos"))]
#[test]
fn finds_matching_bundle_without_relaunching_from_inside_it() {
    use std::fs;

    let root = std::env::temp_dir().join(format!(
        "dream-pilot-bundle-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos(),
    ));
    fs::create_dir(&root).unwrap();
    let executable = root.join("dream-pilot");
    fs::write(&executable, b"current client").unwrap();
    let stale = root.join("DreamPilot.app/Contents");
    fs::create_dir_all(stale.join("MacOS")).unwrap();
    fs::write(stale.join("Info.plist"), b"plist").unwrap();
    fs::write(stale.join("MacOS/dream-pilot"), b"old client").unwrap();
    assert_eq!(find_companion_bundle(&executable), None);

    let bundle = root.join("build/DreamPilot.app");
    let contents = bundle.join("Contents");
    fs::create_dir_all(contents.join("MacOS")).unwrap();
    fs::write(contents.join("Info.plist"), b"plist").unwrap();
    let app_binary = contents.join("MacOS/dream-pilot");
    fs::hard_link(&executable, &app_binary).unwrap();
    assert_eq!(find_companion_bundle(&executable), Some(bundle));
    assert_eq!(find_companion_bundle(&app_binary), None);
    fs::remove_dir_all(root).unwrap();
}

#[cfg(target_os = "macos")]
pub(super) fn launch_bundle(bundle: &std::path::Path) -> Result<(), String> {
    // Launch Services gives the GUI its bundle identity and app-switcher icon.
    // -n preserves the CLI's previous ability to open another GUI instance;
    // -W keeps the terminal command running until that instance exits.
    let status = std::process::Command::new("/usr/bin/open")
        .args(["-n", "-W"])
        .arg(bundle)
        .status()
        .map_err(|error| format!("opening {}: {error}", bundle.display()))?;
    if !status.success() {
        return Err(format!("could not open {}: {status}", bundle.display()));
    }
    Ok(())
}

pub(super) fn window_settings() -> window::Settings {
    let icon = window::icon::from_rgba(
        include_bytes!("../../assets/dream-pilot.rgba").to_vec(),
        128,
        128,
    )
    .expect("DreamPilot icon is 128×128 RGBA");

    let settings = window::Settings {
        size: Size::new(1110.0, 760.0),
        exit_on_close_request: false,
        icon: Some(icon),
        ..window::Settings::default()
    };
    #[cfg(target_os = "linux")]
    let settings = window::Settings {
        platform_specific: window::settings::PlatformSpecific {
            application_id: "dream-pilot".into(),
            ..Default::default()
        },
        ..settings
    };
    settings
}

#[cfg(target_os = "macos")]
pub(super) fn set_dock_icon() {
    use objc2::{AnyThread, MainThreadMarker};
    use objc2_app_kit::{NSApplication, NSImage};
    use objc2_foundation::NSData;

    let Some(main_thread) = MainThreadMarker::new() else {
        return;
    };
    let data = NSData::with_bytes(include_bytes!("../../assets/dream-pilot.png"));
    if let Some(image) = NSImage::initWithData(NSImage::alloc(), &data) {
        // The application retains the image and this call runs on the main thread.
        unsafe {
            NSApplication::sharedApplication(main_thread).setApplicationIconImage(Some(&image));
        }
    }
}

#[cfg(target_os = "windows")]
pub(super) fn set_taskbar_icon(id: window::Id) -> iced::Task<()> {
    use iced::window::raw_window_handle::RawWindowHandle;
    use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        LoadIconW, SendMessageW, ICON_BIG, WM_SETICON,
    };

    window::run(id, |window| {
        let Ok(handle) = window.window_handle() else {
            return;
        };
        let RawWindowHandle::Win32(handle) = handle.as_raw() else {
            return;
        };
        // The PE resource (ID 1) is shared by Windows. LoadIconW retains it for
        // the life of the process, while Iced sets the title-bar icon itself.
        unsafe {
            let instance = GetModuleHandleW(std::ptr::null());
            let icon = LoadIconW(instance, 1usize as *const u16);
            if !icon.is_null() {
                SendMessageW(handle.hwnd.get() as _, WM_SETICON, ICON_BIG as _, icon as _);
            }
        }
    })
}
