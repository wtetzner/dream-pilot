#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
cd "$root"

if [[ $# -gt 1 ]]; then
    echo "Usage: $0 [macos|linux|windows]" >&2
    exit 2
fi

platform=${1:-all}
case "$platform" in
    all|--prepare-receiver) ;;
    macos) asset=dream-pilot-macos-universal.tar.gz ;;
    linux) asset=dream-pilot-linux-x86_64.tar.gz ;;
    windows) asset=dream-pilot-windows-x86_64.zip ;;
    *) echo "Unknown release platform: $platform" >&2; exit 2 ;;
esac

cargo_command=${CARGO:-cargo}
# Native macOS and the Linux containers can use different host libraries
# for build scripts and proc macros. Do not share those cached binaries.
target_dir="$root/build/release-target/$platform"
release_dir="$root/build/release"
mkdir -p "$root/build"
work=$(mktemp -d "$root/build/release-package.XXXXXX")
trap 'rm -rf -- "$work"' EXIT

copy_client_dependency_notices() {
    local metadata="$work/cargo-metadata.json"
    local dep_tree="$work/cargo-tree.txt"
    "$cargo_command" metadata --manifest-path client/Cargo.toml --format-version 1 \
        --locked --filter-platform "$1" > "$metadata"
    # cargo metadata includes inactive optional crates reachable through weak
    # dependency features (e.g. iced_renderer's iced_wgpu?/image). Use cargo tree
    # to capture the exact non-dev dependency set and active features built for
    # this target.
    "$cargo_command" tree --manifest-path client/Cargo.toml --locked \
        --target "$1" --edges no-dev --prefix none --format $'{p}\t{f}' > "$dep_tree"
    "${PYTHON:-python3}" - "$metadata" "$dep_tree" "$package/notices" "$root/client/notices" <<'PY'
import hashlib
import json
from pathlib import Path
import re
from shutil import copyfile
import sys

metadata = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
dep_tree = Path(sys.argv[2]).read_text(encoding="utf-8")
destination = Path(sys.argv[3])
fallback_directory = Path(sys.argv[4])
workspace_members = set(metadata["workspace_members"])
packages_by_nv = {}
for package in metadata["packages"]:
    if package["id"] in workspace_members:
        continue
    key = (package["name"], package["version"])
    packages_by_nv.setdefault(key, []).append(package["id"])
workspace_nvs = {
    (package["name"], package["version"])
    for package in metadata["packages"]
    if package["id"] in workspace_members
}
tree_line_re = re.compile(r"^([A-Za-z0-9_-]+) v([^\s]+)(?: .*)?$")
active_features = {}
for raw_line in dep_tree.splitlines():
    if not raw_line.strip():
        continue
    if "\t" not in raw_line:
        raise SystemExit(f"Unexpected cargo tree line: {raw_line!r}")
    pkg_part, feat_part = raw_line.split("\t", 1)
    match = tree_line_re.match(pkg_part)
    if not match:
        raise SystemExit(f"Unexpected cargo tree package entry: {pkg_part!r}")
    key = (match.group(1), match.group(2))
    if key in workspace_nvs:
        continue
    matches = packages_by_nv.get(key)
    if not matches or len(matches) != 1:
        raise SystemExit(f"Could not resolve unique metadata entry for {key[0]} {key[1]}")
    pkg_id = matches[0]
    feat_text = feat_part.removesuffix(" (*)").strip()
    feats = {f for f in feat_text.split(",") if f}
    active_features.setdefault(pkg_id, set()).update(feats)
dependencies = set(active_features)
notice_prefixes = ("LICENSE", "LICENCE", "COPYING", "COPYRIGHT", "NOTICE")
ignored_notice_dirs = {"tests", "benches", "examples"}
cantarell_sha256 = "d15f25bcdaba2e25f54c32d4e29e68fedeb1b7a1d8fbc83f7c4475916e93b55f"

# Some workspace crates omit the repository-level license when published.
# Pin external notice copies to the exact revisions that were checked.
objc2_legacy = {
    "4fc083f1c6d6784577e38b0ee8dbd344481e2fd2",
    "5237cbf081d04ef75a1f6a207b4018e7c1ae7438",
    "e282618be4c3a3b9542957e0c8540e9588472ce8",
}
objc2_workspace = {
    "b4167b582b2f75f9a1be75495c41b765344fd03c",
    "8852b424193ca41602281b3d7540d7c8ed51e49a",
    "d7d2fa23ceaa5e6096c923b081040e5d81b3b9df",
    "7b1abfd750a2cacaea71d6a56ecfb83cb7de560b",
    "8d214f5477365ffcbcbb7de058c86ed9a518efb7",
}


def missing_notice(crate, source):
    repository = (crate["repository"] or "").removesuffix(".git")
    if repository == "https://github.com/iced-rs/iced" and crate["license"] == "MIT":
        # The top-level Iced crate ships the notice for its entire workspace.
        for package in metadata["packages"]:
            if package["name"] == "iced" and package["repository"] == repository:
                license_path = Path(package["manifest_path"]).parent / "LICENSE"
                if license_path.is_file():
                    return {license_path}, "MIT notice from the Iced workspace."
    vcs_file = source / ".cargo_vcs_info.json"
    vcs = json.loads(vcs_file.read_text(encoding="utf-8")) if vcs_file.is_file() else {}
    revision = vcs.get("git", {}).get("sha1")
    if repository == "https://github.com/madsmtm/objc2":
        url = f"{repository}/blob/{revision}"
        if revision in objc2_legacy and crate["license"] == "MIT":
            return {fallback_directory / "objc2-legacy/LICENSE.txt"}, f"Source: {url}/LICENSE.txt"
        if revision in objc2_workspace and crate["license"] in {"MIT", "Zlib OR Apache-2.0 OR MIT"}:
            return {
                fallback_directory / "objc2-workspace/LICENSE.md",
                fallback_directory / "objc2-workspace/LICENSE-MIT.txt",
            }, (
                f"Source: {url}/LICENSE.md\n"
                "The MIT option is used where multiple licenses are offered.\n"
                "MIT grant and historical copyright notice from: "
                "https://github.com/madsmtm/objc2/blob/"
                "4fc083f1c6d6784577e38b0ee8dbd344481e2fd2/LICENSE.txt"
            )
    if (repository == "https://github.com/DoumanAsh/clipboard-win"
            and revision == "a71229f8eab05000491982a0e6b4b3e66b3e0c6c"
            and crate["license"] == "BSL-1.0"):
        return {fallback_directory / "clipboard-win/LICENSE"}, f"Source: {repository}/blob/{revision}/LICENSE"
    if (repository == "http://github.com/SSheldon/rust-dispatch"
            and revision == "82d6c7a5b75dc0c71c3f46f87bb6c16a476f7748"
            and crate["license"] == "MIT"):
        return {fallback_directory / "dispatch/LICENSE-MIT.txt"}, (
            "Source: https://github.com/SSheldon/rust-dispatch/blob/"
            f"{revision}/Cargo.toml\n"
            "The pinned crate and source tree declare MIT but have no separate "
            "license or copyright notice. This is the standard SPDX MIT text.\n"
            f"Authors: {', '.join(crate['authors'])}"
        )
    raise SystemExit(f"No license or notice files found for {crate['name']} {crate['version']}")


for crate in metadata["packages"]:
    if crate["id"] not in dependencies:
        continue
    source = Path(crate["manifest_path"]).parent
    features = active_features[crate["id"]]
    notices = {}
    for path in source.rglob("*"):
        if not path.is_file() or path.suffix == ".rs":
            continue
        rel = path.relative_to(source)
        if len(rel.parts) > 1 and rel.parts[0] in ignored_notice_dirs:
            continue
        if path.name.upper().startswith(notice_prefixes):
            notices[rel] = path
    if crate["license_file"]:
        rel = Path(crate["license_file"])
        notices[rel] = source / rel
    provenance_lines = []
    if not notices:
        fallback_notices, provenance = missing_notice(crate, source)
        for path in fallback_notices:
            notices[Path(path.name)] = path
        if provenance is not None:
            provenance_lines.append(provenance)
    if crate["name"] == "self_cell" and crate["license"] == "Apache-2.0 OR GPL-2.0-only":
        notices.pop(Path("LICENSE-GPLv2"), None)
        if Path("LICENSE-APACHE") not in notices:
            raise SystemExit(f"Expected LICENSE-APACHE for self_cell {crate['version']}")
        provenance_lines.append("DreamPilot uses self_cell under the Apache-2.0 license option.")
    if crate["name"] == "unescaper" and crate["license"] == "MIT OR GPL-3.0-only":
        notices.pop(Path("LICENSE-GPL3"), None)
        if Path("LICENSE-MIT") not in notices:
            raise SystemExit(f"Expected LICENSE-MIT for unescaper {crate['version']}")
        provenance_lines.append("DreamPilot uses unescaper under the MIT license option.")
    if crate["name"] == "iced_graphics" and (source / "fonts/Iced-Icons.ttf").is_file():
        provenance_lines.append(
            "Bundles fonts/Iced-Icons.ttf (Copyright (C) 2020 by original authors @ fontello.com)."
        )
    if crate["name"] == "sctk-adwaita" and "ab_glyph" in features:
        font = source / "src/title/Cantarell-Regular.ttf"
        if not font.is_file():
            raise SystemExit(f"Expected Cantarell-Regular.ttf in sctk-adwaita {crate['version']}")
        digest = hashlib.sha256(font.read_bytes()).hexdigest()
        if digest != cantarell_sha256:
            raise SystemExit(
                f"Cantarell-Regular.ttf SHA-256 mismatch in sctk-adwaita {crate['version']}: {digest}"
            )
        notices[Path("CANTARELL-OFL.txt")] = fallback_directory / "cantarell/OFL.txt"
    if crate["name"] == "wayland-protocols-plasma":
        version = crate["version"]
        if Path("plasma-wayland-protocols/COPYING.LIB") not in notices:
            raise SystemExit(
                f"Expected plasma-wayland-protocols/COPYING.LIB in wayland-protocols-plasma {version}"
            )
        provenance_lines.append(
            f"wayland-protocols-plasma {version} is MIT-licensed and generates bindings from KDE's\n"
            "plasma-wayland-protocols XML definitions, including blur.xml\n"
            "(Copyright 2015 Martin Gräßlin, Marco Martin; SPDX-License-Identifier: LGPL-2.1-or-later;\n"
            "see plasma-wayland-protocols/COPYING.LIB).\n"
            f"Source: https://static.crates.io/crates/wayland-protocols-plasma/wayland-protocols-plasma-{version}.crate"
        )
    if crate["name"] == "serialport":
        version = crate["version"]
        provenance_lines.append(
            f"serialport {version} is covered by the Mozilla Public License 2.0.\n"
            f"Source: https://static.crates.io/crates/serialport/serialport-{version}.crate"
        )
    folder = destination / f"{crate['name']}-{crate['version']}"
    folder.mkdir(exist_ok=True)
    for rel, notice in sorted(notices.items()):
        target = folder / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        copyfile(notice, target)
    if provenance_lines:
        (folder / "SOURCE.txt").write_text("\n".join(provenance_lines) + "\n", encoding="utf-8")
PY
}

