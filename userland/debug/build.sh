#!/bin/bash
# Build DebugTV.app for tvOS (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/DebugTV.app
APP='DebugTV'
BUNDLE_ID='org.rpi-xnu.DebugTV'
DISPLAY_NAME='Debug'
SCENE_DELEGATE='DebugSceneDelegate'
SRCS='main.m pages.m'
FRAMEWORKS='CoreGraphics AVFoundation AVFAudio CoreMedia VideoToolbox Metal GameController QuartzCore'
source "$(dirname "$0")/../common/build-app.sh"
