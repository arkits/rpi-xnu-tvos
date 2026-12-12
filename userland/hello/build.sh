#!/bin/bash
# Build HelloTV.app for tvOS: arm64, UIKit, an icon from make-icon.swift, ad-hoc signed (the kernel's AMFI stand-in
# takes ad-hoc code). prepare-tvos-root.sh installs it in /Applications.
# usage: build.sh [OUT]   default: build/userland/HelloTV.app
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/../../build/userland/HelloTV.app}
T=$(dirname "$OUT")/HelloTV.build; rm -rf "$OUT" "$T"; mkdir -p "$OUT" "$T"
SDK="--sdk appletvos"; MIN=26.0

xcrun $SDK clang -target arm64-apple-tvos$MIN -fobjc-arc -Os -Wall -Wextra -framework UIKit -framework Foundation \
  -o "$OUT/HelloTV" "$HERE/main.m"

# The icon: a layered image stack (tvOS wants two layers at least) and the Top Shelf images, in an asset catalog
swift "$HERE/make-icon.swift" "$T" >/dev/null
A=$T/Assets.xcassets; B="$A/App Icon & Top Shelf Image.brandassets"
info='"info":{"author":"xcode","version":1}'
stack() {   # stack DIR SUFFIX SCALES...
  local d="$B/$1.imagestack" s=$2; shift 2
  mkdir -p "$d"; echo "{\"layers\":[{\"filename\":\"Front.imagestacklayer\"},{\"filename\":\"Back.imagestacklayer\"}],$info}" > "$d/Contents.json"
  for layer in Front Back; do
    local l="$d/$layer.imagestacklayer"; mkdir -p "$l/Content.imageset"; echo "{$info}" > "$l/Contents.json"
    local lower=$(echo $layer | tr A-Z a-z) images=""
    for sc in "$@"; do
      local f=$lower-$s$([ $sc = 2x ] && echo @2x).png; cp "$T/$f" "$l/Content.imageset/"
      images="$images${images:+,}{\"idiom\":\"tv\",\"scale\":\"$sc\",\"filename\":\"$f\"}"
    done
    echo "{\"images\":[$images],$info}" > "$l/Content.imageset/Contents.json"
  done
}
imageset() {   # imageset NAME FILE
  local d="$B/$1.imageset"; mkdir -p "$d"; cp "$T/$2.png" "$T/$2@2x.png" "$d/"
  echo "{\"images\":[{\"idiom\":\"tv\",\"scale\":\"1x\",\"filename\":\"$2.png\"},{\"idiom\":\"tv\",\"scale\":\"2x\",\"filename\":\"$2@2x.png\"}],$info}" > "$d/Contents.json"
}
mkdir -p "$B"; echo "{$info}" > "$A/Contents.json"
stack "App Icon" small 1x 2x
stack "App Icon - App Store" large 1x
imageset "Top Shelf Image" shelf
imageset "Top Shelf Image Wide" shelfwide
cat > "$B/Contents.json" <<JSON
{"assets":[
 {"filename":"App Icon - App Store.imagestack","idiom":"tv","role":"primary-app-icon","size":"1280x768"},
 {"filename":"App Icon.imagestack","idiom":"tv","role":"primary-app-icon","size":"400x240"},
 {"filename":"Top Shelf Image Wide.imageset","idiom":"tv","role":"top-shelf-image-wide","size":"2320x720"},
 {"filename":"Top Shelf Image.imageset","idiom":"tv","role":"top-shelf-image","size":"1920x720"}],$info}
JSON
xcrun actool "$A" --compile "$OUT" --platform appletvos --minimum-deployment-target $MIN --target-device tv \
  --app-icon "App Icon & Top Shelf Image" --output-partial-info-plist "$T/icon.plist" --output-format human-readable-text \
  | grep -i 'error\|warning' || true

cat > "$T/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>org.rpi-xnu.HelloTV</string>
  <key>CFBundleExecutable</key><string>HelloTV</string>
  <key>CFBundleName</key><string>HelloTV</string>
  <key>CFBundleDisplayName</key><string>Hello</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleSupportedPlatforms</key><array><string>AppleTVOS</string></array>
  <key>DTPlatformName</key><string>appletvos</string>
  <key>MinimumOSVersion</key><string>$MIN</string>
  <key>LSRequiresIPhoneOS</key><true/>
  <key>UIDeviceFamily</key><array><integer>3</integer></array>
  <key>UIApplicationSceneManifest</key><dict>
    <key>UIApplicationSupportsMultipleScenes</key><false/>
    <key>UISceneConfigurations</key><dict><key>UIWindowSceneSessionRoleApplication</key><array><dict>
      <key>UISceneConfigurationName</key><string>Default</string>
      <key>UISceneDelegateClassName</key><string>HelloSceneDelegate</string>
    </dict></array></dict>
  </dict>
  <key>UIRequiredDeviceCapabilities</key><array><string>arm64</string></array>
</dict></plist>
PLIST
/usr/libexec/PlistBuddy -c "Merge $T/icon.plist" "$T/Info.plist" >/dev/null
plutil -convert binary1 -o "$OUT/Info.plist" "$T/Info.plist"
printf 'APPL????' > "$OUT/PkgInfo"
codesign -f -s - --timestamp=none --generate-entitlement-der "$OUT" 2>/dev/null
echo "built $OUT"