build_client() {
    local target=$1 builder=${2:-$cargo_command}
    "$builder" build --manifest-path client/Cargo.toml --target-dir "$target_dir" \
        --locked --release --target "$target"
    copy_client_dependency_notices "$target"
}

build_cross_client() {
    local target=$1
    if ! command -v cross >/dev/null; then
        echo "Building $target requires cross and a running container engine, or a configured cross-linker." >&2
        return 1
    fi

    # cross 0.2.5's x86-64 images are amd64-only. On Apple Silicon tell
    # Docker which platform to pull and run unless the caller overrides it.
    if [[ $(uname -s) == Darwin && $(uname -m) == arm64 ]]; then
        export DOCKER_DEFAULT_PLATFORM="${DOCKER_DEFAULT_PLATFORM:-linux/amd64}"
        export CROSS_CONTAINER_OPTS="${CROSS_CONTAINER_OPTS:---platform $DOCKER_DEFAULT_PLATFORM}"
    fi
    build_client "$target" cross
}

copy_rust_notice() {
    local sysroot notice
    sysroot=$(rustc --print sysroot)
    if command -v cygpath >/dev/null; then
        sysroot=$(cygpath -u "$sysroot")
    fi
    notice="$sysroot/share/doc/rust/COPYRIGHT-library.html"
    if [[ ! -f "$notice" ]]; then
        echo "Rust library notices are missing. Run rustup component add rust-docs." >&2
        return 1
    fi
    cp "$notice" "$package/notices/Rust-library.html"
}

