use std::env;
use std::ffi::OsString;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=assets/dream-pilot.ico");
    println!("cargo:rerun-if-changed=assets/dream-pilot.rc");
    if env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows")
        || env::var("CARGO_CFG_TARGET_ENV").as_deref() != Ok("msvc")
    {
        return;
    }

    let target = env::var("TARGET").expect("Cargo target");
    let manifest = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").expect("Cargo manifest path"));
    let resource =
        PathBuf::from(env::var_os("OUT_DIR").expect("Cargo output path")).join("dream-pilot.res");
    let mut output_arg = OsString::from("/fo");
    output_arg.push(&resource);
    let status = find_msvc_tools::find(&target, "rc.exe")
        .unwrap_or_else(|| Command::new("rc.exe"))
        .current_dir(&manifest)
        .arg("/nologo")
        .arg(output_arg)
        .arg(manifest.join("assets/dream-pilot.rc"))
        .status()
        .expect("run the Windows SDK resource compiler (rc.exe)");
    assert!(
        status.success(),
        "could not compile the DreamPilot icon resource"
    );
    println!(
        "cargo:rustc-link-arg-bin=dream-pilot={}",
        resource.display()
    );
}
