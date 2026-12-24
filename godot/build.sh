#!/bin/sh
# Builds the add-on for a Mac, into a game's folder:
#   GODOT=/path/to/Godot godot/build.sh path/to/game/addons/chomu
# GODOT is any Godot from 4.3 on. It writes out its own C interface. NGTCP2 and
# OPENSSL are the folders of the static libraries. The defaults are Homebrew's.
# Those are made for the Mac's own processor and macOS version, so the add-on
# needs them too. ARCHS and MACOS say otherwise, for libraries that allow it.
set -eu
GODOT=${GODOT:-godot}
NGTCP2=${NGTCP2:-/opt/homebrew/opt/libngtcp2}
OPENSSL=${OPENSSL:-/opt/homebrew/opt/openssl@4}
ARCHS=${ARCHS:-$(uname -m)}
MACOS=${MACOS:-$(sw_vers -productVersion)}

source=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT

(cd "$work" && "$GODOT" --headless --dump-gdextension-interface --quit >/dev/null)
# shellcheck disable=SC2046
clang++ -std=c++17 -O2 $(printf ' -arch %s' $ARCHS) -mmacosx-version-min="$MACOS" -shared -fvisibility=hidden -fno-exceptions -fno-rtti \
  -Wall -Wextra -Wpedantic -Werror -ffile-prefix-map="$(dirname "$source")"=chomu \
  -isystem "$work" -isystem "$NGTCP2/include" -isystem "$OPENSSL/include" \
  "$source"/*.cpp "$source"/../src/*.cpp \
  "$NGTCP2/lib/libngtcp2_crypto_ossl.a" "$NGTCP2/lib/libngtcp2.a" \
  "$OPENSSL/lib/libssl.a" "$OPENSSL/lib/libcrypto.a" \
  -lcurl \
  -Wl,-install_name,@rpath/libchomu_godot.macos.dylib \
  -Wl,-dead_strip -Wl,-exported_symbol,_chomu_godot_init -Wl,-x \
  -o "$out/libchomu_godot.macos.dylib"
cp "$source/chomu.gdextension" "$out/"
