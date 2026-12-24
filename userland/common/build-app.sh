# Source this from an app's build.sh: builds a tvOS app of our own: arm64, UIKit, an icon (icon.swift beside build.sh), ad-hoc
# signed (the kernel's AMFI stand-in takes ad-hoc code). scripts/prepare-tvos-root.sh installs it in /Applications.
# Set before: APP (the bundle's and the program's name), BUNDLE_ID, DISPLAY_NAME (under the icon), SCENE_DELEGATE (class),
#   SRCS (files beside build.sh).
# May be set: FRAMEWORKS (besides UIKit and Foundation), EXTRA_PLIST (more Info.plist keys),
#   RESOURCES (a directory to copy into the bundle), CFLAGS_EXTRA and LIBS_EXTRA (words for the compiler, before and after the sources).
# The build.sh's argument is the bundle to make; default: build/userland/$APP.app
set -euo pipefail
COMMON=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd)
# What is for this network only (which servers) stays out of the repository: userland/local.sh, in .gitignore, or the
# environment. FILES_SERVER=smb://name[/share], JELLYFIN_SERVER=http://name:8096
[ ! -f "$COMMON/../local.sh" ] || source "$COMMON/../local.sh"
OUT=${1:-$HERE/../../build/userland/$APP.app}
T=$(dirname "$OUT")/$APP.build; rm -rf "$OUT" "$T"; mkdir -p "$OUT" "$T"
SDK="--sdk appletvos"; MIN=26.0

fw=(); for f in UIKit Foundation ${FRAMEWORKS:-}; do fw+=(-framework "$f"); done
src=(); for f in $SRCS; do src+=("$HERE/$f"); done
xcrun $SDK clang -target arm64-apple-tvos$MIN -fobjc-arc -Os -Wall -Wextra -I"$COMMON" ${CFLAGS_EXTRA:-} \
  "${fw[@]}" -o "$OUT/$APP" "${src[@]}" ${LIBS_EXTRA:-}

# The icon: a layered image stack (0 is the back; tvOS wants two layers to five) and the Top Shelf images, in an asset catalog
xcrun --sdk macosx swiftc -parse-as-library -module-cache-path "$T/modules" -o "$T/make-icon" "$COMMON/make-icon.swift" "$HERE/icon.swift"
layers=$("$T/make-icon" "$T" "$DISPLAY_NAME")
A=$T/Assets.xcassets; B="$A/App Icon & Top Shelf Image.brandassets"
info='"info":{"author":"xcode","version":1}'
stack() {   # stack DIR SUFFIX SCALES...
  local d="$B/$1.imagestack" s=$2; shift 2
  local list="" layer
  for ((layer = layers; layer >= 0; layer--)); do             # the front one first
    list="$list${list:+,}{\"filename\":\"$layer.imagestacklayer\"}"
    local l="$d/$layer.imagestacklayer"; mkdir -p "$l/Content.imageset"; echo "{$info}" > "$l/Contents.json"
    local images=""
    for sc in "$@"; do
      local f=$layer-$s$([ $sc = 2x ] && echo @2x).png; cp "$T/$f" "$l/Content.imageset/"
      images="$images${images:+,}{\"idiom\":\"tv\",\"scale\":\"$sc\",\"filename\":\"$f\"}"
    done
    echo "{\"images\":[$images],$info}" > "$l/Content.imageset/Contents.json"
  done
  echo "{\"layers\":[$list],$info}" > "$d/Contents.json"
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
  > "$T/actool.log" 2>&1 || { cat "$T/actool.log" >&2; echo "actool failed" >&2; exit 1; }
grep -i 'error\|warning' "$T/actool.log" || true

cat > "$T/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
  <key>CFBundleExecutable</key><string>$APP</string>
  <key>CFBundleName</key><string>$APP</string>
  <key>CFBundleDisplayName</key><string>$DISPLAY_NAME</string>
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
      <key>UISceneDelegateClassName</key><string>$SCENE_DELEGATE</string>
    </dict></array></dict>
  </dict>
  <key>UIRequiredDeviceCapabilities</key><array><string>arm64</string></array>
  ${EXTRA_PLIST:-}
</dict></plist>
PLIST
/usr/libexec/PlistBuddy -c "Merge $T/icon.plist" "$T/Info.plist" >/dev/null
plutil -convert binary1 -o "$OUT/Info.plist" "$T/Info.plist"
printf 'APPL????' > "$OUT/PkgInfo"
[ -z "${RESOURCES:-}" ] || cp -RX "$RESOURCES" "$OUT/"
# (the identifier is what the keychain files an app's secrets under; without one it refuses)
cat > "$T/entitlements.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>application-identifier</key><string>$BUNDLE_ID</string>
<key>keychain-access-groups</key><array><string>$BUNDLE_ID</string></array></dict></plist>
PLIST
msg=$(codesign -f -s - --timestamp=none --generate-entitlement-der --entitlements "$T/entitlements.plist" "$OUT" 2>&1) || { printf '%s\n' "$msg" >&2; exit 1; }
echo "built $OUT"