copy_dreamcast_notices() {
    local notices=$1 revision chain newlib_root gcc_root
    local -a newlib_archives gcc_archives boot_notices
    revision=$(git -C kos rev-parse HEAD)
    chain="$root/build/kos-chain/$revision/dreamcast/utils/kos-chain"
    shopt -s nullglob
    newlib_archives=("$chain"/newlib-*.tar.gz)
    gcc_archives=("$chain"/gcc-*.tar.xz)
    boot_notices=("$root"/build/disc-tools/mkdcdisc-*/LICENSE)
    shopt -u nullglob
    if [[ ${#newlib_archives[@]} != 1 || ${#gcc_archives[@]} != 1 || ${#boot_notices[@]} != 1 ]]; then
        echo "Expected the SH-4 Newlib and GCC source archives and the mkdcdisc license from make disc." >&2
        return 1
    fi

    cp kos/doc/license/LICENSE.KOS "$notices/KallistiOS.txt"
    cp kos/doc/license/LICENSE.BSD "$notices/KallistiOS-BSD.txt"
    cp kos/AUTHORS "$notices/KallistiOS-authors.txt"
    cp kos/utils/makeip/LICENSE "$notices/KallistiOS-makeip.txt"
    cp dreamcast/src/receiver_font.LICENSE "$notices/receiver-font.txt"
    cp "${boot_notices[0]}" "$notices/mkdcdisc.txt"
    newlib_root=$(basename "${newlib_archives[0]}" .tar.gz)
    gcc_root=$(basename "${gcc_archives[0]}" .tar.xz)
    tar -xOf "${newlib_archives[0]}" "$newlib_root/COPYING.NEWLIB" > "$notices/Newlib.txt"
    tar -xOf "${gcc_archives[0]}" "$gcc_root/COPYING3" > "$notices/GCC-GPL-3.0.txt"
    tar -xOf "${gcc_archives[0]}" "$gcc_root/COPYING.RUNTIME" > "$notices/GCC-Runtime-Exception.txt"
}

prepare_receiver() {
    local destination=$1
    "${MAKE:-make}" disc
    mkdir -p "$destination/notices"
    cp build/dream-pilot.elf build/gdemu/disc.cdi "$destination/"
    copy_dreamcast_notices "$destination/notices"
}

if [[ "$platform" == --prepare-receiver ]]; then
    prepare_receiver "$root/build/release-receiver"
    exit 0
fi

receiver_dir=${DREAM_PILOT_RECEIVER_DIR:-}
if [[ -z "$receiver_dir" ]]; then
    receiver_dir="$work/receiver"
    prepare_receiver "$receiver_dir"
fi
if [[ ! -s "$receiver_dir/disc.cdi" || ! -s "$receiver_dir/dream-pilot.elf" ||
      ! -d "$receiver_dir/notices" ]]; then
    echo "Incomplete Dreamcast receiver in $receiver_dir. Expected disc.cdi, dream-pilot.elf, and notices." >&2
    exit 1
fi

if [[ "$platform" == all ]]; then
    failed=()
    for platform in macos linux windows; do
        printf '\nBuilding %s release...\n' "$platform"
        if ! DREAM_PILOT_RECEIVER_DIR="$receiver_dir" "$BASH" "$root/${BASH_SOURCE[0]##*/}" "$platform"; then
            failed+=("$platform")
        fi
    done
    if (( ${#failed[@]} )); then
        printf 'Failed release targets: %s\n' "${failed[*]}" >&2
        exit 1
    fi
    exit 0
fi

package="$work/package"
mkdir -p "$release_dir" "$package/notices"
cp LICENSE "$receiver_dir/disc.cdi" "$receiver_dir/dream-pilot.elf" "$package/"
cp -R "$receiver_dir/notices/." "$package/notices/"

case "$platform" in
    macos)
        build_client aarch64-apple-darwin
        build_client x86_64-apple-darwin
        lipo -create -output "$package/dream-pilot" \
            "$target_dir/aarch64-apple-darwin/release/dream-pilot" \
            "$target_dir/x86_64-apple-darwin/release/dream-pilot"
        lipo "$package/dream-pilot" -verify_arch arm64 x86_64
        chmod +x "$package/dream-pilot"
        copy_rust_notice
        bash tools/macos_bundle.sh "$package/DreamPilot.app" "$package/dream-pilot" "$package/disc.cdi" "$package/notices"
        ;;
    linux)
        # Iced uses the host's windowing libraries, which require a dynamic
        # Linux build (including when the same binary is used from the CLI).
        if [[ ( $(uname -s) != Linux || $(uname -m) != x86_64 ) &&
              -z ${CARGO:-} && -z ${CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER:-} ]]; then
            build_cross_client x86_64-unknown-linux-gnu
        else
            build_client x86_64-unknown-linux-gnu
        fi
        cp "$target_dir/x86_64-unknown-linux-gnu/release/dream-pilot" "$package/dream-pilot"
        mkdir -p "$package/share/applications" "$package/share/icons/hicolor/512x512/apps"
        cp client/assets/dream-pilot.desktop "$package/share/applications/"
        cp client/assets/dream-pilot.png "$package/share/icons/hicolor/512x512/apps/"
        copy_rust_notice
        ;;
    windows)
        if [[ ( $(uname -s) == Darwin || $(uname -s) == Linux ) &&
              -z ${CARGO:-} && -z ${CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_LINKER:-} ]]; then
            build_cross_client x86_64-pc-windows-msvc
        else
            build_client x86_64-pc-windows-msvc
        fi
        cp "$target_dir/x86_64-pc-windows-msvc/release/dream-pilot.exe" "$package/dream-pilot.exe"
        copy_rust_notice
        ;;
esac

case "$asset" in
    *.tar.gz)
        # Keep macOS extended attributes out of the portable archives.
        extra=()
        case "$platform" in
            macos) extra+=(DreamPilot.app) ;;
            linux) extra+=(share) ;;
        esac
        COPYFILE_DISABLE=1 tar -czf "$work/$asset" -C "$package" dream-pilot dream-pilot.elf disc.cdi LICENSE notices "${extra[@]}"
        ;;
    *.zip)
        "${PYTHON:-python3}" - "$package" "$work/$asset" <<'PY'
from pathlib import Path
import sys
from zipfile import ZIP_DEFLATED, ZipFile

package = Path(sys.argv[1])
with ZipFile(sys.argv[2], "w", ZIP_DEFLATED) as archive:
    for entry in sorted(package.rglob("*")):
        if entry.is_file():
            archive.write(entry, entry.relative_to(package).as_posix())
PY
        ;;
esac

mv -- "$work/$asset" "$release_dir/$asset"
printf 'Built %s\n' "$release_dir/$asset"
