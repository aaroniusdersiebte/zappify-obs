# Zappify Sources for OBS

OBS Studio plugin (Windows x64, OBS 31+; tested with 33.0.1) that shows every [Zappify](https://aaronius.com) module as its own source.

Zappify renders each module off-screen on the GPU and hands the picture to this plugin as a shared D3D11 texture. No window capture, no browser source, transparent, full frame rate. Both programs have to run on the same PC and the same graphics card.

Zappify installs the plugin for you (tab **OBS Sources**). By hand: copy `zappify-sources` to `C:\ProgramData\obs-studio\plugins\`.

It also adds the filter **Keep color (Zappify)**: only pixels close to the chosen color stay visible (used by the Zappify HUD copy, e.g. for hearts).

## How it works

- Zappify is the server of the named pipe `\\.\pipe\zappify-obs-sources`, one JSON object per line.
- Zappify → plugin: `frame` (layer, seq, shared texture handle), `crop`, `clear`, `catalog`, `outline`, `busy` (another OBS is already served)
- plugin → Zappify: `hello`, `layers` (which sources are showing), `release`, `resync`, `size`, `open`, `error`
- The plugin opens the handle, copies the texture and releases it. If Zappify disappears, all sources turn transparent.

## Build

- Local: `build.cmd` (Visual Studio 2022, OBS headers and import libs in `.deps`; adjust `MSVC`/`SDKVER` if needed) → `dist\zappify-sources`
- CMake: `cmake --preset windows-x64 && cmake --build --preset windows-x64` (downloads the dependencies, based on [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate))

## License

GPL-2.0-or-later, see [LICENSE](LICENSE). Zappify itself is a separate program and not covered by this license.
