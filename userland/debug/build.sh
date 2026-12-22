#!/bin/bash
# Build DebugTV.app for tvOS (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/DebugTV.app
APP='DebugTV'
BUNDLE_ID='org.rpi-xnu.DebugTV'
DISPLAY_NAME='Debug'
SCENE_DELEGATE='DebugSceneDelegate'
SRCS='main.m pages.m'
FRAMEWORKS='CoreGraphics AVFoundation AVFAudio CoreMedia VideoToolbox Metal GameController QuartzCore'
ICON_TEXT='>_'
SHELF_TEXT='Debug: sensors, buttons, display'
ICON_COLORS='0b7a4b 102a43'
source "$(dirname "$0")/../common/build-app.sh"
