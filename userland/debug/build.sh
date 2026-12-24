#!/bin/bash
# Build DebugTV.app for tvOS (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/DebugTV.app
APP='DebugTV'
BUNDLE_ID='org.rpi-xnu.DebugTV'
DISPLAY_NAME='Debug'
SCENE_DELEGATE='DebugSceneDelegate'
SRCS='main.m pages.m video.m'
CFLAGS_EXTRA='-march=armv8-a+crc'
CLIPS=$(cd "$(dirname "$0")/../.." && pwd)/build/clips
"$(dirname "$0")/make-clips.sh" "$CLIPS"
RESOURCES=$CLIPS
FRAMEWORKS='CoreGraphics AVFoundation AVFAudio CoreMedia VideoToolbox CoreVideo Metal GameController QuartzCore'
source "$(dirname "$0")/../common/build-app.sh"
