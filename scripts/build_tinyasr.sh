#!/bin/sh
# Rebuilds the vendored tinyasr inference engine (Rust, no external crates)
# into vendor/lib/libtinyasr.a for the Blood FFI shim.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$root/vendor/lib"
cd "$root/vendor/tinyasr"
cargo build --release --features c-api
cp target/release/libtinyasr.a "$root/vendor/lib/libtinyasr.a"
