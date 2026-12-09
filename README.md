# San Andreas Performance

Performance fixes for GTA San Andreas 1.0 US and SA-MP. Speeds up collision checks, shadows, world rendering and SA-MP text.

## Installation

Requires an ASI loader.

1. Download [SanAndreasPerformance.asi](https://github.com/moreveal/san-andreas-performance/releases/latest/download/SanAndreasPerformance.asi).
2. Copy it to your GTA San Andreas folder or your ASI loader's `scripts` folder.

The plugin is enabled by default and works in fullscreen and windowed mode. Press **Ctrl+F11** in game to toggle it. Works alongside SilentPatch and High FPS Fixes.

If GTA keeps running after it loses focus, the plugin caps it at about 60 FPS in the background.

**DXVK recommended.** For the best results, copy `x32/d3d9.dll` from the [DXVK release](https://github.com/doitsujin/dxvk/releases) next to `gta_sa.exe`. DXVK enables additional optimizations for grass and world rendering. The ASI also works with Windows D3D9. It compares frame times in game to choose rendering paths for world geometry, LODs, transparency, grass and stencil shadows. Compatible opaque groups can reuse GPU packets before entering RenderWare, including when the camera moves.

## Build

```powershell
git submodule update --init --recursive
cmake -S . -B build -A Win32
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The output is `build/Release/SanAndreasPerformance.asi`. [MIT license](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.txt)
