#!/usr/bin/env bash
# Symlinks the project's Arduino library into the IDE's library folder, so the
# sketches can say #include <CanObd.h> and the source of truth stays in this
# repo rather than being copied into ~/Documents.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SRC="$REPO/src/libraries/CanObd"
DEST_DIR="${ARDUINO_LIBRARIES:-$HOME/Documents/Arduino/libraries}"
DEST="$DEST_DIR/CanObd"

[ -d "$SRC" ] || { echo "not found: $SRC" >&2; exit 1; }
mkdir -p "$DEST_DIR"

if [ -L "$DEST" ]; then
  echo "replacing existing symlink $DEST"
  rm "$DEST"
elif [ -e "$DEST" ]; then
  echo "$DEST exists and is not a symlink -- move it aside first" >&2
  exit 1
fi

ln -s "$SRC" "$DEST"
echo "linked $DEST -> $SRC"
echo
echo "Also required, from Library Manager: \"mcp_can\" by Cory J. Fowler."
