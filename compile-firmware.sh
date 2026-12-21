#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

IMAGE=uvk1-uvk5v3
FLASH_LIMIT=$((118 * 1024))
RAM_LIMIT=$((16 * 1024))
ASSETS_LIMIT=$((16 * 1024))
PRESET="${1:-CW}"
shift || true

cd "$(dirname "$0")"

./tools/check-protected.sh

# K1CW_NATIVE=1 builds with the arm-none-eabi-gcc, cmake and ninja in PATH
# instead of the Docker image. Releases are built with Docker.
if [[ "${K1CW_NATIVE:-0}" == "1" ]]; then
  runner=()
else
  if [[ "$(docker images -q "$IMAGE")" == "" ]]; then
    echo "Building Docker image $IMAGE..."
    docker build -q -t "$IMAGE" . >/dev/null
  fi
  runner=(docker run --rm)
  if [[ "$(uname -s)" == Linux ]]; then
    runner+=(-u "$(id -u):$(id -g)")
  fi
  runner+=(-v "$PWD":/src -w /src "$IMAGE")
fi

log_file="$(mktemp)"
trap 'rm -f "$log_file"' EXIT

"${runner[@]}" \
  bash -c 'arm-none-eabi-gcc --version | head -n 1 &&
           cmake --fresh --preset "$1" "${@:2}" &&
           cmake --build --preset "$1" -j' \
  bash "$PRESET" "$@" 2>&1 | tee "$log_file"

image_bin="build/${PRESET}/k1cw.image.bin"
assets_bin="build/${PRESET}/k1cw.assets.bin"
pkg_bin="build/${PRESET}/k1cw.bin"

flash_size="$(wc -c < "$image_bin")"
assets_size="$(wc -c < "$assets_bin")"
ram_size="$(awk '$1 == "RAM:" {
  v = $2;
  if ($3 == "KB") v *= 1024;
  else if ($3 == "MB") v *= 1024 * 1024;
  printf "%.0f\n", v;
}' "$log_file" | tail -n 1)"

echo ""
echo "=== K1-CW Build Summary (${PRESET}) ==="
printf "  FLASH  : %6d / %6d B (%5.1f%%, %d B free)\n" "$flash_size" "$FLASH_LIMIT" "$(awk "BEGIN{printf \"%.1f\", 100*$flash_size/$FLASH_LIMIT}")" "$((FLASH_LIMIT - flash_size))"
printf "  RAM    : %6d / %6d B (%5.1f%%, %d B free)\n" "$ram_size" "$RAM_LIMIT" "$(awk "BEGIN{printf \"%.1f\", 100*$ram_size/$RAM_LIMIT}")" "$((RAM_LIMIT - ram_size))"
printf "  ASSETS : %6d / %6d B (%5.1f%%, %d B free)\n" "$assets_size" "$ASSETS_LIMIT" "$(awk "BEGIN{printf \"%.1f\", 100*$assets_size/$ASSETS_LIMIT}")" "$((ASSETS_LIMIT - assets_size))"
echo "  Package: $pkg_bin"

if (( flash_size > FLASH_LIMIT )); then
  echo "ERROR: FLASH exceeded limit!" >&2
  exit 1
fi
if (( assets_size > ASSETS_LIMIT )); then
  echo "ERROR: FW_ASSETS exceeded limit!" >&2
  exit 1
fi
