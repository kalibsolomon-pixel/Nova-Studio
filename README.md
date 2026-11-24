<div align="center">

<img src="assets/branding/nova-studio-mark.png" alt="Nova Studio geometric starburst logo" width="112" height="112">

# Nova Studio

**A native C++20 / Qt6 desktop IDE for Minecraft Java Edition resource packs.**

[![Release](https://img.shields.io/badge/release-v0.1.3-7c6ef6?style=flat-square)](docs/release/RELEASE_NOTES.md)
[![Platform](https://img.shields.io/badge/platform-Windows%2011%20x64-0078d4?style=flat-square)](docs/release/INSTALLATION.md)
[![Stack](https://img.shields.io/badge/stack-C%2B%2B20%20%C2%B7%20Qt%206.12%20%C2%B7%20OpenGL-38bdf8?style=flat-square)](docs/release/BUILDING.md)
[![Vanilla Parity](https://img.shields.io/badge/vanilla%20GUI%20parity-99.3%25%20(1%2C493%2F1%2C504)-34d399?style=flat-square)](docs/release/MODEL_PREVIEW.md)
[![License](https://img.shields.io/badge/license-GPL--3.0--or--later-2ea043?style=flat-square)](LICENSE)

</div>

> **NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.**
>
> Nova Studio is an independent project. It is developed and published by the Nova Studio
> contributors, who are solely responsible for it. "Minecraft" is a trademark of Mojang AB and
> Microsoft Corporation. Nova Studio contains no Minecraft game assets.

Nova Studio brings **layered pixel art**, **animated `.png.mcmeta` timelines**, **game-accurate 3D model & UV preview**, **sparse Vanilla Baseline browsing**, **live Fabric in-game testing**, and **opt-in local AI agents (MCP & ACP)** together into one fast, native Windows 11 desktop application.

Version `0.1.3` is the current release (with built-in GitHub update checks and SHA-256 verified installs). Keep backups of resource packs you care about, and review [known limitations](docs/release/KNOWN_LIMITATIONS.md).

<p align="center">
  <img src="docs/images/showcase-workspace.png" alt="Nova Studio 0.1.3 editing a vanilla bookshelf texture with live 3D OpenGL block preview and Vanilla Baseline active" width="100%">
  <br>
  <sub><em>Nova Studio 0.1.3 editing a vanilla <code>bookshelf.png</code> override with live 3D OpenGL block preview, pixel grid, layers, and Vanilla Baseline overlay.</em></sub>
</p>

---

## Why Nova Studio?

Resource-pack creators normally juggle three or four disconnected tools—a general-purpose image editor, a web/Electron 3D modeler, manual folder copies of extracted game jars, and repeated `F3+T` reloads in a full Minecraft launcher. Nova Studio replaces that fragmented loop with a single native workspace:

| Advantage | What it means in practice |
| --- | --- |
| **Native C++20 / Qt6 speed, zero Electron bloat** | `nova-studio.exe` is **7.01 MB**, opens a 10,000-asset pack to its first 3D frame in **686 ms**, scans 10k assets in **25 ms**, and idles at **0.00–0.10% CPU**. |
| **Sparse Vanilla Baseline overlay** | Browse, inspect, and override any vanilla texture or model from a local SHA-256 verified Mojang cache—without copying vanilla files into your pack. Unmodified vanilla assets never leak into exports. |
| **Game-accurate 3D preview & live Icon Parity** | OpenGL renderer reproduces Java 1.21.11 lighting, biome/item colormaps, alpha cutoffs, and GUI/hand/head/ground/placed poses—matching **99.3% of all 1,504 drawable vanilla items** at GUI scale 1×. |
| **Closed-loop Fabric testing (zero credentials)** | Prepares an isolated Java 1.21.11 Fabric runtime with Nova's companion mod. Auto-syncs and reloads ~1.5 s after saves, links game log warnings straight to the offending pack file, and compares icons pixel-for-pixel against the running client. |
| **Non-destructive layered & animated workflow** | Layers and animation timelines live safely in `.nova/` `.nvdoc` sidecars while **Update Minecraft PNG** (`Ctrl+Alt+E`) writes clean PNG + `.png.mcmeta` files directly to the pack. Atomic saves, delta-patch undo, external-change review, and crash recovery protect every edit. |
| **Scoped, local-first AI collaboration (MCP + ACP)** | `nova-mcp.exe` exposes **45 annotated tools** to Claude Desktop, Claude Code, Codex, OpenCode, or Google Antigravity—strictly off until you grant per-session, per-project access. Every agent edit lands as a reviewable, undoable draft. |

---

## How Nova Studio Works

<p align="center">
  <img src="docs/images/architecture.svg" alt="How Nova Studio Works — architecture diagram of Pack & Sparse Overlay, Native C++20/Qt6 Engine, Managed Fabric Test Loop, and Local AI Integration" width="100%">
</p>

### 1. In-Place Pack Storage & Sparse Vanilla Overlay
- **Your folder is the project.** Nova Studio opens any standard Minecraft resource-pack directory (`pack.mcmeta`) without converting it into a proprietary container.
- **Content-addressed Vanilla Baseline.** When you opt in (**Resources › Vanilla Baseline**), Nova downloads the official client jar and asset index directly from Mojang's verified HTTPS endpoints, checks every SHA-1/SHA-256 digest, extracts only textures and model JSONs into a shared read-only cache (`%LOCALAPPDATA%\Nova Studio\Nova Studio\vanilla-baseline`), and deletes the jar.
- **Zero-leak sparse overrides.** Opening a baseline texture loads verified pixels into memory without writing anything to disk. Saving creates a clean override inside your pack; **Reset to Vanilla** moves overrides into a recoverable `.nova/baseline-resets/` journal rather than permanently deleting them. **File › Export Minecraft Pack** copies only your authored and overridden files and skips `.nova/` by construction.

### 2. Native C++20 / Qt6 Editing & OpenGL 3D Pipeline
- **Dirty-rect compositing & delta-patch history.** Pixel strokes update only the modified bounding rectangle across layers (**5.7 µs** median per stroke on a 16-layer 1024×1024 canvas), and undo/redo stores compact pixel/patch deltas (**0.1 µs** median per step).
- **Minecraft-aware authoring tools.** Wrap-around tiling for seamless block textures, pixel-perfect 1 px freehand pencil, symmetry (mirror/radial), palette constraints, directional shading, procedural generators, normal maps, and multi-threaded batch processing (4 workers at **822 files/s** for 64×64 packs with zero working-set growth).
- **Java 1.21.11-calibrated OpenGL 3D preview.** Resolves parent chains, blockstates, and item definitions across Java `1.21.11`, `26.1`, and `26.3` profiles. Implements Minecraft's exact dual-light item rigs, overworld directional face shading, 4-corner ambient occlusion, biome colormaps, redstone/crop tint formulas, cutout/translucent render layers, and built-in 3D previews for armor, skins, mobs, chests, beds, shields, and conduits.

### 3. Closed-Loop Testing in Managed Minecraft + Fabric
- **Isolated test runtime.** **Test in Minecraft** (`Ctrl+Shift+M`) provisions a separate, Nova-managed Minecraft Java 1.21.11 + Fabric runtime on request. It never touches your personal `.minecraft` installation and never asks for Microsoft/Minecraft credentials.
- **Live sync, warning linking & Compare Icons.** Enable **Sync and reload while Minecraft is running** to automatically push saved pack changes and trigger a resource reload via Nova's companion mod. Resource warnings from Minecraft's log appear in the **Problems** panel linked directly to the pack file that caused them, and **Compare Icons** renders inventory icons side-by-side between Nova and the live game client:

<p align="center">
  <img src="docs/images/showcase-icon-parity.png" alt="Nova Studio Compare Icons dialog showing side-by-side pixel-verified matches against live Minecraft Java Edition 1.21.11" width="88%">
  <br>
  <sub><em><strong>Compare Icons</strong> rendering vanilla blocks side-by-side against live Minecraft Java 1.21.11 at GUI scale 3× (16/16 Match, 0 differ).</em></sub>
</p>

### 4. Opt-In Local AI Agents (MCP & ACP)
- **Explicit permission boundary.** Both `nova-mcp.exe` (Model Context Protocol) and the built-in **Agent Session** (Agent Client Protocol) are disabled by default. Access is granted per project and per session (**Allow read-only** or **Allow editing…**) and ends immediately when you revoke access, switch projects, or close Nova Studio.
- **Rich, safe tool surface.** 45 annotated tools cover pixel reads/writes, palette remaps, gradient maps, selections, layers, 26+ image filters, model inspection, asset relationship graphs, pack validation, vanilla baseline reads, bulk adjustments (up to 64 textures per call with progress reporting), and verified Java 1.21.11 authoring guides.

---

## Latest Performance Comparisons

All measurements below were collected on **Windows 11 x64** (`Intel Core i7-14700F`, `AMD Radeon RX 9070 XT`, `32 GB RAM`) using alternating, profile-isolated runs of the GCC/MinGW UCRT64 release builds against deterministic synthetic packs (`fixtures/generator/generate.py`, seed `20261027`, 16–256 px RGBA).

### Release Optimization Progress: `0.1.0` → `0.1.3`

<p align="center">
  <img src="docs/images/perf-release-comparison.svg" alt="Nova Studio 0.1.0 to 0.1.3 performance comparison across binary size, idle RAM, brush latency, icon rebuilds, indexing, MCP payload, and 4-worker batch scaling" width="100%">
</p>

### Native Scaling & Vanilla Render Parity (`0.1.3`)

<p align="center">
  <img src="docs/images/perf-scale-benchmarks.svg" alt="Nova Studio 0.1.3 startup, indexing, memory, and CPU scaling across empty, 1,500-asset, and 10,000-asset packs plus microsecond interactive latencies and Java 1.21.11 GUI icon parity" width="100%">
</p>

<details>
<summary><strong>Full benchmark numbers &amp; reproduction commands</strong></summary>

| Metric | v0.1.0 | v0.1.3 | Change |
| --- | ---: | ---: | ---: |
| `nova-studio.exe` binary size | 18.01 MB | **7.01 MB** | **-61.1%** |
| `nova-mcp.exe` binary size | 0.79 MB | **0.61 MB** | **-22.8%** |
| Windows installer (`.exe`) | 79.17 MB | **69.62 MB** | **-12.1%** |
| Idle working set — Empty workspace | 382.9 MiB | **292.9 MiB** | **-23.5%** |
| Idle working set — 1,500-asset pack | 439.5 MiB | **349.1 MiB** | **-20.6%** |
| Idle working set — 10,000-asset pack | 454.8 MiB | **363.4 MiB** | **-20.1%** |
| 1-px brush command (p50) | 6.0 µs | **0.9 µs** | **6.7× faster** |
| Explorer icon rebuild on texture edit | 31.5 ms | **9.8 ms** | **3.2× faster** |
| 10,000-asset pack index scan (p50) | 27.9 ms | **25.0 ms** | **-10.6%** |
| MCP `tools/list` schema payload | 121 KB | **77 KB** | **-36.4%** |
| Window visible (10,000-asset pack) | 512 ms | **520 ms** | ~0.5 s |
| Ready + first 3D OpenGL frame (10k pack) | 668 ms | **686 ms** | <0.7 s |
| Settled idle CPU (1 logical core) | 0.00–0.10% | **0.00–0.10%** | ~0% idle |
| Undo / Redo step (p50) | 0.1 µs | **0.1 µs** | 100 ns |
| Atomic 256×256 PNG save (p50) | 3.47 ms | **3.46 ms** | ~3.5 ms |
| 4-worker batch (200× 64px, 3 ops) | — | **822 files/s** | **3.72× vs 1 thread** |
| 4-worker batch (24× 1024px, 3 ops) | — | **12.1 files/s** | **3.75× vs 1 thread** |

Reproduce locally with `nova-studio.exe --bench <pack> --output <json>`, `scripts/installed-performance.py`, `scripts/phase4i1-compare.py`, and the CTest benchmark targets (`nova-editor-bench`, `nova-animation-bench`, `nova-model-bench`, `nova-explorer-icon-bench`).

</details>

---

## Feature Summary

- **Textures:** layers, selections, brushes, shapes, transforms, colour & palette tools, wrap-around tiling, pixel-perfect 1 px pencil, adjustments, filters, directional shading, procedural generators, and multi-threaded batch processing.
- **Animated textures:** source-frame timeline, playback order & per-frame tick timing, onion skinning, live preview, and `.png.mcmeta` import/export.
- **Models & UV:** block/item models, blockstates, item definitions (`1.21.11`, `26.1`, `26.3`), live OpenGL 3D preview, UV editing, item display transforms, and resource validation (`F8`).
- **Vanilla Baseline:** optional, SHA-256 verified local cache of official Mojang textures and vanilla model data; acts as the default lowest-priority source for the Model panel and agents.
- **Test in Minecraft:** managed Java 1.21.11 Fabric runtime, live sync & reload, warning-to-asset linking, and side-by-side **Compare Icons**.
- **Search (`Ctrl+K`):** instant command, tool, setting, workspace, panel, and texture search.
- **AI Agents (MCP & ACP):** `nova-mcp.exe` (45 tools) + built-in Agent Session supporting Claude Desktop, Claude Code, Codex, OpenCode, and Google Antigravity.
- **File safety & updates:** atomic saves, delta undo history, external-change review, crash recovery, and SHA-256 verified GitHub update checks.

---

## Documentation

| Guide | Contents |
| --- | --- |
| [Installation](docs/release/INSTALLATION.md) | Installer, portable ZIP, upgrade and uninstall |
| [First run](docs/release/FIRST_RUN.md) | Opening a pack and the core resource-pack workflow |
| [Model preview](docs/release/MODEL_PREVIEW.md) | Java 1.21.11 rendering reference, poses, tints, and icon parity baseline |
| [Vanilla baseline](docs/release/vanilla-baseline/USER_GUIDE.md) | Texture/model cache, overrides, and reset behavior |
| [Search](docs/release/SEARCH.md) | The `Ctrl+K` command and asset search box |
| [MCP & ACP setup](docs/release/MCP_SETUP.md) | Connecting Claude Desktop, Claude Code, Codex, OpenCode, or Antigravity |
| [MCP tool references](docs/release/MCP_TEXTURE_TOOLS.md) | Exact schemas for [texture tools](docs/release/MCP_TEXTURE_TOOLS.md) and [asset tools](docs/release/MCP_ASSET_TOOLS.md) |
| [Known limitations](docs/release/KNOWN_LIMITATIONS.md) | Platform scope, unsigned binary notes, and unsupported renderers |
| [Release notes](docs/release/RELEASE_NOTES.md) | Changelog through `0.1.3` |
| [Building from source](docs/release/BUILDING.md) | Toolchain, build, tests, and packaging |
| [Source correspondence](docs/release/SOURCE_CORRESPONDENCE.md) | Exact candidate commit, archives, hashes, and runtime source |
| [Public-source preparation](docs/release/PUBLIC_SOURCE_PREPARATION.md) | Provenance, privacy scope, deletions, and review records |

---

## Building from Source

The release package uses **GCC/MinGW-w64 UCRT64** and the modified **Qt Base 6.12.0** build described in [the GCC guide](docs/phase-4i/MINGW_BUILD_GUIDE.md). MSVC is maintained as a separate regression-test build; [BUILDING.md](docs/release/BUILDING.md) documents both.

To build the MSVC test variant on Windows 11 x64 (with standalone Build Tools, Qt Base 6.12.0 for MSVC x64, and Python 3.12):

```powershell
python -m pip install -r scripts/requirements-lock.txt
python scripts/install-qt.py                      # Qt Base 6.12.0 into .tools\qt
./scripts/build-studio.ps1 -Configuration Release # build and run the test suite
./scripts/run-studio.ps1                          # launch Nova Studio
```

Binaries are written to `build\studio-release\src\nova-studio.exe` and `nova-mcp.exe`. Rerun the test suite with `scripts/run-ctest.ps1 -BuildName studio-release`.

---

## Repository Layout

| Path | Contents |
| --- | --- |
| `src/` | Application (`nova-studio.exe`), OpenGL renderer, model/vanilla engines, Fabric runtime, MCP bridge (`nova-mcp.exe`), and ACP client |
| `tests/` | Qt Test suites, benchmark targets, and vanilla parity records (`tests/parity/`) |
| `cmake/`, `packaging/` | Install layout, NSIS installer, ZIP packaging, and runtime notices |
| `docs/release/` | User documentation shipped in every binary package |
| `docs/images/` | README architecture diagrams, benchmark graphics, and UI screenshots |
| `assets/` | Nova Studio branding artwork, subsetted Material Symbols font, and Gradle wrapper |
| `fixtures/` | Original CC0 test packs and deterministic fixture generator |
| `scripts/` | Build, packaging, benchmarking, and licensing verification helpers |

Historical development evidence and the unused prototype workspace are preserved separately from this release source. [Release review](docs/release/REVIEW_INDEX.md) records the review gates.

---

## License & Corresponding Source

Copyright (C) 2026 Nova Studio contributors.

Nova Studio is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 3 of the
License, or (at your option) any later version (`GPL-3.0-or-later`). It is distributed WITHOUT ANY
WARRANTY. The full license text is in [LICENSE](LICENSE).

Some bundled material keeps its own license: the embedded Gradle wrapper (Apache-2.0), the subsetted Material Symbols font (Apache-2.0), the CC0 test fixtures, Qt, and the selected compiler runtime. See [COPYRIGHT.md](COPYRIGHT.md) and the [GCC notices](packaging/mingw/THIRD_PARTY_NOTICES.md).

The source home is `https://github.com/kalibsolomon-pixel/Nova-Studio` (`main`). Every binary release includes the complete corresponding source code for that exact build in the package's `source` folder and as a separate `nova-studio-<version>-source.zip` download (**Help › Licenses and Source Code** and **Help › About Nova Studio**).
