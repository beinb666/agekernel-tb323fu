#!/usr/bin/env bash
set -euo pipefail

readonly ADB="${ADB:-adb}"
readonly PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
readonly IMAGE_DIR="$PROJECT_DIR/images"
readonly METADATA_DIR="$PROJECT_DIR/metadata"
readonly PARTITIONS=(
  abl_a
  abl_b
  xbl_a
  xbl_b
  xbl_config_a
  xbl_config_b
  xbl_ac_config_a
  xbl_ac_config_b
)

die() {
  printf 'error: %s\n' "$*" >&2
  exit 1
}

command -v "$ADB" >/dev/null 2>&1 || die "adb is not available"

serial="${1:-}"
if [[ -z "$serial" ]]; then
  serial="$($ADB devices | awk '$2 == "device" { print $1; exit }')"
fi
[[ -n "$serial" ]] || die "no authorized ADB device found"

root_uid="$($ADB -s "$serial" shell "su -c 'id -u'" | tr -d '\r')"
[[ "$root_uid" == "0" ]] || die "su did not return uid 0 (got: $root_uid)"

mkdir -p "$IMAGE_DIR" "$METADATA_DIR"

{
  printf 'serial=%s\n' "$serial"
  for prop in \
    ro.product.manufacturer \
    ro.product.model \
    ro.product.device \
    ro.build.fingerprint \
    ro.boot.slot_suffix \
    ro.boot.slot \
    ro.boot.bootdevice; do
    value="$($ADB -s "$serial" shell "getprop $prop" | tr -d '\r')"
    printf '%s=%s\n' "$prop" "$value"
  done
} > "$METADATA_DIR/device-info.txt"

: > "$METADATA_DIR/partition-map.txt"

for part in "${PARTITIONS[@]}"; do
  block="/dev/block/by-name/$part"
  exists="$($ADB -s "$serial" shell "su -c '[ -e $block ] && echo yes || echo no'" | tr -d '\r')"
  if [[ "$exists" != "yes" ]]; then
    printf 'skip: %s is not present\n' "$part" >&2
    continue
  fi

  expected_size="$($ADB -s "$serial" shell "su -c 'blockdev --getsize64 $block'" | tr -d '\r')"
  [[ "$expected_size" =~ ^[0-9]+$ ]] || die "invalid size for $part: $expected_size"

  target="$IMAGE_DIR/$part.img"
  printf 'dumping %-16s %10s bytes\n' "$part" "$expected_size"
  $ADB -s "$serial" exec-out "su -c 'dd if=$block bs=1048576 2>/dev/null'" > "$target"

  actual_size="$(wc -c < "$target" | tr -d ' ')"
  [[ "$actual_size" == "$expected_size" ]] || die "$part size mismatch: expected $expected_size, got $actual_size"

  resolved="$($ADB -s "$serial" shell "su -c 'readlink -f $block'" | tr -d '\r')"
  printf '%s %s %s\n' "$part" "$resolved" "$actual_size" >> "$METADATA_DIR/partition-map.txt"
done

(
  cd "$IMAGE_DIR"
  shasum -a 256 ./*.img > "$METADATA_DIR/SHA256SUMS"
  file ./*.img > "$METADATA_DIR/file-types.txt"
)

printf 'completed: %s\n' "$PROJECT_DIR"
