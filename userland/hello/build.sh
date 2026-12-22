#!/bin/bash
# Build HelloTV.app for tvOS (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/HelloTV.app
APP='HelloTV'
BUNDLE_ID='org.rpi-xnu.HelloTV'
DISPLAY_NAME='Hello'
SCENE_DELEGATE='HelloSceneDelegate'
SRCS='main.m'
ICON_TEXT='Hi'
SHELF_TEXT='Hello, world'
source "$(dirname "$0")/../common/build-app.sh"
