#!/usr/bin/env bash
# Builds "Dreama Host Streaming Preview.app" (menu-bar only, LSUIElement) from the SwiftPM product
# and signs it ad hoc. Output: host/mac/build/Dreama Host Streaming Preview.app
# User-facing name 「Dreama Host 串流预览版」 until this pipeline is folded into Dreama Host (host/);
# the bundle id, data folders and protocol keep the Dreama Host names.
#
# usage: scripts/build-app.sh [--debug] [--sign <identity>]
#   --sign   a Developer ID / Apple Development identity; default "-" (ad hoc). Screen Recording
#            and Accessibility permissions are tied to the signature: an ad-hoc build that is
#            rebuilt counts as a new app and must be granted again.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PACKAGE_DIR="$(dirname "$SCRIPT_DIR")"
configuration=release
identity="-"
# A stable signing identity keeps macOS privacy grants (Screen Recording, Accessibility) across
# rebuilds; ad hoc signatures change every build. Set it once, locally, in the gitignored file
# host/mac/.signing-identity (an identity name or SHA-1 from `security find-identity -p codesigning`)
# or in DREAMA_HOST_SIGN_IDENTITY. --sign still wins.
if [[ -n "${DREAMA_HOST_SIGN_IDENTITY:-}" ]]; then
    identity="$DREAMA_HOST_SIGN_IDENTITY"
elif [[ -s "$PACKAGE_DIR/.signing-identity" ]]; then
    identity="$(head -n1 "$PACKAGE_DIR/.signing-identity" | tr -d '[:space:]')"
fi
while [[ $# -gt 0 ]]; do
    case "$1" in
        --debug) configuration=debug; shift ;;
        --sign) [[ $# -ge 2 ]] || { echo "build-app: --sign needs a value" >&2; exit 2; }; identity="$2"; shift 2 ;;
        -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
        *) echo "build-app: unknown option $1" >&2; exit 2 ;;
    esac
done

version="$(sed -n 's/.*static let string = "\(.*\)".*/\1/p' "$PACKAGE_DIR/Sources/DreamaHostCore/Version.swift")"
bundle_id="$(sed -n 's/.*static let bundleIdentifier = "\(.*\)".*/\1/p' "$PACKAGE_DIR/Sources/DreamaHostCore/Version.swift")"
[[ -n "$version" && -n "$bundle_id" ]] || { echo "build-app: cannot read Version.swift" >&2; exit 1; }

cd "$PACKAGE_DIR"
swift build -c "$configuration" --product DreamaHost
bin_dir="$(swift build -c "$configuration" --show-bin-path)"

app="$PACKAGE_DIR/build/Dreama Host Streaming Preview.app"
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
cp "$bin_dir/DreamaHost" "$app/Contents/MacOS/DreamaHost"
# the strings go straight into Contents/Resources (L10n looks there first); a SwiftPM resource
# bundle at the app root would break the code signature
cp -R "$PACKAGE_DIR/Sources/DreamaHostCore/Resources/zh-Hans.lproj" "$app/Contents/Resources/"
# Finder, login items and the privacy lists show the Chinese name (LSHasLocalizedDisplayName; the
# unlocalized CFBundleDisplayName must equal the .app file name for that to apply)
cat > "$app/Contents/Resources/zh-Hans.lproj/InfoPlist.strings" <<'STRINGS'
"CFBundleName" = "Dreama Host 串流预览版";
"CFBundleDisplayName" = "Dreama Host 串流预览版";
"NSLocalNetworkUsageDescription" = "Dreama Host 串流预览版通过局域网把画面、声音和深度发给头显。";
STRINGS

cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key><string>zh-Hans</string>
    <key>CFBundleExecutable</key><string>DreamaHost</string>
    <key>CFBundleIdentifier</key><string>${bundle_id}</string>
    <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
    <key>CFBundleName</key><string>Dreama Host Streaming Preview</string>
    <key>CFBundleDisplayName</key><string>Dreama Host Streaming Preview</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>${version}</string>
    <key>CFBundleVersion</key><string>${version}</string>
    <key>CFBundleLocalizations</key><array><string>zh-Hans</string></array>
    <key>LSMinimumSystemVersion</key><string>13.0</string>
    <key>LSUIElement</key><true/>
    <key>LSHasLocalizedDisplayName</key><true/>
    <key>NSHighResolutionCapable</key><true/>
    <key>NSLocalNetworkUsageDescription</key><string>Dreama Host 串流预览版通过局域网把画面、声音和深度发给头显。</string>
    <key>NSBonjourServices</key><array><string>_dreama-host._tcp</string></array>
</dict>
</plist>
PLIST

codesign --force --sign "$identity" --timestamp=none --options runtime "$app"
codesign --verify --strict "$app"
echo "build-app: $app ($version, $bundle_id, signed: $identity)"
