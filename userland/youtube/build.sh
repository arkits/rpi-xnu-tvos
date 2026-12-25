#!/bin/bash
# Build TubeTV.app for tvOS: youtube.com/tv in WebKit (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/TubeTV.app
APP='TubeTV'
BUNDLE_ID='org.rpi-xnu.TubeTV'
DISPLAY_NAME='YouTube Web'
SCENE_DELEGATE='TubeSceneDelegate'
FRAMEWORKS='QuartzCore AVFoundation AudioToolbox CoreMedia CoreGraphics CoreImage CoreVideo'
SRCS='main.m mse.m'
RESOURCES="$(cd "$(dirname "$0")" && pwd)/web"
# TUBE_HTTP=1: pages without TLS too (TUBE_URL=http://10.0.2.2:PORT/player.html, see tests/)
[ -z "${TUBE_HTTP:-}" ] || EXTRA_PLIST='<key>NSAppTransportSecurity</key><dict><key>NSAllowsArbitraryLoads</key><true/></dict>'
source "$(dirname "$0")/../common/build-app.sh"
