# Marvel vs. Capcom 2 for PS Vita

Unofficial PlayStation Vita port of **Marvel vs. Capcom 2: New Age of Heroes** (Capcom, iOS version 1.00.00).

The port runs the original iOS ARMv7 Mach-O binary natively on PS Vita via a Mach-O loader (`kubridge`) and native HLE implementations of libSystem, pthreads, libstdc++, Objective-C, Foundation, CoreFoundation, UIKit, CoreGraphics, QuartzCore, OpenGL ES 1.1 (powered by **[VitaRender](https://github.com/vitarender/Vitarender-public)** `SceGxm` + `vren_ffp` `half4` Cg shaders + native auto-batching), OpenAL, AudioToolbox, and GameKit (bridged to UDP online netplay).

- **Title ID:** `MVSC00001`
- **Version:** `01.40`
- **Status:** Hardware-tested on real PS Vita (60 FPS) and verified on Vita3K against public **VitaRender** (`SceGxm`), with native 544p rendering, true 16:9 widescreen stages, custom button mapping, online versus lobby, and the built-in **`L + R + SELECT`** VitaRender overlay menu.

---

## Legal

This repository contains **no** commercial game data, `.ipa` archives, decrypted executables, or Sony proprietary modules (`libshacccg.suprx`). You must supply your own decrypted copy of **Marvel vs. Capcom 2** (iOS 1.00.00). `re/imports.txt` contains symbol names only.

---

## Key Features & Fixes

- **Locked 60 FPS & Native Stage Kernels:** Upgrades the iOS 20 FPS loop to smooth 60 FPS (`60fps=1`), with native ARM/NEON stage vertex transforms, PS2 GS strip replay, perspective-correct stage textures, guardband clipping, hardware 3D stage fog, and native 4-bit/8-bit texture conversion.
- **Native 544p & True 16:9 Widescreen:** Renders the PS2 scene target at native Vita 544p (`1536×624`, eliminating double scaling) with optional sharp or smooth filtering. In **WIDE** mode, 3D stages and off-screen assists fill the full `960×544` display while fighters and HUD keep exact 4:3 proportions. **ORIGINAL 4:3** mode includes optional MVC2 marble side borders (or a custom `ux0:data/mvc2/border.png`).
- **Graphics Fixes:** Fixes stage texture seams (`GL_CLAMP_TO_EDGE` + half-texel `REGION_CLAMP`), sprite border wrap-around at 544p, full-screen wide fades/hyper-combo backgrounds, and the iridescent aurora effect on Stage 7 (River / Glacier).
- **Full PS Vita Controls & Custom Mapping:** Supports **Classic (TYPE A)**, **iOS (TYPE B)**, and **Custom** button layouts (including Rear Touch Left/Right zones), Right Stick shortcuts (Up = Double Punch, Down = Double Kick), full D-Pad/button navigation in touch-only menus (Shop, Secret Factor, Command List, Rankings, Game Over), and hidden touch glyphs during matches.
- **Secret Factor Unlocked by Default:** All 56 characters, extra colors, stages, and gallery artwork are available from the start (configurable in the Setup Menu or via `nounlock=1` in `conf.ini`).
- **Online Versus (UDP Netplay):** Replaces iOS Bluetooth Versus with an internet lobby supporting **Peer-to-Peer** (UDP hole punching) and **Server Relay**, adaptive input delay based on ping, live ping display, and a self-hostable Python 3 server ([`tools/lobby_server.py`](tools/lobby_server.py)).
- **Built-in VitaRender Menu (`L + R + SELECT`):** Cheats (automatically disabled during online matches), live Performance HUD, frametime graph, JPG screenshots, graphics options, and diagnostic log export.

---

## Requirements (PS Vita)

- PlayStation Vita / PS TV on HENkaku / Ensō (3.60 / 3.65) with **Enable unsafe homebrew** turned on
- **`kubridge.skprx`** (v0.3.1 or later) under `*KERNEL` in `ur0:tai/config.txt`
- **`libshacccg.suprx`** in `ur0:data/` or `ur0:data/external/`
- Your own decrypted **Marvel vs. Capcom 2 `.ipa` (iOS 1.00.00)** (~300 MB free on `ux0:` for first-time unpacking)

### Supported Executable

| File inside `.ipa` | Size | SHA-256 |
|---|---|---|
| `Payload/MarvelCap2Us.app/MarvelCap2Us` | 3,021,776 bytes | `2a2c6512c1279cb9b0edcabce99d1b356cc647b29ccbf58865ad75a3424d5ec5` |

---

## Installation

1. Enable **unsafe homebrew**, ensure `kubridge.skprx` and `libshacccg.suprx` are installed, and reboot.
2. Install `mvc2.vpk` with VitaShell.
3. Copy your decrypted `.ipa` to `ux0:data/mvc2/` (any filename ending in `.ipa`).
4. Launch **Marvel vs. Capcom 2**. On first launch it unpacks into `ux0:data/mvc2/MarvelCap2Us.app` and restarts automatically. You may delete the `.ipa` afterward.

```text
ux0:data/mvc2/
├── MarvelCap2Us.app/   (unpacked automatically from your .ipa)
├── home/               (save data)
├── conf.ini            (options written by the Setup Menu / VitaRender menu)
├── border.png          (optional custom 4:3 side border image)
└── log.txt             (runtime log)
```

---

## Controls

### In Matches (Classic / TYPE A default)

| Button | Action |
|---|---|
| **D-Pad / Left Stick** | Move / Special inputs |
| **Square (`□`)** | Light Punch (`LP`) |
| **Triangle (`△`)** | Heavy Punch (`HP`) |
| **Cross (`×`)** | Light Kick (`LK`) |
| **Circle (`○`)** | Heavy Kick (`HK`) |
| **`L` / `R`** | Assist 1 (`A1`) / Assist 2 (`A2`) |
| **`L + R`** | Variable Combination (Team Hyper Combo) |
| **Right Stick Up / Down** | Double Punch (`LP+HP`) / Double Kick (`LK+HK`) |
| **`START`** | Pause |
| **`L + R + SELECT`** | Open / Close **VitaRender** Overlay Menu |

Hold **`SELECT`** during startup to reopen the Setup Menu (where you can switch between **Classic**, **iOS**, and **Custom** layouts, remap every face/shoulder/rear-touch button, and adjust speed/display options).

### Menus
- **D-Pad / Left Stick:** Move cursor / scroll Command List, Shop, and Rankings
- **Cross (`×`) / `START`:** Confirm / Start
- **Circle (`○`):** Back

---

## In-Game Menu (`L + R + SELECT`) & `conf.ini`

Press **`L + R + SELECT`** at any time to open the built-in **VitaRender** overlay (`L` / `R` switch tabs, `D-Pad` navigate, `×` / `←` / `→` toggle/adjust, `○` or `L + R + SELECT` close):

- **Cheats** *(disabled automatically during online netplay)*:
  - *Player 1:* **Infinite Health**, **Max Hyper Gauge**, **Instant Assist Ready**, **Refill Team Health**.
  - *Opponent (P2 / CPU):* **1-Hit KO**, **Empty Hyper Gauge**, **KO Opponent Team**.
  - *Match & Extras:* **Infinite Match Time**, **Max Secret Factor Points**.
- **Performance:** Live Performance HUD, frametime graph, CPU/GPU/VRAM/RAM telemetry, one-tap JPG screenshots (`ux0:data/vitarender/screenshot/MVSC00001/`).
- **Game Options:** V-Sync, Texture Filter, CPU/GPU Clocks, Boot Splash, plus MVC2 display options (**544p High-Res**, **Sharp Filter**, **4:3 Borders**).
- **Tools:** Export diagnostic logs (`ux0:data/vitarender/logs/MVSC00001_logs.txt`) and manual JPG screenshot capture.

### `ux0:data/mvc2/conf.ini`

```ini
60fps=1
fullspeed=1
gamespeed=ios
screen=wide
borders=marble
highres=1
filter=smooth
controls=classic
setupmenu=1
skiplogo=1
custom_server=
```

- `screen`: `wide` (16:9 stages, 4:3 fighters/HUD), `stretched`, or `original` (4:3 centered)
- `borders`: `marble` (default) or `off`
- `highres`: `1` (native 544p FBO, default) or `0` (448p)
- `filter`: `smooth` (bilinear) or `sharp` (nearest)
- `gamespeed`: `ios`, `normal`, `turbo1`, `turbo2`, or `free`
- `controls`: `classic`, `ios`, or `custom` (`btn_square`, `btn_triangle`, `btn_cross`, `btn_circle`, `btn_l`, `btn_r`, `btn_rearl`, `btn_rearr` accept `+`-separated combinations of `lp`, `hp`, `lk`, `hk`, `a1`, `a2`, `none`)
- `showpad`: `1` to show the iOS on-screen touch buttons in matches (`0` by default)
- `nounlock`: `1` to keep the Secret Factor locked (`0` by default)
- `custom_server`: optional `host[:port]` for a custom lobby server (default UDP port `25668`)

---

## Online Versus Lobby Server

To host your own lobby server (Python 3.7+, no external dependencies):

```sh
python3 tools/lobby_server.py --port 25668
```

Open UDP port `25668` on your firewall/router and point both consoles to your server via `custom_server=your.host:25668` in `ux0:data/mvc2/conf.ini`.

---

## Repository Layout

| Path | Description |
|---|---|
| `src/main.c`, `src/macho.c`, `src/ipa.c` | Entry point, memory budget, `.ipa` unpacker with CRC-32 verification, ARMv7 Mach-O loader (`kubridge`) |
| `src/abi.S`, `src/imports.c`, `tools/gen_imports.py` | Soft-float guest/host ABI bridge, HLE lock, and generated import/ObjC tables from `re/imports.txt` + `src/**/*.def` |
| `src/gl/` | OpenGL ES 1.1 wrapper (`gles.c`, `eagl.c`, `skin.c`) over VitaRender (`vren_ffp` + native auto-batching + hardware `GL_LUMINANCE_ALPHA`/PVRTC/ETC1) |
| `src/services/` | MVC2 native optimizations (`mvc2_perf.c`, `mvc2_stage.c`, `mvc2_gs.c`, `mvc2_xform.c`, `mvc2_tex.c`), controls (`mvc2_input.c`, `mvc2_menu.c`), setup menu (`mvc2_setup.c`), cheats (`mvc2_cheats.c`), Secret Factor unlock (`mvc2_unlock.c`), and UDP online lobby (`mvc2_lobby.c`, `netplay.c`, `gamekit.c`) |
| `src/objc/`, `src/foundation/`, `src/uikit/`, `src/cg/`, `src/img/`, `src/audio/`, `src/fs/`, `src/sys/` | Native HLE implementations of the iOS frameworks |
| `src/platform/` | Logging, 2D loader UI rendering, PVF font support, and PS Vita input sampling |
| `sce_sys/`, `art/setup_vita.png` | LiveArea assets and setup menu PS Vita diagram |
| `tools/` | Build generators (`gen_imports.py`, `imports.py`, `machoparse.py`) and UDP lobby server (`lobby_server.py`) |

---

## Building from Source

### Prerequisites
- **[vitasdk-softfp](https://github.com/vitasdk-softfp/vdpm)** (`VITASDK` environment variable set; soft-float ABI is required for iOS guest code)
- **CMake ≥ 3.16**, **Ninja**, and **Python 3**
- **[VitaRender](https://github.com/vitarender/Vitarender-public)** cloned alongside this repository (`../Vitarender-public` or `../Vitarender`, or pass `-DVITARENDER_DIR=/path/to/Vitarender`)
- Build directory path **must not contain spaces** (`vita.cmake` splits packing arguments on spaces)

### Configure and Build

```powershell
$env:VITASDK = "/path/to/vitasdk-softfp"

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Output VPK: `build/mvc2.vpk`.

---

## License & Third-Party Libraries

This port's source code is released under the **MIT License** — see [LICENSE](LICENSE) for full terms. Any redistribution or derivative work must preserve the copyright notice and attribution to the original repository (`https://github.com/vitarender/Marvel-Vs-Capcom-2-PSVita`).

### Third-Party Components

- **[VitaRender](https://github.com/vitarender/Vitarender-public)** ([The Unlicense](https://github.com/vitarender/Vitarender-public/blob/main/LICENSE) / Public Domain) — independent PlayStation Vita (`SceGxm`) graphics runtime, OpenGL ES 2.0 + `vren_ffp` layer, and in-game overlay menu
- **bythos14** — `kubridge`
- **Sean Barrett** — `stb_image` (`third_party/stb_image.h`, Public Domain / MIT)
- **David Reid** — `dr_mp3`, `dr_wav` (`third_party/`, Public Domain / MIT-0)
- **VitaSDK** (`vitasdk-softfp`) — PlayStation Vita toolchain
- *Marvel vs. Capcom 2* is © Capcom and © Marvel. This project is an unofficial fan port not affiliated with Capcom or Marvel.
