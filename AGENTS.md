This is a Blood package (`package.blood` + `.blood` files).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test` after edits (both auto-sync disk).

## Layout and boundaries

- `main.blood` provides the host services and calls `app.run()`.
- `src/app.blood` is the UI state machine and scene drawing. Platform, ASR, filesystem, config and model access go through the `Backend` layer: production uses `Backend.Live`, tests inject a fake.
- `src/model.blood` and `src/theme.blood` are pure helpers: layout/morph geometry, caption and menu helpers, language and model selection, theme palettes and slug parsing. Keep side effects out of them.
- `src/config.blood` loads and saves `language`, `theme` and `model` in `config.toml` under `$XDG_CONFIG_HOME/tinyasr-blood` or `~/.config/tinyasr-blood`. Writes are atomic, save merges with existing fields, and filesystem failures are ignored so the UI stays usable.
- `src/sys.blood` declares the FFI service and snapshot bindings. `src/audio_shim.h` is the C ABI; `src/audio_shim.c` owns model seeding/downloads, tinyasr and tinylid sessions, PulseAudio capture, catalog/download threads, level analysis and the `wtype` output worker. Shared C state is mutex-protected; cancellation and worker flags are atomic. Keep exported symbols prefixed `tasr_`.
- `vendor/tinyasr` is the vendored engine and C headers. `vendor/lib/libtinyasr.a` is the prebuilt static library linked via `-Lvendor/lib` in `package.blood`. Rebuild it with `scripts/build_tinyasr.sh`.
- `tests/` covers config, pure model/theme helpers, focus probes and the app state machine.

## Invariants to preserve

- Models live only in the config `models/` directory. Missing defaults are downloaded and gzipped packs are loaded from there. Menu catalog entries are ASR `.tzf.gz` files; downloads stream to a temporary part file and rename into place atomically. Switching to a model that lacks the current language falls back to a supported language, preferring `en`.
- `AUTO` detects one model language per utterance with tinylid after enough speech, creates a fresh tinyasr session, replays the buffered audio and starts a new detection after a pause. Word-level code-switching in one continuous phrase is not supported.
- The caption shows only unconfirmed partial text. On a commit event the partial is cleared immediately and only new committed chunks are forwarded; full-session replacement events are not replayed.
- Global output runs `wtype -- <text>` per committed chunk on a dedicated worker. Leading spaces are trimmed and a trailing separating space is added because Chromium on COSMIC drops leading spaces across fresh `wtype` invocations. Partial text is never sent. Output is gated while the overlay has keyboard focus and while paused; pausing or switching language/model drops the queue and terminates any in-flight child.
- Hidden controls have zero opacity and are not hit-testable. Tests must hover the panel before clicking them; animation tests need a `.Full` scene and explicit ticks. Hover reveal uses `motion.MORPH`.

## Build, package and release

- `blood build -o tinyasr-blood` produces `./tinyasr-blood`. The C shim links tinyasr, PulseAudio, zlib, libcurl and json-c through `package.blood` FFI config. `PKGBUILD` is the source of truth for the full Arch runtime, build and optional dependency list.
- `PKGBUILD` builds two variants from the same file: `tinyasr-blood` targets x86-64-v3 with `BLOOD_CPU=x86-64-v3`, and `TINYASR_BLOOD_VARIANT=no-avx2 makepkg` builds `tinyasr-blood-no-avx2` with `BLOOD_CPU=generic` for baseline x86-64 CPUs. Both install the same binary and desktop files and conflict.
- `PKGBUILD` builds the current checkout with `blood` from `PATH`. The tracked `src/` directory collides with makepkg's default `$srcdir`, so never run `makepkg -c` at the repository root unless `BUILDDIR` points elsewhere. `pkgver` comes from the nearest `v*` tag (or `package.blood` without git history); `pkgrel` is 1 at a tag and increases for `PKGBUILD` commits after it. See the `PKGBUILD` header for overrides.
- `wgpu-native` is AUR-only. `PKGBUILD` downloads the pinned official prebuilt v29 release archive, stages a private Clang wrapper under `$srcdir/.wgpu-native/toolchain`, and statically links `libwgpu_native.a` via `BLOOD_CC` and `-Wl,--allow-multiple-definition` (both `libtinyasr.a` and `libwgpu_native.a` define `rust_eh_personality`). The package has no wgpu-native runtime dependency. The release workflow installs the pinned Blood compiler with the official installer. Keep the compiler version in the workflow and the wgpu-native version and checksums in `PKGBUILD`, not in docs.
- Releases: bump `package.blood` to the tag version, commit, create an annotated tag `vX.Y.Z`, and push the branch and tag. `.github/workflows/arch-package.yml` builds both packages for `v*` tags and manual `workflow_dispatch`, updates the release notes with `scripts/generate-changelog.sh` using commits since the previous `v*` tag, and uploads both `.pkg.tar.zst` assets. When editing an existing release body, preserve the text before the `<!-- release-notes -->` marker.

Do not use em dashes anywhere in code, comments, strings, docs or output.
