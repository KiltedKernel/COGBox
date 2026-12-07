#!/bin/bash
# Prepara o rexglue-sdk usado pelo build Linux: v0.10.1 (bd833a2a) + patches do COGBox + ajustes Linux, num estado só,
# em sdk/rexglue-sdk.diff (gerado do SDK que compilou e rodou). O submódulo FFmpeg tem o patch 108 em sdk/ffmpeg.diff.
# Uso: linux/setup-sdk.sh            -> SDK em linux/work/rexglue-sdk (WORK=... muda o lugar)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK=${WORK:-$HERE/work}
SDK=$WORK/rexglue-sdk
mkdir -p "$WORK"
if [ ! -d "$SDK/.git" ]; then
  git clone https://github.com/rexglue/rexglue-sdk "$SDK"
fi
cd "$SDK"
git checkout -q bd833a2a
git submodule update --init --recursive
git apply --index --whitespace=nowarn "$HERE/sdk/rexglue-sdk.diff"
# 0.7.2: COGBox SDK patches written after the diff was made, in number order (the same files as on Windows)
# 0.7.2 parity with Windows (review b2484): patch 29 (invalid UTF-8 in a content name no longer kills the XAM thread;
# in the Windows runtimes since 082, never in the Linux diff) and the half of patch 129 the diff lacked (the keyboard /
# mouse user is published in single player too: the mouse-wheel weapon switch; the NOP stand-in is no keyboard / mouse)
for p in "$HERE/../Gears2-Native/patches/sdk-patch29-utf8-tolerant.diff" \
         "$HERE/sdk/linux-parity-patch129.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch146-local-player-online-xuid.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch147-guest-game-logs.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch148-ue3-replace-script.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch149-session-write-stats-layout.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch151-audio-worker-health.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch152-event-state-shadow-off.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch154-cross-title-content.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch155-ue3-g1-names.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch156-content-per-player.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch157-socket-open-log.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch158-input-last-state.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch159-ue3-objects-image-scan-g1-only.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch160-input-background-trace.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch165-xenia-online-xuid0.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch166-g3-achievement-write-async.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch167-hdr-off-falls-back-to-sdr.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch168-pad-extra-guide-buttons.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch169-dirty-disc-clean-exit.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch170-ds5-audio-haptics.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch161-pr503-profile-setting-virtual-dtor.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch162-pr538-chrono-steady-clamp.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch163-pr541-linux-nt-epoch.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch164-pr519-cvar-string-escape.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch171-linux-input-refresh-throttle.diff" \
         "$HERE/../Gears2-Native/patches/sdk-patch172-iso-backslash-key.diff"; do
  git apply --index --whitespace=nowarn "$p"
done
git submodule update --init --recursive   # os submódulos que o diff move de commit (catch2, imgui, sdl3, tracy, VMA)
git -C thirdparty/FFmpeg apply --whitespace=nowarn "$HERE/sdk/ffmpeg.diff"
# o CMake do jogo procura o SDK e o stb em Gears2-Native/third_party (o Gears 1 usa a mesma pasta)
TP="$HERE/../Gears2-Native/third_party"
mkdir -p "$TP"
ln -sfn "$SDK" "$TP/rexglue-sdk"
ln -sfn ../../linux/third_party/stb "$TP/stb"
echo "SDK pronto em $SDK"
