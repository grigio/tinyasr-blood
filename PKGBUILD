# Maintainer: grigio <https://github.com/grigio>
#
# Arch Linux packages for tinyasr-blood. Two variants are built from the same
# PKGBUILD and install the same /usr/bin/tinyasr-blood, desktop launcher and
# icon, so they conflict and only one can be installed at a time:
#   tinyasr-blood          x86-64-v3 build with AVX2 (default)
#   tinyasr-blood-no-avx2  baseline x86-64 build without AVX2
# Both build the current checkout with the Blood compiler and package the
# overlay binary, desktop launcher, icon, README and license files.
# Blood fetches its pinned Blood packages on the first build if they are not
# already in the compiler cache.
#
# The official wgpu-native v29 release archive is downloaded as a source and
# its static library is linked into the binary with a private Clang wrapper.
# No wgpu-native package is needed at build or run time.
#
# Local build from the repository root:
#   makepkg -f
#   TINYASR_BLOOD_VARIANT=no-avx2 makepkg -f
#   sudo pacman -U <package>.pkg.tar.zst
#
# Do not pass -c/--cleanbuild at the repository root: makepkg's default $srcdir
# would be ./src, which is tracked source code in this repository. If a clean
# build directory is needed use:
#   BUILDDIR=/tmp/makepkg-tinyasr makepkg -f -c
#
# pkgver comes from the nearest v* git tag (v0.1.0 -> 0.1.0), or package.blood
# when git history is unavailable. pkgrel is 1 at a release tag and counts
# packaging-only commits reachable after that tag, so local and CI builds agree
# and packaging fixes without a new tag get a higher pkgrel. Both can be
# overridden:
#   TINYASR_BLOOD_VERSION=0.1.0 TINYASR_BLOOD_PKGREL=2 makepkg -f

case "${TINYASR_BLOOD_VARIANT:-x86-64-v3}" in
  x86-64-v3|avx2|"")
    _blood_cpu=x86-64-v3
    _pkg_desc='Minimal real-time speech-to-text overlay for Wayland'
    ;;
  no-avx2|generic)
    _blood_cpu=generic
    _pkg_desc='Minimal real-time speech-to-text overlay for Wayland (baseline x86-64, no AVX2)'
    ;;
  *)
    echo "error: unknown TINYASR_BLOOD_VARIANT: ${TINYASR_BLOOD_VARIANT}" >&2
    exit 1
    ;;
esac

_base_tag=$(git -C "${startdir:-$PWD}" describe --tags --abbrev=0 --match 'v*' 2>/dev/null || true)
pkgver=${TINYASR_BLOOD_VERSION:-}
if [[ -z $pkgver ]]; then
  pkgver=$_base_tag
