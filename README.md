<p align="center">
  <img src="docs/imgs/logo.png" alt="Altered Beast PC " width="400">
</p>

<p align="center">
  <b>Project Altered Beast (PlayStation 2) as a native Windows,<br>made on your PC from your own copy.</b>
</p>

<p align="center">
  <a href="#download-and-play">Download and play</a> ·
  <a href="#mods">Mods</a> ·
  <a href="#features">Features</a> ·
  <a href="#credits">Credits</a>
</p>

A PC version of *Project Altered Beast*. It works with the European disc (SLES-53024). You download
the launcher from this page, point it at your own copy of the game, and it
does the rest: it prepares the game for your PC once, then you press PLAY.
No emulator to set up and nothing else to install.

> [!IMPORTANT]
> **The game itself is not included, here or in the downloads.** You need your
> own copy of the disc as an `.iso` image, and this project does not explain
> how to get one. What the launcher makes from your disc stays on your PC.
> Please do not share those files.

## Gameplay Gallery
<p align="center">
  <img src="docs/imgs/menu.jpg" alt="Menu" width="49%">
  <img src="docs/imgs/options.jpg" alt="F1 Options" width="49%">
  <img src="docs/imgs/battle.jpg" alt="Boss Battle" width="49%">
</p>

## Download and play

1. **Download** the latest package from the
   [Releases page](https://github.com/Ems87/AlteredBeastPS2-Recompiled/releases/latest):
   the `.zip` for Windows 10/11.
2. **Unpack** it where do you want the game to be installed and start `AlteredBeastLauncher.exe`.
3. **Select disc image**, a `.iso` file. The launcher checks
   that it is the right game.
4. **Press INSTALL.** This happens once per disc and takes a few minutes.
   You only see it again after updating to a new release.
5. **Press PLAY.**

Your saves are kept in the `saves` folder next to the launcher.

## Mods
The `replacements` folder of **HD Texture Packs** must be located inside `/mods`. The `videos` folder of **HD Cutscenes** must be located inside the `/mods` folder. To enable/disable, open the Overlay Menu `F1` and go to Tools.
- **HD Texture Packs:** [Download](https://archive.org/download/pcsx2-hd-texture-packs/Altered%20Beast%20%28Europe%29%20%5BSLES-53024%5D%20HD%20Remaster.rar)
- **HD Cutscenes:** [Download](https://github.com/Ems87/AlteredBeastPS2-Recompiled/releases/tag/v1.0.0)

## Features

- **Sharper picture.** Play at the original PS2 resolution or scale internal 3D rendering up to 4x on your Direct3D 11 graphics card, with Nearest or Bilinear filtering and up to 16x Anisotropic Filtering.
- **Display & aspect ratio.** Windowed, Borderless, and Fullscreen modes with resolutions up to 4K, 16:9 widescreen by default (with an optional 4:3 lock), original PAL 50Hz or 60Hz refresh rate, and V-Sync.
- **Picture settings.** Real-time Brightness, Gamma, and adjustable Bloom intensity (0%–100%).
- **HD Texture Packs & HD Cutscenes.** Built-in support for PCSX2-compatible HD Texture Packs (with asynchronous streaming for smooth combat) and upscaled HD video cutscenes while keeping original in-game subtitles.
- **Scalable Game HUD.** Resize the in-game health/spirit bars and Beast Select wheel (50%–125%) independently for high-resolution displays.
- **Controllers & button prompts.** Full Keyboard, Xbox, DualShock, and DualSense support via SDL2 (including vibration/haptics), custom key and button remapping, adjustable deadzone and camera sensitivity, Camera X/Y inversion, and selectable PlayStation, Xbox, or Keyboard prompts.
- **In-game overlay menu (F1).** Adjust video, graphics, audio, input, interface, mods, and built-in cheats on the fly via `F1` (or `Select + Start` on a controller), available in English, Portuguese, and Spanish.
- **Save backup & PCSX2 import.** Back up your saves or import existing PCSX2 Memory Cards (`.ps2`, `.mcd`, `.mcr`) and save folders directly into the game.

## Credits

- [PS2Recomp](https://github.com/ran-j/PS2Recomp) (`ps2xRecomp` / `ps2xRuntime`),
  for the static MIPS R5900-to-C++ recompiler and PlayStation 2 runtime foundation.
- [SDL2](https://www.libsdl.org/) (zlib License), for controller input
  (DualSense, DualShock 4, Xbox) and rumble/haptics support.
- [raylib](https://www.raylib.com/) (zlib/libpng License), for host windowing,
  input, and audio output.
- [Dear ImGui](https://github.com/ocornut/imgui) (MIT License) and
  [rlImGui](https://github.com/raylib-extras/rlImGui) (zlib License), for the
  in-game F1 settings overlay and standalone launcher interface.
- [FFmpeg](https://ffmpeg.org/) (LGPL/GPL), for HD cutscene video and audio
  decoding (`libavcodec`, `libavformat`, `libavutil`, `libswscale`, `libswresample`).
- [xxHash](https://github.com/Cyan4973/xxHash) (BSD 2-Clause License), used for
  `XXH3_64bits` texture and CLUT hashing compatible with PCSX2 HD texture packs.
- [PCSX2](https://pcsx2.net/) and the PS2 homebrew and emulation communities,
  for documenting the PS2 hardware, Graphics Synthesizer, Memory Card filesystem,
  and HD texture replacement format.


*Project Altered Beast* belongs to its respective owners. This project is not
affiliated with or endorsed by them.
