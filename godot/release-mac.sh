#!/bin/sh
# Makes the add-on's download for the Mac: a zip with `addons/chomu`, to unzip
# into a game. Its library runs on Apple silicon and Intel, on macOS 11 and
# later, and needs nothing but macOS itself.
#   GODOT=/path/to/Godot godot/release-mac.sh ngtcp2-1.27.0.tar.xz openssl-4.1.1.tar.gz chomu-godot-mac.zip
# The two archives are the sources of ngtcp2 and OpenSSL, as their projects
# publish them. sources.txt has their checksums. With SIGN_IDENTITY, the library
# is signed with that identity. With WINDOWS_DLL, the library that
# release-windows.ps1 made goes in too, for one download for both systems.
# This script does not notarize.
set -eu
MACOS=11.0

source=$(cd "$(dirname "$0")" && pwd)
check() {
  [ "$(shasum -a 256 <"$1" | cut -d' ' -f1)" = "$(grep " $2-" "$source/sources.txt" | cut -d' ' -f1)" ] ||
    { echo "$1 is not the expected archive" >&2; exit 1; }
}
check "$1" ngtcp2
check "$2" openssl

ngtcp2=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
openssl=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
jobs=$(sysctl -n hw.ncpu)

# ngtcp2's configure asks for pkg-config and never needs it here.
printf '#!/bin/sh\ncase "$1" in --version) echo 0.29 ;; --atleast-pkgconfig-version) exit 0 ;; *) exit 1 ;; esac\n' >"$work/pkg-config"
chmod +x "$work/pkg-config"

# Static libraries for one processor type, into $work/$1/chomu. It leaves out
# what the SDK never uses, and keeps the assembly code.
build() (
  set -eu
  # OpenSSL keeps its compiler flags in the library, so none come from this Mac.
  unset CC CFLAGS CPPFLAGS LDFLAGS
  flags="-mmacosx-version-min=$MACOS"
  mkdir -p "$work/$1/openssl" "$work/$1/ngtcp2"
  tar -xzf "$3" -C "$work/$1/openssl" --strip-components 1
  tar -xJf "$2" -C "$work/$1/ngtcp2" --strip-components 1
  cd "$work/$1/openssl"
  # shellcheck disable=SC2086
  ./Configure "darwin64-$1-cc" no-shared no-tests no-docs no-apps no-module no-legacy no-comp no-dtls no-ui-console \
    no-autoload-config --prefix=/chomu --openssldir=/chomu/ssl $flags
  make -j "$jobs" build_libs
  make install_dev DESTDIR="$work/$1"
  cd "$work/$1/ngtcp2"
  ./configure --host="$(echo "$1" | sed s/arm64/aarch64/)-apple-darwin" --prefix=/chomu --enable-lib-only --disable-shared \
    --with-openssl PKG_CONFIG="$work/pkg-config" CFLAGS="-O2 -arch $1 $flags" \
    OPENSSL_CFLAGS="-I$work/$1/chomu/include" OPENSSL_LIBS="-L$work/$1/chomu/lib -lssl -lcrypto"
  make -j "$jobs" install DESTDIR="$work/$1"
)
for arch in arm64 x86_64; do
  build $arch "$ngtcp2" "$openssl" >"$work/$arch.log" 2>&1 &
done
wait
for arch in arm64 x86_64; do
  [ -f "$work/$arch/chomu/lib/libngtcp2_crypto_ossl.a" ] || { tail -n 40 "$work/$arch.log" >&2; exit 1; }
done

# One set of headers serves both only if they are the same.
diff -r "$work/arm64/chomu/include" "$work/x86_64/chomu/include" >&2
mkdir -p "$work/both/lib"
cp -R "$work/arm64/chomu/include" "$work/both/include"
for library in libngtcp2_crypto_ossl.a libngtcp2.a libssl.a libcrypto.a; do
  lipo -create "$work/arm64/chomu/lib/$library" "$work/x86_64/chomu/lib/$library" -output "$work/both/lib/$library"
done

addon="$work/zip/addons/chomu"
NGTCP2="$work/both" OPENSSL="$work/both" ARCHS="arm64 x86_64" MACOS=$MACOS "$source/build.sh" "$addon"
if [ -n "${SIGN_IDENTITY:-}" ]; then
  codesign --sign "$SIGN_IDENTITY" --timestamp --options runtime "$addon/libchomu_godot.macos.dylib"
fi
if [ -n "${WINDOWS_DLL:-}" ]; then
  cp "$WINDOWS_DLL" "$addon/libchomu_godot.windows.x86_64.dll"
fi
mkdir "$addon/licenses"
cp "$source/README-download.md" "$addon/README.md"
cp "$source/../LICENSE" "$source/../NOTICE" "$addon/licenses/"
cp "$work/arm64/openssl/LICENSE.txt" "$addon/licenses/OpenSSL.txt"
cp "$work/arm64/ngtcp2/COPYING" "$addon/licenses/ngtcp2.txt"
rm -f "$3"
(cd "$work/zip" && zip -q -r -X - addons) >"$3"
