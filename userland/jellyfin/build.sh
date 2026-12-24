#!/bin/bash
# Build JellyTV.app for tvOS: a client for Jellyfin servers (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/JellyTV.app      env: JELLYFIN_SERVER=http://name:8096, offered first
APP='JellyTV'
BUNDLE_ID='org.rpi-xnu.JellyTV'
DISPLAY_NAME='Jellyfin'
SCENE_DELEGATE='JellySceneDelegate'
SRCS='main.m api.m ../common/kit.m ../common/player.m'
FRAMEWORKS='CoreGraphics ImageIO AVFoundation AVFAudio CoreMedia QuartzCore Security'
ICON_TEXT='JF'
SHELF_TEXT='Jellyfin'
ICON_COLORS='aa5cc3 00a4dc'
[ ! -f "$(dirname "$0")/../local.sh" ] || source "$(dirname "$0")/../local.sh"
# (servers at home mostly speak plain http)
EXTRA_PLIST="<key>DefaultServer</key><string>${JELLYFIN_SERVER:-}</string>
  <key>NSAppTransportSecurity</key><dict><key>NSAllowsArbitraryLoads</key><true/></dict>"
source "$(dirname "$0")/../common/build-app.sh"
