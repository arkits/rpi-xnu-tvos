#!/bin/bash
# Build TubeTV.app for tvOS: youtube.com/tv in WebKit (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/TubeTV.app
APP='TubeTV'
BUNDLE_ID='org.rpi-xnu.TubeTV'
DISPLAY_NAME='YouTube Web'
SCENE_DELEGATE='TubeSceneDelegate'
FRAMEWORKS='QuartzCore'
SRCS='main.m'
source "$(dirname "$0")/../common/build-app.sh"