fi
pkgver=${pkgver#v}
if [[ -z $pkgver ]]; then
  pkgver=$(sed -n 's/^[[:space:]]*version:[[:space:]]*"\([^"]*\)".*/\1/p' \
    "${startdir:-$PWD}/package.blood" 2>/dev/null | head -n1)
fi
pkgver=${pkgver:-0.1.0}

_pkgrel=1
if [[ -n $_base_tag ]]; then
  _pkgrel_commits=$(git -C "${startdir:-$PWD}" rev-list --count \
    "${_base_tag}..HEAD" -- PKGBUILD 2>/dev/null || true)
  _pkgrel=$(( ${_pkgrel_commits:-0} + 1 ))
fi
pkgrel=${TINYASR_BLOOD_PKGREL:-$_pkgrel}
(( pkgrel >= 1 )) || pkgrel=1

if [[ $_blood_cpu == generic ]]; then
  pkgname=tinyasr-blood-no-avx2
  pkgdesc=$_pkg_desc
  provides=('tinyasr-blood')
  conflicts=('tinyasr-blood')
else
  pkgname=tinyasr-blood
  pkgdesc=$_pkg_desc
  conflicts=('tinyasr-blood-no-avx2')
fi
arch=('x86_64')
url='https://github.com/grigio/tinyasr-blood'
license=('MIT' 'Apache-2.0')
options=('!strip' '!debug')

_wgpu_native_version=29.0.1.1

# Runtime libraries linked by the Blood binary and the C audio/ASR shim, plus
# the Vulkan stack used by the statically linked wgpu-native renderer.
depends=(
  'curl'              # libcurl.so.4: Hugging Face catalog and model downloads
  'fontconfig'        # libfontconfig.so.1: UI font lookup
  'freetype2'         # libfreetype.so.6: UI text rendering
  'glibc'             # libc, libm, libpthread, libdl
  'harfbuzz'          # libharfbuzz.so.0: UI text shaping
  'json-c'            # libjson-c.so.5: model catalog parsing
  'libgcc'            # libgcc_s.so.1
  'libpulse'          # libpulse.so.0 + libpulse-simple.so.0: microphone capture
  'libxcb'            # libxcb.so.1 + libxcb-randr.so.0: Blood UI backend
  'libxkbcommon'      # libxkbcommon.so.0: keyboard handling
  'vulkan-driver'     # Vulkan ICD used by wgpu-native (mesa/intel/radeon/nvidia)
  'vulkan-icd-loader' # libvulkan.so.1: Vulkan loader used by wgpu-native
  'wayland'           # libwayland-client.so.0: layer-shell overlay surface
  'wtype'             # global caret typing into the focused application
  'zlib'              # libz.so.1: gzipped TinyASR model files
)
makedepends=(
  'clang'             # Blood uses Clang to compile the C shim and native packages
  'lld'               # linker recommended by Blood
)
checkdepends=(
  'ttf-dejavu'        # font used by the vendored UI text and layout tests
)
optdepends=(
  'pipewire-pulse: PulseAudio-compatible sound server for microphone capture'
  'pulseaudio: PulseAudio sound server for microphone capture'
)

source=(
  "wgpu-linux-x86_64-release.zip::https://github.com/gfx-rs/wgpu-native/releases/download/v${_wgpu_native_version}/wgpu-linux-x86_64-release.zip"
  "wgpu-LICENSE.MIT::https://raw.githubusercontent.com/gfx-rs/wgpu-native/v${_wgpu_native_version}/LICENSE.MIT"
  "wgpu-LICENSE.APACHE::https://raw.githubusercontent.com/gfx-rs/wgpu-native/v${_wgpu_native_version}/LICENSE.APACHE"
)
sha256sums=(
  '95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a'
  'c7fea58d1cfe49634cd92e54fc10a9d871f4b275321a4cd8c09e449122caaeb4'
  'a6cba85bc92e0cff7a450b1d873c0eaa2e9fc96bf472df0247a26bec77bf3ff9'
)
noextract=('wgpu-linux-x86_64-release.zip')

# Stage wgpu-native as a private "toolchain" under $srcdir. Blood allows an
# external package to include headers from a compiler prefix, so the wrapper
# lives in <prefix>/bin and the headers in <prefix>/include. The linker path
# contains only libwgpu_native.a, never the shared library, to force static
# linking. --allow-multiple-definition resolves rust_eh_personality, which is
# emitted by both libtinyasr.a and libwgpu_native.a.
prepare() {
  local stage="$srcdir/.wgpu-native"
  local toolchain="$stage/toolchain"
  rm -rf "$stage"
  mkdir -p "$stage/upstream" "$toolchain/bin" "$toolchain/include" "$toolchain/lib"
  bsdtar -xf "$srcdir/wgpu-linux-x86_64-release.zip" -C "$stage/upstream"
  cp -r "$stage/upstream/include/webgpu" "$toolchain/include/"
  cp "$stage/upstream/lib/libwgpu_native.a" "$toolchain/lib/"
  cat > "$toolchain/bin/wgpu-cc" <<'EOF'
#!/bin/sh
prefix=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
link=1
for arg in "$@"; do
  case "$arg" in
    -c|-E|-S|-fsyntax-only|-M|-MM|-v|--version|-dumpmachine|-dumpversion|-print-*) link=0 ;;
  esac
done
if [ "$link" -eq 1 ]; then
  exec clang -DUI_LINUX_HAS_WGPU=1 -I"$prefix/include" -L"$prefix/lib" -fuse-ld=lld -Wl,--allow-multiple-definition "$@"
fi
exec clang -DUI_LINUX_HAS_WGPU=1 -I"$prefix/include" "$@"
EOF
  chmod 755 "$toolchain/bin/wgpu-cc"
}

build() {
  cd "$startdir"
  if ! command -v blood >/dev/null 2>&1; then
    echo 'error: Blood compiler not found in PATH' >&2
    echo 'Install Blood 0.0.30 from https://github.com/anomalyco/blood (or the AUR blood-lang package).' >&2
    return 1
  fi
  export BLOOD_CC="$srcdir/.wgpu-native/toolchain/bin/wgpu-cc"
  export BLOOD_CPU="$_blood_cpu"
  blood build -o "$startdir/tinyasr-blood"
}

check() {
  cd "$startdir"
  if ! command -v blood >/dev/null 2>&1; then
    echo 'error: Blood compiler not found in PATH' >&2
    return 1
  fi
  export BLOOD_CC="$srcdir/.wgpu-native/toolchain/bin/wgpu-cc"
  export BLOOD_CPU="$_blood_cpu"
  blood check
  blood test
}

package() {
  install -Dm755 "$startdir/tinyasr-blood" "$pkgdir/usr/bin/tinyasr-blood"
  install -Dm644 "$startdir/tinyasr-blood.desktop" \
    "$pkgdir/usr/share/applications/tinyasr-blood.desktop"
  install -Dm644 "$startdir/tinyasr-blood.svg" \
    "$pkgdir/usr/share/icons/hicolor/scalable/apps/tinyasr-blood.svg"
  install -Dm644 "$startdir/README.md" "$pkgdir/usr/share/doc/$pkgname/README.md"
  install -Dm644 "$startdir/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
  install -Dm644 "$startdir/vendor/tinyasr/LICENSE" \
    "$pkgdir/usr/share/licenses/$pkgname/LICENSE.tinyasr"
  install -Dm644 "$srcdir/wgpu-LICENSE.MIT" \
    "$pkgdir/usr/share/licenses/$pkgname/LICENSE.wgpu-native.MIT"
  install -Dm644 "$srcdir/wgpu-LICENSE.APACHE" \
    "$pkgdir/usr/share/licenses/$pkgname/LICENSE.wgpu-native.APACHE"
}
