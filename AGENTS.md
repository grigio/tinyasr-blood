This is a Blood package (`package.blood` + `.blood` files).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test` after edits (both auto-sync disk).

## Project

tinyasr-blood is a compact Wayland speech-to-text overlay ported from dkaraush/tinyasr.

- `src/app.blood`: UI state machine, minimal drawing, language and theme cycling, model menu/download flows and global output gating. Talks to `Backend`; tests provide a fake layer, production uses `Backend.Live`.
- `src/config.blood`: loads and saves `language`, `theme` and `model` in `config.toml` under `$XDG_CONFIG_HOME/tinyasr-blood` or `~/.config/tinyasr-blood`, with atomic writes.
- `src/model.blood`, `src/theme.blood`: pure compact/expanded morph geometry, control opacity, layout/transcript/language/model menu helpers and theme palettes plus slug parsing.
- `src/sys.blood`, `src/audio_shim.c`, `src/audio_shim.h`: Blood FFI bindings and native C bridge (gzip model loading and downloads into the config models directory, tinyasr plus tinylid for AUTO, PulseAudio capture, spectrum bars, `wtype` output queue, Hugging Face model catalog and background model downloads via libcurl and json-c).
- `vendor/tinyasr`, `vendor/lib/libtinyasr.a`: vendored engine and prebuilt C API static library. Rebuild with `scripts/build_tinyasr.sh`.
- Models are stored only under `$XDG_CONFIG_HOME/tinyasr-blood/models` or `~/.config/tinyasr-blood/models`; default models (`en-es-it-pt.tzf.gz`, `silero_vad.onnx.gz`, `tinylid.bin.gz`) are downloaded from Hugging Face on first start and menu downloads go there too.
- `tests/`: config, model/theme tests, focus probe, and app tests using a fake `Backend`.
- `package.blood`: depends on `ui` and `motion`; hover reveal uses `motion.MORPH`. Hidden controls have zero opacity and no hit target, so tests must hover the panel before clicking them; animation tests need a `.Full` scene and explicit ticks.

## Build and use

Run `blood build`, then `./tinyasr_blood`. Native dependencies include `libpulse`, `zlib`, `libcurl` and `json-c`.

The overlay is a fixed 224 x 64 translucent layer surface whose 48 pt stage centers a 78 x 34 compact glass pill at rest with at most five animated voice bars and no visible buttons, above a 16 pt caption strip. Hovering the pill springs the panel open to 216 x 44 and fades in edge-anchored controls ordered left to right: a pause button (`||` icon, `▶` when paused), the centered voice stage, one low-key language button that cycles `EN`/`ES`/`IT`/`PT`/`AUTO` on click and an `x` close button that stops the backend and quits. Leaving the panel collapses it back to the compact pill, and hidden controls have zero opacity and are not hit-testable. Single-clicking the language button cycles languages; right-clicking cycles the accent theme; double-clicking toggles a model menu inserted above the stage and grows the surface to 224 x 244. The menu lists catalog models from `https://huggingface.co/TelegramMessenger/TinyASR/tree/main/models`, shows installed/active/download state, downloads missing packs into `$XDG_CONFIG_HOME/tinyasr-blood/models` or `~/.config/tinyasr-blood/models`, supports cancel/retry and scroll, closes with its `x` button, and has a theme button. Selecting an installed model restarts the session with it, saves it in `config.toml`, and switches to a supported language when the current one is not in the model. The pause button suspends recognition, clears unconfirmed speech and gates global typing until resumed. Language, theme and model are loaded from and saved to `config.toml`; switching language or model restarts the session and clears the unconfirmed caption. In `AUTO`, tinylid picks one model language per utterance after enough speech and tinyasr restarts at pauses; word-level code-switching within one continuous phrase is not supported. Errors and a missing `wtype` appear in the caption line.

The caption shows only unconfirmed partial speech. Once speech is confirmed it is cleared from the overlay immediately and forwarded to global caret typing.

Global caret typing runs `wtype` from `PATH` for committed chunks only, never partials. Each chunk is sent with a trailing separating space (leading spaces trimmed) so Chromium on COSMIC preserves word spaces across invocations. It pauses and drops queued/in-flight output whenever the overlay surface holds keyboard focus.

Do not use em dashes anywhere in code, comments, strings, docs or output.
