#!/bin/sh
# Regenerates the simulated Tandem pump's message codec and its test vectors
# from faketandem (github.com/jwoglom/faketandem), the Go emulator it follows:
#   components/tandemsim/include/tandem_msgs.h, components/tandemsim/src/tandem_msgs.c
#   test/host/golden_tandem.h, test/host/golden_tandem_msgs.inc
# Clones faketandem at the commit below into .cache/faketandem (ignored by
# git). FAKETANDEM_DIR=<checkout> uses that checkout instead, as it is.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
UP="$ROOT/.cache/faketandem"
COMMIT=ebd2eb0

mkdir -p "$ROOT/.cache"
if [ -n "${FAKETANDEM_DIR:-}" ]; then
    rm -rf "$UP"
    ln -s "$(cd "$FAKETANDEM_DIR" && pwd)" "$UP"
else
    if [ -L "$UP" ]; then
        rm "$UP"
    fi
    if [ ! -d "$UP/.git" ]; then
        git clone -q https://github.com/jwoglom/faketandem "$UP"
    fi
    git -C "$UP" fetch -q origin "$COMMIT" 2>/dev/null || true
    git -C "$UP" checkout -q "$COMMIT"
fi

cd "$ROOT/tools/tandemgen"
go run . -root "$ROOT"
