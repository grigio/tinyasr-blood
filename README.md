# tinyasr-blood

A minimal real-time speech-to-text desktop overlay, ported from
[dkaraush/tinyasr](https://github.com/dkaraush/tinyasr) to Blood.

The overlay is a small translucent Wayland layer-shell panel that rests as a
compact pill with five voice bars and a transient caption for unconfirmed
speech. Hovering the pill expands it with a spring animation and fades in a
pause button, a single language button and an `x` close button; leaving the
panel hides the controls and collapses it back to the compact pill. Once speech
is confirmed it is cleared from the overlay and typed at the active caret of
the focused application. Double-clicking the language button opens a model
manager above the stage for downloading and selecting TinyASR language packs.

## Features

- Live speech-to-text from the default `en`, `es`, `it` and `pt` model,
  downloaded on first start, plus downloadable TinyASR packs for many other
  languages.
- Automatic language selection for mixed-language speech: `AUTO` detects the
  spoken language per utterance with tinylid and restarts recognition in the
  detected language at pauses.
- Fixed 224 x 64 overlay surface sized for a bottom-screen layer panel, with a
  78 x 34 compact glass pill centered in its 48 pt stage by default.
- Hover-only controls: moving the pointer over the compact pill springs the
  panel open to 216 x 44, clips in edge-anchored button slots and fades in the
  pause, language and close buttons. When collapsed those controls have zero
  opacity and are not clickable.
- Translucent dark gradient pill with a glass rim and sheen, plus a five-bar
  voice stage centered in the pill, with soft tracks, gradient fills, smooth
  attack/release motion and falling peak caps (capped at five).
- Five accent color themes: Crimson, Synthwave, Acid, Ice and Amber. Right-click
  the language button (or use the theme button in the model menu) to cycle and
  persist the theme.
- Pause button (`||`) that suspends recognition, clears unconfirmed speech and
  gates global typing until clicked again (`▶` resumes listening).
- Single language button that cycles through `EN`, `ES`, `IT`, `PT`, `AUTO`
  on click, with the selection saved in `~/.config/tinyasr-blood/config.toml`
  and loaded on startup.
- Double-click model menu: lists models from
  `https://huggingface.co/TelegramMessenger/TinyASR/tree/main/models`, shows
  installed and active state, downloads missing packs with progress, supports
  cancel/retry and scrolls long lists. The menu grows the layer surface
  upward to 224 x 244 while open and restores 224 x 64 when closed.
- `x` close button (and the menu close button) that stops the audio session and
  exits cleanly.
- Centered 16 pt caption strip below the stage that shows only unconfirmed
  partial words and clears as soon as they are confirmed.
- Global caret typing for confirmed speech through `wtype`, independent of the
  overlay's own focus state.

## Requirements

- Linux x86_64 with Wayland (layer-shell and virtual-keyboard support through
  the compositor; developed on COSMIC) and a working Vulkan driver.
- Blood compiler 0.0.26 (`blood`, not in the official Arch repositories;
  install it with the official installer or the AUR `blood-lang` package) and
  Clang 19+ (`clang`, `lld`) for the native shim and Blood UI.
- Development headers and libraries for `libpulse` and `libpulse-simple`,
  `zlib`, `libcurl`, `json-c`, `wayland`, `libxkbcommon`, `libxcb`,
  `freetype2`, `harfbuzz`, `fontconfig`, and `pthread`.
- `wgpu-native` v29 (`libwgpu_native.so` and the `webgpu` headers; AUR package
  `wgpu-native`) for the Blood UI GPU renderer.
- `wtype` at runtime for global caret typing. The overlay still works for
  on-screen partial captions when `wtype` is unavailable, showing an alert in
  the caption when there is no active partial text.
- A PulseAudio-compatible sound server (PipeWire with `pipewire-pulse`, or
  PulseAudio) for microphone capture.
- Rust and Cargo only if rebuilding the vendored tinyasr static library.

## Models

Model files live only in `~/.config/tinyasr-blood/models/` (or
`$XDG_CONFIG_HOME/tinyasr-blood/models/` when `XDG_CONFIG_HOME` is set). No
models are shipped in the repository. On first start the app downloads any
missing default files from Hugging Face into that directory; additional models
downloaded from the menu are stored there too:

| File | Purpose |
|---|---|
| `en-es-it-pt.tzf.gz` | Default multilingual tinyasr acoustic model (31 MB compressed) |
| `silero_vad.onnx.gz` | Silero voice activity detection model (1.9 MB compressed) |
| `tinylid.bin.gz` | Spoken language identification model for `AUTO` mode (3.9 MB compressed) |

Selecting a model whose language list does not contain the current language
automatically switches to a supported language (`en` when present, otherwise
the first listed language) and saves it; `AUTO` continues to work across model
changes.

## Configuration

Settings are stored in `~/.config/tinyasr-blood/config.toml` (or
`$XDG_CONFIG_HOME/tinyasr-blood/config.toml` when set). All keys are optional:

```toml
language = "en"            # en, es, it, pt, auto, or a model language
theme = "crimson"          # crimson, synthwave, acid, ice, amber
model = "en-es-it-pt.tzf.gz"
```

The overlay reads and writes only `config.toml` for configuration. Invalid
values fall back to the defaults.

## Build

```sh
# Rebuild the vendored tinyasr C API static library (optional, already vendored)
scripts/build_tinyasr.sh

# Check, test and build the Blood package
blood check
blood test
blood build
```

`blood build` produces `./tinyasr_blood`. The native shim `src/audio_shim.c`
is compiled and linked by the package's `ffi` configuration against `tinyasr`,
PulseAudio, `zlib`, `libcurl` and `json-c`.

## Arch Linux package

The repository root contains a `PKGBUILD` that builds the current checkout
into an Arch Linux package (`tinyasr-blood-<pkgver>-<pkgrel>-x86_64.pkg.tar.zst`).

Runtime dependencies declared by the package:

- `curl`, `fontconfig`, `freetype2`, `glibc`, `harfbuzz`, `json-c`, `libgcc`,
  `libpulse`, `libxcb`, `libxkbcommon`, `wayland`, `wgpu-native>=29` (AUR),
  `zlib`, `vulkan-icd-loader` and a `vulkan-driver` provider.
- Optional: `wtype` for global caret typing, and `pipewire-pulse` or
  `pulseaudio` for microphone capture.

Build dependencies: `clang`, `lld`, and the Blood compiler 0.0.26 on `PATH`.
Install `wgpu-native` from the AUR (or otherwise provide
`libwgpu_native.so` and `/usr/include/webgpu`), then build and install locally
from the repository root:

```sh
makepkg -f
sudo pacman -U tinyasr-blood-*.pkg.tar.zst
```

Do not pass `-c` to `makepkg` at the repository root, because its default
`$srcdir` (`./src`) is the tracked Blood source directory. For a clean build
directory use `BUILDDIR=/tmp/makepkg-tinyasr makepkg -f -c`. The package
version is taken from the nearest `v*` tag (or `package.blood` without git
history); `pkgrel` is 1 at a tag and increases for packaging commits after it.
Both can be overridden with `TINYASR_BLOOD_VERSION` and
`TINYASR_BLOOD_PKGREL`.

GitHub Actions builds this package on every `v*` tag push and attaches it to
the tag's GitHub release. The workflow (`.github/workflows/arch-package.yml`)
also updates the release description with the commits since the previous
`v*` tag; existing tags can be rebuilt with `workflow_dispatch`.

## Run

```sh
./tinyasr_blood
```

The overlay appears near the bottom center of the display. On first launch it
loads the models, then starts listening once microphone capture is active. Stop
it with the `x` close button, `Ctrl+C`, or `SIGTERM`.

### Controls

At rest only the compact voice pill is visible. Hover the pill to animate the
panel open and reveal the buttons; move the pointer away to collapse it again.

| Control | Action |
|---|---|
| Pause button `||` | Suspends listening, clears unconfirmed speech and pauses global typing. Shows `▶` while paused; click again to resume listening from a fresh utterance. |
| Language button `EN` `ES` `IT` `PT` `AUTO` | Click to cycle to the next language option. Restarts the session, clears any unconfirmed caption and saves the selection in `config.toml`. Right-click cycles the accent theme and saves it. Double-click opens or closes the model menu. `AUTO` detects the spoken language per utterance. |
| Close button `x` | Stops the backend audio session and closes the overlay cleanly. |
| Voice bars | Show microphone activity and idle animation. Displayed as at most five bars with smooth decay and peak caps. |
| Caption line | Shows unconfirmed partial speech. Cleared immediately once the words are confirmed and sent to global typing. |
| Model menu header | Shows the current theme button (click to cycle and persist) and a close button. The status line reports catalog loading, errors with retry, download progress with cancel, and installed state. |
| Model rows | Active model is marked `ACTIVE`; other installed models show `READY` and click to select and restart the session. Missing models show their size and click to download. Completed downloads become selectable immediately. Long lists scroll with the mouse wheel or trackpad. |

Recognizer and microphone errors, and a missing `wtype`, appear in the caption
line. Switching language or model restarts the session and clears the error.
On startup the saved language, theme and active model are loaded from
`config.toml`, falling back to English, Crimson and the default model when
missing or invalid.

## Caption behavior

- While speech is in progress the overlay shows the trailing unconfirmed partial
  words, centered above the bars.
- When the recognizer confirms a chunk, that text is removed from the overlay
  immediately and forwarded to global caret typing. Confirmed text is never
  kept in the overlay.
- Partial captions longer than the display limit are trimmed to their tail on a
  word boundary.

## Global caret typing

Confirmed speech chunks are sent to a dedicated native output worker. For each
chunk the worker runs `wtype -- <text>` in order. Leading spaces are trimmed and
the chunk carries a trailing separating space, because Chromium on COSMIC can
drop a leading space from a fresh `wtype` invocation while trailing spaces are
preserved. Partial captions are never sent. This types at the active caret of
the application that currently holds compositor keyboard focus while the
overlay is unfocused.

Safety rules:

- Output is paused whenever the overlay surface itself holds compositor
  keyboard focus.
- Entering the paused state drops the pending queue and terminates any in-flight
  `wtype` child, so confirmed speech is never typed into the overlay and stale
  queued chunks are never replayed after focus returns to another application.
- Switching language, switching model or pausing resets the queue and in-flight
  child and re-applies the output gate.

If global typing does not appear in the target application, check that `wtype`
is installed and on `PATH`, that the target application is focused, and that the
compositor supports the virtual keyboard protocol used by `wtype`.

## Architecture

| Path | Role |
|---|---|
| `main.blood` | Entry point and host service wiring (`std.sys.Host`, `ui.WindowHost`, `ui.WaylandHost`, `TasrSys`). |
| `src/app.blood` | Blood UI state machine, `Backend` service boundary, translucent glass scene drawing, animated voice bars, pause control, language cycling, theme cycling, model menu and download state, close handling and global output gating. |
| `src/config.blood` | Loads and saves `config.toml` (`language`, `theme`, `model`) under `$XDG_CONFIG_HOME/tinyasr-blood` or `~/.config/tinyasr-blood`, with atomic writes. |
| `src/model.blood` | Pure layout constants, compact/expanded morph geometry, control opacity helpers, model menu geometry and catalog/download state constants, caption and transcript helpers, language cycling, status labels, bar heights and animations. |
| `src/theme.blood` | Color palettes with accent, surface, border and track colors, plus theme slug serialization and parsing. |
| `src/sys.blood` | `TasrSys` extern service bindings, snapshot API and C string conversion helpers. |
| `src/audio_shim.h` | C ABI for the native audio/ASR/output and model manager shim. |
| `src/audio_shim.c` | Native bridge: gzip model loading and downloading into the config models directory, tinyasr session, PulseAudio capture, event parsing, level/bar analysis, `wtype` output queue worker, Hugging Face model catalog and background downloader. |
| `vendor/tinyasr/` | Vendored tinyasr Rust engine and C API header. |
| `vendor/lib/libtinyasr.a` | Prebuilt tinyasr static library linked into the overlay. |
| `scripts/build_tinyasr.sh` | Rebuilds `vendor/lib/libtinyasr.a` from the vendored sources. |
| `scripts/generate-changelog.sh` | Prints release notes with the commits since the previous `v*` tag. |
| `PKGBUILD` | Arch Linux package recipe building the current checkout. |
| `.github/workflows/arch-package.yml` | Builds and publishes the Arch package on every `v*` tag and updates release notes. |
| `tests/` | Blood tests for config, model/theme helpers, focus probes and the app state machine. |
| `package.blood` | Package metadata, UI and motion dependencies, and FFI C source/link configuration. |

### Data flow

1. The UI opens a Wayland overlay layer surface and starts the backend.
2. The native worker downloads any missing default models into the config
   models directory, loads the gzipped models, starts a tinyasr session and
   records 16 kHz mono float32 audio from the default PulseAudio/PipeWire
   source in 640-sample chunks.
3. In `AUTO` mode the worker buffers speech until roughly two seconds are
   available or a short utterance pauses, picks one of the model languages with
   `tinylid_detect`, creates a tinyasr session in that language, replays the
   buffered audio and starts a fresh detection after a longer pause.
4. tinyasr JSON events update committed text, partial text, end-of-utterance and
   audio levels. The UI polls the snapshot on a 33 ms timer.
5. Partial text is shown in the caption and cleared from the overlay when the
   corresponding commit event arrives.
6. Committed chunks are queued for global output when output is enabled,
   available and not paused.
7. The model menu fetches the Hugging Face model tree in a background thread,
   filters ASR `.tzf.gz` packs, and streams downloads to a temporary part file
   before atomically renaming them into the config models directory. Selecting
   a model restarts the backend with that model and saves the choice to
   `config.toml`.

## Tests

```sh
blood check
blood test
```

The test suite covers config TOML load/save, XDG/HOME precedence, model/theme
helpers, compact/expanded morph geometry,
model menu geometry and language fallback, field focus events and the app state
machine through a fake `Backend` layer. App tests cover compact rest geometry,
the hover reveal and collapse animation, click gating on hidden controls, partial
caption display and clearing on confirmation, bar capping, aggregation and
smoothing, compositor focus output gating, language cycling and persistence,
pause and close activation, clear/retry, error captions, timer rearm, quit,
theme cycling and persistence, double-click and right-click controls, model menu
open/close resizing, catalog loading and errors, download progress, cancel,
retry, installation and model selection.

## Notes and limitations

- Linux Wayland only; global output depends on `wtype` and compositor support
  for its virtual keyboard protocol.
- tinyasr v10 recognizes one language per session; selecting a fixed language
  uses it for the whole session, while `AUTO` detects the language with tinylid
  and starts a new session in that language after each pause. Pauses cut the
  audio into utterance-sized turns, so true word-level code-switching inside a
  single continuous phrase is not supported by the engine.
- Clicking the language button restarts the session, clears the unconfirmed
  caption and saves the selection. Switching models does the same and saves the
  active model.
- Only append-style confirmed chunks are forwarded to global output. Full-session
  replacement events are not replayed into external applications.
- `wtype` is spawned per committed chunk with a trailing separating space. Focus
  gating and queue resets prevent stale replay, but a chunk already in flight
  when the overlay gains focus may be terminated mid-word in the target
  application.
- Model downloads require network access to Hugging Face; when the catalog or a
  download fails, the menu shows the error and offers retry.

## License

tinyasr-blood is released under the [MIT License](LICENSE). The vendored
tinyasr engine in `vendor/tinyasr/` remains under its own Apache License 2.0
(see `vendor/tinyasr/LICENSE`).

## Credits

- Upstream engine and models: [dkaraush/tinyasr](https://github.com/dkaraush/tinyasr).
- Model catalog hosting: [TelegramMessenger/TinyASR](https://huggingface.co/TelegramMessenger/TinyASR).
- Voice activity detection: Silero VAD.
- Text injection helper: [wtype](https://github.com/atx/wtype).
