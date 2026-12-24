#!/bin/bash
# What each GL call of the window server costs a Pi 4's processor, by QEMU (glcost.c): the Home screen, then moves.
# usage: tools/glcost/run.sh IMAGE OUTDIR      then tools/glcost/report.py OUTDIR
# (IMAGE: a USB stick image with the libraries in build/userland, scripts/install-gl.sh)
set -euo pipefail
cd "$(dirname "$0")/../.."
out=$2; mkdir -p "$out"; out=$(cd "$out" && pwd)
cp build/userland/libtvpi-gl.dylib build/userland/libOSMesa.8.syms "$out/"
WSGL=force WSGL_OUT=$out WSGL_MOVES=${MOVES:-60} WSGL_MOVE_S=${MOVE_S:-1} SETTLE=${SETTLE:-30} TIMEOUT=2400 \
  WSGL_QEMU="-plugin tools/glcost/glcost.dylib,log=$out/glcost.txt,start=${START:-15000}" scripts/test-wsgl.sh "$1"
