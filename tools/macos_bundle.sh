#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 || $# -gt 4 ]]; then
    echo "Usage: $0 BUNDLE EXECUTABLE [DISC_IMAGE] [NOTICES_DIR]" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
contents="$1/Contents"
binary=$2
disc=${3:-}
notices=${4:-}
mkdir -p "$contents/MacOS" "$contents/Resources"

# Hard links keep release archives small and let the CLI and bundle work
# independently after extraction. Replace files atomically on local rebuilds.
install_file() {
    local source=$1 destination=$2 temporary
    if [[ -e "$destination" && "$source" -ef "$destination" ]]; then
        return
    fi
    temporary="$destination.new.$$"
    if ! ln "$source" "$temporary" 2>/dev/null; then
        cp "$source" "$temporary"
    fi
    mv -f "$temporary" "$destination"
}

install_file "$binary" "$contents/MacOS/dream-pilot"
install_file "$root/client/assets/dream-pilot.icns" "$contents/Resources/dream-pilot.icns"
install_file "$root/LICENSE" "$contents/Resources/LICENSE"
if [[ -n "$disc" && -f "$disc" ]]; then
    install_file "$disc" "$contents/Resources/disc.cdi"
fi
if [[ -n "$notices" && -d "$notices" ]]; then
    notices=${notices%/}
    rm -rf "$contents/Resources/notices"
    while IFS= read -r -d '' file; do
        relative=${file#"$notices"/}
        destination="$contents/Resources/notices/$relative"
        mkdir -p "$(dirname -- "$destination")"
        install_file "$file" "$destination"
    done < <(find "$notices" -type f -print0)
fi

version=$(sed -n 's/^version = "\([^"]*\)"$/\1/p' "$root/client/Cargo.toml" | head -n 1)
test -n "$version"
cat > "$contents/Info.plist.new.$$" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key><string>DreamPilot</string>
    <key>CFBundleDisplayName</key><string>DreamPilot</string>
    <key>CFBundleIdentifier</key><string>com.github.wtetzner.dream-pilot</string>
    <key>CFBundleExecutable</key><string>dream-pilot</string>
    <key>CFBundleIconFile</key><string>dream-pilot.icns</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>$version</string>
    <key>CFBundleVersion</key><string>$version</string>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSLocalNetworkUsageDescription</key><string>DreamPilot discovers and connects to Dreamcast consoles on your local network.</string>
</dict>
</plist>
EOF
mv -f "$contents/Info.plist.new.$$" "$contents/Info.plist"
