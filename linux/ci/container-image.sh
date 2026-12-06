#!/bin/bash
# Build the cogbox-void-build image when it is missing OR when its recipe changed (0.7.4). Usage:
#   linux/ci/container-image.sh <source tree>
# The image carries a label with a hash of linux/Containerfile.void and every file it copies in (linux/sdl3/). Before
# 0.7.4 the job built the image only when it didn't exist, so a changed Containerfile (#570: SDL3 built from source)
# never reached a PC that already had the image. In the PC job template, replace the block
#   if ! podman image exists cogbox-void-build; then ... podman build ... fi
# with
#   bash "$SRC/linux/ci/container-image.sh" "$SRC" || fail "container image build failed"
set -euo pipefail
SRC=${1:?source tree}
KEY=$(cat "$SRC/linux/Containerfile.void" "$SRC"/linux/sdl3/* | sha256sum | cut -c1-16)
HAVE=$(podman image inspect -f '{{ index .Labels "cogbox.recipe" }}' cogbox-void-build 2>/dev/null || true)
if [ "$HAVE" = "$KEY" ]; then
  echo "  cogbox-void-build is current ($KEY)"
  exit 0
fi
echo "  building cogbox-void-build (recipe ${HAVE:-none} -> $KEY)"
podman build --label "cogbox.recipe=$KEY" -t cogbox-void-build -f "$SRC/linux/Containerfile.void" "$SRC/linux/"
