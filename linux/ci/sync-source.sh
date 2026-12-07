#!/bin/bash
# Incremental Linux build: sync a freshly unpacked source tree into the kept build tree (0.7.4).
# Only files whose CONTENT changed get a new time stamp (rsync --checksum), so ninja and the launcher's make-style check
# rebuild only what depends on them. Usage: linux/ci/sync-source.sh <new tree> <kept tree> <log file>
#
# Kept, never part of src.tar (all git-ignored): build outputs, the copied game executables, the SDK / stb links, the
# AppImage work folder, and - new in 0.7.4 - the recompiler's output Gears*-Native/generated/<ver>/. Without that last
# exclude, `--delete` removed generated/ on every run (it isn't in git, so it isn't in src.tar), and every incremental
# build ran codegen and rebuilt every game. The xex / xexp sync still triggers codegen when the game executable changes.
#
# The PC job template (linux0731.sh and its copies, "source: the tree synced into the kept build tree" step) can call
# this script instead of its own rsync. Or change its rsync line
#   --exclude='/linux/appimage/work/' --exclude='/out/' \
# to
#   --exclude='/linux/appimage/work/' --exclude='/out/' --exclude='/*/generated/' \
set -euo pipefail
NEW=${1:?new tree}; KEPT=${2:?kept tree}; LOG=${3:?log file}
mkdir -p "$KEPT"
rsync -rlc --delete --itemize-changes \
  --exclude='/*/build/' --exclude='/Gears2-Native/cogbox/build-linux/' --exclude='/*/game/' \
  --exclude='/Gears2-Native/third_party/rexglue-sdk' --exclude='/Gears2-Native/third_party/stb' \
  --exclude='/linux/appimage/work/' --exclude='/out/' --exclude='/*/generated/' \
  "${NEW%/}/" "${KEPT%/}/" > "$LOG"
echo "  $(grep -c '^>f' "$LOG" || true) file(s) changed or new, $(grep -c '^\*deleting' "$LOG" || true) removed:"
grep -E '^(>f|\*deleting)' "$LOG" | head -40 | sed 's/^/    /' || true   # no changes = grep finds nothing (pipefail)
# the codegen output must survive the sync (0.7.4): no deletion under any generated/ folder
if grep -E '^\*deleting +[^/]+/generated/' "$LOG"; then
  echo "linux/ci/sync-source.sh: the sync removed generated code - the exclude above is missing" >&2
  exit 1
fi
