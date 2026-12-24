# Source this after scripts/env.sh: the tvOS apps of our own, built and put into a tvOS root.
# An app is a directory here with a build.sh (see common/build-app.sh). To add one, add it to the list below.
#   TVOS_APPS="hello debug"   only these; TVOS_APPS= none. HELLO=0, as before, leaves HelloTV out.

ALL_TVOS_APPS="hello:HelloTV debug:DebugTV youtube:TubeTV jellyfin:JellyTV files:FilesTV"     # directory:bundle (its ID is org.rpi-xnu.BUNDLE)

tvos_app_pairs() {
  local pair
  for pair in $ALL_TVOS_APPS; do
    [ "$pair" = hello:HelloTV ] && [ "${HELLO:-1}" = 0 ] && continue
    [[ " ${TVOS_APPS-$(echo "$ALL_TVOS_APPS" | sed 's/:[^ ]*//g')} " == *" ${pair%%:*} "* ]] && echo "$pair"
  done
  return 0
}
tvos_app_bundles() { tvos_app_pairs | sed 's/.*://'; }

build_tvos_apps() {
  local pair
  for pair in $(tvos_app_pairs); do
    quiet "$RPX_ROOT/userland/${pair%%:*}/build.sh" "$RPX_ROOT/build/userland/${pair##*:}.app" || return 1
  done
}

# install_tvos_apps ROOT: the chosen ones in, any of the others out
install_tvos_apps() {
  local pair app
  for pair in $ALL_TVOS_APPS; do rm -rf "$1/Applications/${pair##*:}.app"; done
  for app in $(tvos_app_bundles); do cp -RX "$RPX_ROOT/build/userland/$app.app" "$1/Applications/" || return 1; done
}

# LaunchServices' database, if an earlier boot saved one with only the apps that need no data container (7 of the
# 54 in /Applications: the Home screen then had Photos and Settings only). lsd asked MobileInstallation for each
# app's data container per persona, and with no personas on this kernel none was made, so the others were dropped
# without an error; libtvpi now tells lsd and installd the device has no personas (docs/TVOS-BRINGUP.md, 23). A
# store without the Music app is such a one: it is removed, and lsd rebuilds it at the next boot (a few seconds).
# So is one without one of our apps that is installed: lsd doesn't notice a new app in /Applications by itself.
refresh_tvos_app_list() {
  local R=$1 meta C
  for meta in "$R"/private/var/containers/Data/System/*/.com.apple.mobile_container_manager.metadata.plist; do
    [ "$(plutil -extract MCMMetadataIdentifier raw "$meta" 2>/dev/null)" = com.apple.lsd ] || continue
    C=$(dirname "$meta")/Library/Caches
    # mode 000 on the device, and macOS honours it here: the parent first, in its own chmod, then Caches
    chmod u+rwx "$(dirname "$C")" && chmod u+rwx "$C" || continue
    stale() {
      ! grep -q -a 'com.apple.TVMusic' "$C"/com.apple.LaunchServices-*.csstore && return 0
      local app
      for app in $(tvos_app_bundles); do
        [ -d "$R/Applications/$app.app" ] && ! grep -q -a "org.rpi-xnu.$app" "$C"/com.apple.LaunchServices-*.csstore && return 0
      done
      return 1
    }
    if ls "$C"/com.apple.LaunchServices-*.csstore >/dev/null 2>&1 && stale; then
      rm -f "$C"/*com.apple.LaunchServices-*.csstore && echo "LaunchServices database without the Home screen apps removed: lsd rebuilds it"
    fi
    chmod 000 "$C" "$(dirname "$C")"
  done
}
