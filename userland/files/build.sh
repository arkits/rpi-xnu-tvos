#!/bin/bash
# Build FilesTV.app for tvOS: a viewer for the shares of SMB servers (see ../common/build-app.sh).
# usage: build.sh [OUT]   default: build/userland/FilesTV.app      env: FILES_SERVER=smb://name[/share], shown first
APP='FilesTV'
BUNDLE_ID='org.rpi-xnu.FilesTV'
DISPLAY_NAME='Files'
SCENE_DELEGATE='FilesSceneDelegate'
SRCS='main.m viewer.m smb.m find.m ../common/kit.m ../common/player.m'
FRAMEWORKS='CoreGraphics ImageIO AVFoundation AVFAudio CoreMedia QuartzCore Security UniformTypeIdentifiers'
ICON_TEXT='SMB'
SHELF_TEXT='Files on the network'
ICON_COLORS='e08a1e 7a3b0c'
D=$(cd "$(dirname "$0")/../.." && pwd)/deps/libsmb2
"$(dirname "$0")/build-smb2.sh" || exit 1
CFLAGS_EXTRA="-isystem $D/libsmb2-libsmb2-7.0.0/include"
LIBS_EXTRA="$D/tvos/libsmb2.a"
[ ! -f "$(dirname "$0")/../local.sh" ] || source "$(dirname "$0")/../local.sh"
EXTRA_PLIST="<key>DefaultServer</key><string>${FILES_SERVER:-}</string>"
source "$(dirname "$0")/../common/build-app.sh"
