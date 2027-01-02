# Strontium for LeviLamina

**Android** · [Guide and measurements](https://github.com/sh-ayu/Strontium/blob/v1.0.2/android/README.md) · for Minecraft 1.26.71.1, ARM64, LeviLauncher. Everything below is about the Windows version.

[日本語版 README (README.ja.md)](README.ja.md) · [简体中文 README (README.zh_CN.md)](README.zh_CN.md)

A native C++20 client-side rendering optimization mod for **Minecraft: Bedrock Edition** (**LeviLamina Client 26.60.x**).  
Strontium reduces unnecessary CPU and GPU work by culling hidden or off-screen entities, block entities, particles, and name tags without altering gameplay or server packets, and also provides optional terrain and visual limit toggles for low-end PCs or heavy scenes.

If you enjoy Strontium, a star on GitHub helps other players find it.

---

## Compatibility

- **Minecraft: Bedrock Edition**: `1.26.60.5` (Windows x64)
- **LeviLamina Client**: `26.60.x` (`26.60.14` or later)
- **ModMenuBE**: Supported via bundled `modmenu.json` (`en_US`, `ja_JP`, `zh_CN`, `zh_TW`, live apply without restart)
- **Multiplayer / External Servers**: Fully client-side. Nothing is modified in world state and commands (`/stro`, `.stro`) are intercepted locally—never sent to remote servers.
- **Vibrant Visuals & Shaders**:
  - Automatically detects Vibrant Visuals so hidden entities keep their shadows (only entities in complete darkness—sky light 0 and block light 0—skip render preparation).
  - Automatically pauses hidden-preparation skipping while **Arke** shader packs are enabled.

---

## Features

### Enabled by default (visually lossless)
- **5-Plane Camera Frustum Culling**: Skips entities, block entities (chests, signs, banners), and particle emitters outside the camera's active field of view before running ray tests or animation work.
- **Distance-Adaptive Occlusion Culling**: Ray-tests entities and block entities against opaque full blocks using a per-frame cell cache and distance-adaptive sample spacing, skipping render preparation (animation / Molang) for occluded targets.
- **Entity & Particle Distance Culling**: Configurable per-category limits (`mobDistance: 128`, `itemDistance: 64`, `projectileDistance: 64`, `particleCulling.maxDistance: 96`; players and bosses are never culled by default).
- **Name Tag Culling**: Automatically skips name tag extraction for already-culled entities.
- **Windows EcoQoS Opt-Out**: Disables Windows power throttling for the Minecraft process (`system.disablePowerThrottling: true`).

### Optional (disabled by default)
- **Entity Draw Cap** (`entityCulling.maxVisibleEntities`): Draws only the closest N entities (excluding local player, mounts, and protected entities)—useful for mob farms and low-end PCs.
- **Terrain Sub-Chunk Culling** (`terrain.*`):
  - `maxBelowDepth`: Skips deep underground sub-chunks below `min(your Y, 64) - N` while keeping surface valleys, oceans, and mountains intact.
  - `maxVerticalDelta`: Skips sub-chunks farther than N blocks above/below the camera.
  - `maxDistance`: Caps terrain sub-chunk draw distance without unloading chunks.
  - `foliageDistance`: Skips distant alpha-tested grass and flowers layers beyond N blocks while keeping opaque terrain, tree leaves, and water intact.
- **Visual Toggles** (`visuals.*` / `particleCulling.disableAll`): Optional switches to disable all particles, rain splash updates, sky rendering, entity name tags, or entity effect passes.
- **Advanced** (edit `config.json`, then `.stro reload`):
  - `entityCulling.animationThrottle`: Updates the animation of distant mobs less often. Movement stays smooth.
  - `occlusion.reuseBlockers`: Re-checks the block that hid a target first when the view has not changed.
  - `system.fastGpuSubAllocator` (experimental): Faster bookkeeping for GPU vertex buffers. Restart the game to turn it off. The hook stays active until the game exits.
  - `terrain.prefetchChunk`, `system.prefetchBacking` (experimental): Memory prefetching only, drawing is unchanged.

---

## Earlier Windows benchmarks

These results predate v1.1.0. OFF and ON compare settings within the same build. They do not measure an upgrade from v1.0.2.

Measured on Minecraft Bedrock `1.26.60.05` (Windows x64) using Strontium's built-in alternating benchmark (`.stro bench 30`, 6 interleaved OFF/ON rounds):

| Scene & Settings | OFF | ON | Gain |
| --- | ---: | ---: | ---: |
| **Mobs behind wall** (defaults, visually lossless) | `142.9 FPS` (1% low `92.9`) | `160.2 FPS` (1% low `98.6`) | **`+12.1%`** |
| **Vibrant Visuals, unlit cave** (defaults) | `100.2 FPS` (1% low `59.4`) | `110.6 FPS` (1% low `62.2`) | **`+10.4%`** |
| **Surface / mountain (15 chunks)** (`maxBelowDepth: 48`, `foliageDistance: 96`) | `144.5 FPS` (1% low `90.7`) | `159.7 FPS` (1% low `98.7`) | **`+10.5%`** |
| **Surface with terrain limits** (`maxBelowDepth: 24`, `maxDistance: 96`, `foliageDistance: 64`) | `148.9 FPS` (1% low `104.3`) | `179.0 FPS` (1% low `107.0`) | **`+20.2%`** |
| **Open area, few mobs** (defaults, visually lossless) | `121.9 FPS` | `121.7 FPS` | `-0.2%` (within noise) |

> Gains depend on how many hidden/off-screen entities, particles, or underground/distant terrain layers exist in the scene.

---

## Installation

### Via Lip (LeviMC)
```bash
lip install github.com/sh-ayu/Strontium
```

### Manual Installation
1. Install **LeviLamina Client** (`26.60.x`) for Minecraft Bedrock `1.26.60.5`.
2. Download `Strontium-client-windows-x64.zip` from GitHub Releases.
3. Extract the `Strontium` folder into `<Instance>/mods/Strontium/`:
   ```text
   <Instance>/mods/Strontium/
     ├── Strontium.dll
     ├── manifest.json
     ├── modmenu.json
     └── LICENSE
   ```
4. Launch Minecraft. `mods/Strontium/config/config.json` is generated automatically on first run.

---

## Commands

Both `/` and `.` prefixes work (`/stro`, `/strontium`, `.stro`, `.strontium`) and are handled locally on the client:

| Command | Action |
| --- | --- |
| `/stro` or `/stro status` | Show current enabled state and settings summary |
| `/stro on` / `/stro off` / `/stro toggle` | Temporarily toggle Strontium for this session |
| `/stro reload` | Reload `config.json` from disk |
| `/stro stats` | Display and log per-frame culling, timing, and RenderDragon stats |
| `/stro bench [seconds]` | Alternate OFF/ON and measure FPS, local server TPS and mean server-side Level::tick duration (default 10 s per side) |
| `/stro diagnose [seconds]` | Run a one-shot stats + UI timing + sampling profile report |

---

## Configuration

**Adaptive Performance** is off by default. Enable it in ModMenu to adjust foliage detail, particle distance and mob animation frequency during play. The default target is 120 FPS with up to three reduction levels. Mob/item and terrain draw distances are separate opt-ins. Check the current level with `.stro stats`. Disable the feature to restore your saved values.

`mods/Strontium/config/config.json` reloads automatically within ~500 ms when edited (via ModMenuBE or a text editor). All optional visual/terrain limits default to `0` / `false`.

---

## License

MIT License — see [LICENSE](LICENSE).
