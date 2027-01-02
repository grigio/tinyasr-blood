# tinyasr-blood

A minimal real-time speech-to-text overlay for Wayland, ported from
[dkaraush/tinyasr](https://github.com/dkaraush/tinyasr) to Blood.

![tinyasr-blood overlay](tinyasr-blood.gif)

The overlay sits near the bottom of the screen as a compact voice pill with
live audio bars and a caption for unconfirmed speech. Hovering the pill reveals
pause, language and close controls plus a model menu. Confirmed speech is
typed at the active caret of the focused application through `wtype`.

## Features

- Live speech-to-text with downloadable TinyASR language packs and `AUTO`
  spoken-language detection.
- Caption line that shows unconfirmed speech only; confirmed text is sent
  directly to the focused application.
- Hover controls for pausing, cycling languages, cycling accent themes and
  managing models.
- Draggable floating overlay on Wayland layer-shell; the saved position is
  restored on the next start.
- Global typing that pauses whenever the overlay itself has keyboard focus.
- Settings saved in `config.toml`.

## Requirements

- Linux x86_64 with Wayland, layer-shell support and a working Vulkan driver.
  Developed on COSMIC.
- A PulseAudio-compatible sound server (`pipewire-pulse` or `pulseaudio`) for
  microphone capture.
- `wtype` on `PATH` for global caret typing. It is a runtime dependency of the
  Arch packages; install it separately for manual builds. Without it, the
  overlay still shows live captions and reports the issue in the caption line.
  The compositor must support the virtual-keyboard protocol used by `wtype`.

### Build dependencies

- Blood compiler and Clang/LLD. On Arch, `blood` is not in the official
  repositories; install it with the official installer or the AUR `blood-lang`
  package.
- Development libraries for PulseAudio, libcurl, zlib, json-c, Wayland, XCB,
  xkbcommon, FreeType, HarfBuzz and fontconfig.
- For a plain `blood build`, `wgpu-native` v29 headers and library
  (`webgpu/webgpu.h`, `webgpu/wgpu.h` and `libwgpu_native.so` or `.a`) in
  `/usr/include`/`/usr/lib` or `/usr/local/include`/`/usr/local/lib`. The
  Arch package and `PKGBUILD` instead download the official v29 release
  archive and statically link `libwgpu_native.a` into the binary.
- Rust and Cargo only when rebuilding the vendored tinyasr library.

## Desktop support

The overlay needs the Wayland `zwlr_layer_shell_v1` (layer-shell) protocol.

| Desktop or compositor | Layer-shell | Notes |
|---|---|---|
| COSMIC | Yes | Developed and tested on COSMIC |
| KDE Plasma (Wayland) | Yes | KWin implements layer-shell |
| Sway, Hyprland, river, Wayfire, labwc, niri | Yes | Other compositors work if they implement layer-shell |
| GNOME (Wayland) | No | Mutter does not implement layer-shell |
| Xfce, Cinnamon, MATE and other X11 sessions | No | The overlay is Wayland-only |

Layer-shell controls whether the overlay can appear. Global typing also needs
`wtype` and compositor support for the virtual-keyboard protocol; if `wtype`
cannot inject text, the error appears in the caption line.

## Install on Arch Linux

Tagged releases include two Arch packages built by GitHub Actions. Both install
the same `/usr/bin/tinyasr-blood` binary, desktop launcher and icon, so install
only one:

- `tinyasr-blood-<version>-<pkgrel>-x86_64.pkg.tar.zst`: x86-64-v3 build with
  AVX2 for modern x86-64 CPUs.
- `tinyasr-blood-no-avx2-<version>-<pkgrel>-x86_64.pkg.tar.zst`: baseline
  x86-64 build without AVX2 for older CPUs.

```sh
sudo pacman -U tinyasr-blood-[0-9]*.pkg.tar.zst
# or
sudo pacman -U tinyasr-blood-no-avx2-*.pkg.tar.zst
```

The packages declare these runtime dependencies: `curl`, `fontconfig`,
`freetype2`, `glibc`, `harfbuzz`, `json-c`, `libgcc`, `libpulse`, `libxcb`,
`libxkbcommon`, `vulkan-icd-loader`, a `vulkan-driver` provider, `wayland`,
`wtype` and `zlib`. wgpu-native v29 is statically linked into the binary from
the official upstream release archive, so no wgpu-native package is required at
build or run time. Optional dependencies are a PulseAudio-compatible server
(`pipewire-pulse` or `pulseaudio`). The packages also install a desktop launcher
(`tinyasr-blood.desktop`) and a scalable icon, so the overlay can be started
from the application menu as **TinyASR Blood**.

To build the current checkout locally, install the build dependencies above
and the dependencies listed in `PKGBUILD`, then run (the PKGBUILD downloads the
pinned wgpu-native v29 release archive and links it statically):

```sh
makepkg -f
sudo pacman -U tinyasr-blood-[0-9]*.pkg.tar.zst
```

For the baseline x86-64 variant:

```sh
TINYASR_BLOOD_VARIANT=no-avx2 makepkg -f
sudo pacman -U tinyasr-blood-no-avx2-*.pkg.tar.zst
```

## Build from source

```sh
blood build -o tinyasr-blood
./tinyasr-blood
```

Blood defaults to x86-64-v3 (AVX2). For a baseline x86-64 binary on older CPUs,
which would otherwise raise `Illegal instruction`, run:

```sh
BLOOD_CPU=generic blood build -o tinyasr-blood
```

After installing the package, run `tinyasr-blood` or launch **TinyASR Blood**
from the application menu.

## Usage

On first start the overlay downloads the default models into the config
directory, loads them and starts listening from the default microphone source.
The overlay appears near the bottom center of the display. Drag anywhere on the
pill or model panel background with the pointer to move the overlay; the
position is clamped to the display and saved on release. Stop it with the close
button, `Ctrl+C` or `SIGTERM`.

At rest only the compact voice pill is visible. Hover it to reveal the
controls; move the pointer away to collapse it again.

| Control | Action |
|---|---|
| Pause `||` | Suspends listening, clears unconfirmed speech and pauses global typing. Shows `▶` while paused; click again to resume. |
| Language `EN` `ES` `IT` `PT` `AUTO` | Click to cycle languages and restart the session. Right-click cycles the accent theme. Double-click opens or closes the model menu. |
| Close `x` | Stops the session and exits. |
| Model menu | Lists catalog models with installed, active and download state. Download, cancel or retry packs, select installed models, and cycle the theme. |

Switching language or model restarts the session and clears the unconfirmed
caption. Selecting a model that does not support the current language switches
to a supported language automatically. Errors and a missing `wtype` appear in
the caption line.

## Models and configuration

Models are stored in `$XDG_CONFIG_HOME/tinyasr-blood/models`, or
`~/.config/tinyasr-blood/models` when `XDG_CONFIG_HOME` is unset. Model
downloads require network access to Hugging Face.

Settings live in `$XDG_CONFIG_HOME/tinyasr-blood/config.toml` (or
`~/.config/tinyasr-blood/config.toml`). All keys are optional:

```toml
language = "en"            # en, es, it, pt, auto, or a model language
theme = "crimson"          # crimson, synthwave, acid, ice, amber
model = "en-es-it-pt.tzf.gz"
x = 812.0                  # saved overlay left edge in logical points
y = 620.0                  # saved overlay top edge in logical points
```

Invalid or missing values fall back to defaults. `x` and `y` are written after
dragging the overlay and are clamped to the display; remove them to return to
the default bottom-center placement. The overlay only reads and writes
`config.toml`.

## Notes

- `AUTO` detects one language per utterance with tinylid and starts a new
  recognition session in that language at pauses. Word-level code-switching
  inside one continuous phrase is not supported.
- Confirmed speech is typed in chunks with `wtype`. Typing is disabled while
  the overlay surface has keyboard focus, and pausing drops queued or in-flight
  output. Check that `wtype` is on `PATH` and that the target application is
  focused if text does not appear.
- The model catalog and downloads depend on Hugging Face availability; the
  model menu reports failures and offers retry.

## License

tinyasr-blood is released under the [MIT License](LICENSE). The vendored
tinyasr engine in `vendor/tinyasr/` remains under its own Apache License 2.0
(see `vendor/tinyasr/LICENSE`). The Arch packages statically link wgpu-native
(MIT and Apache License 2.0); their license files are installed under
`/usr/share/licenses/tinyasr-blood/` or
`/usr/share/licenses/tinyasr-blood-no-avx2/`.

## Credits

- Upstream engine and models: [dkaraush/tinyasr](https://github.com/dkaraush/tinyasr).
- Model catalog hosting: [TelegramMessenger/TinyASR](https://huggingface.co/TelegramMessenger/TinyASR).
- Voice activity detection: Silero VAD.
- Text injection helper: [wtype](https://github.com/atx/wtype).
