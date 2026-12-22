#!/bin/bash
# Build TubeTV.app for tvOS: youtube.com/tv in WebKit (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/TubeTV.app
APP='TubeTV'
BUNDLE_ID='org.rpi-xnu.TubeTV'
DISPLAY_NAME='YouTube Web'
SCENE_DELEGATE='TubeSceneDelegate'
FRAMEWORKS='QuartzCore'
SRCS='main.m'
ICON_TEXT='YT'
SHELF_TEXT='youtube.com/tv'
ICON_COLORS='c4302b 3d0c11'
source "$(dirname "$0")/../common/build-app.sh"
