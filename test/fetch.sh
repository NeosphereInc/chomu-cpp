#!/bin/sh
# Downloads files that godot/sources.txt lists into this folder, and checks
# each against its checksum there:
#   sh test/fetch.sh ngtcp2 openssl
set -eu
sources=$(dirname "$0")/../godot/sources.txt
for name in "$@"; do
  read -r sum file url <<EOF
$(grep " $name" "$sources")
EOF
  curl -fsSL --retry 3 -o "$file" "$url"
  # The checksum is a SHA-256, or a SHA-512 of 128 characters.
  bits=256
  [ ${#sum} != 128 ] || bits=512
  found=$({ "sha${bits}sum" "$file" 2>/dev/null || shasum -a "$bits" "$file"; } | cut -d' ' -f1)
  [ "$found" = "$sum" ] || { echo "$file is not the expected file" >&2; exit 1; }
done
