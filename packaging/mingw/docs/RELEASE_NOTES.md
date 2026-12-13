# Nova Studio 0.3.0 — release notes

Nova Studio is a Windows editor for Minecraft Java Edition resource packs. Keep backups of packs
you care about. See [known limitations](KNOWN_LIMITATIONS.md) for the supported scope and test coverage.

**NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.**
Nova Studio is developed and published by the Nova Studio contributors. Minecraft is a trademark
of Mojang AB and Microsoft Corporation. Nova Studio contains no Minecraft game assets.

## What's new in 0.3.0

Agent Session (ACP) & AI artwork workflows
- **Direct pixel art generation & variants:** generate new textures or variants directly in Agent
  Session with inline chat previews, side-by-side overlay before/after comparisons, size presets,
  reference image attachments, palette matching without sharing pixel layouts, and one-click
  **Revise request** recovery when an agent returns unusable artwork.
- **Guided welcome & Assets shortcuts:** **Retexture**, **Find related assets**, and drawing
  shortcuts appear directly on the Agent Session welcome screen (adapting to the active tab) and
  in the Assets folder context menu, with editable task forms and explicit target selection.
- **Seamless session handoff:** **Return to editor** lets you inspect textures without ending the
  conversation, reviewed chat drawings can open directly in **Create Minecraft Asset** to build a
  linked block or item set, and read-only previews can be carried into editing with explicit
  consent.

MCP & texture authoring
- **One-call PNG creation & editing:** MCP agents can create complete PNG textures or apply
  layer- and selection-scoped PNG edits in a single tool call, look up multiple textures and
  open-document revisions in `nova.project.info`, and receive labelled contact-sheet previews from
  bulk recolouring.
- **Improved review & access controls:** **MCP Integration** now opens **Agent Changes** directly,
  hides empty operation lists, jumps to failed edits or unsaved drafts, and offers Open/Recent/New
  pack actions when no project is open.

Resources, editor & animations
- **Guided Minecraft asset creation:** **Create Minecraft Asset** adds visual texture and model
  browsing (`Browse` / `Alt+Down`), checkerboard transparency previews, and linked
  texture/model/blockstate/item set creation.
- **Faster large-pack workflows & UI polish:** smoother texture selection with Open tabs / This
  folder / Selected only filters, improved search, tab management, keyboard shortcuts, layer
  controls, JSON editing, and multi-frame animation timing and export previews.

## What's new in 0.2.0

Pack workflows & authoring
- **Actionable pack lint & autofix:** fixable Problems panel findings now offer one-click **Fix**,
  **Fix All Safe**, and **Undo last fix** for UV bounds clamping, `.png.mcmeta` animation frame
  index trimming, `pack.mcmeta` creation/repair, backslash path normalization, and unused texture
  variable cleanup. Also exposed to agents via `nova.pack.fix` and `autofix` metadata on
  `nova.pack.validate`.
- **Journaled Minecraft version migrator:** **Resources › Migrate Pack Version…** builds a dry-run
  plan across `1.21.11`, `26.1`, and `26.3` (`pack.mcmeta` format updates, 26.3 `shade` rules, and
  baseline-verified path moves) with transactional execution and rollback, plus
  `nova.pack.migrate_plan` and `nova.pack.migrate` for agents.
- **Namespace Palette Harmonizer:** **Tools › Palette Harmonizer…** extracts a cohesive Lab k-means
  master palette from hero textures and remaps batches of textures while preserving alpha and
  animation strips, backed by the `harmonize_palette` operation and `nova.texture.harmonize_palette`.

Testing & AI agent governance
- **Live Sync & Compare (closed loop):** optional **Live Sync & Compare** toggle in Test in
  Minecraft chains save → sync → reload → companion icon capture and opens a non-modal side-by-side
  drift comparison (Nova Preview, Live Minecraft, and Drift Heatmap).
- **Agent Changes review queue:** new **View › Panels › Agent Changes** dock groups MCP agent edits
  and ACP edit permission requests with before/after thumbnails, per-asset Accept/Reject, and
  single-group Undo/Redo.

Reliability & performance
- Hardened MCP read-only mode to an explicit tool allowlist, rotated `studio.log` cleanly at 1 MiB,
  cleaned up failed in-place batch backups, rejected Windows reserved device names in batch outputs,
  rewound non-looping animations on replay, preserved malformed `options.txt` `resourcePacks:`
  lines, and sped up hot image loops, recovery snapshot listing, and 3D partial texture uploads.

## What's new in 0.1.3

Updates
- Nova Studio checks GitHub for a new release shortly after it starts. When one is available, an
  installed copy downloads the installer to `%LOCALAPPDATA%\Nova Studio\updates`, checks it against
  the release's `SHA256SUMS.txt` and asks: **Install and Restart**, **Release Notes**, **Later** or
  **Skip This Version**. Installing closes Nova Studio (asking about unsaved work first), updates
  it silently and starts it again. If the update does not finish, the next start says so and
  offers to run the installer normally.
- **Help › Check for Updates…** checks on demand. **Preferences › Startup › Check for updates at
  startup** turns the startup check off. The portable ZIP and source builds only link to the
  release page.
- This is the first version with an updater; install 0.1.3 by hand once.

Agent Session (ACP)
- Permission requests offer **Allow … for this session** (for example, "Allow file edits for this
  session"). It allows the request and any waiting requests of the same kind, and later requests
  of that kind are allowed once each until the agent session ends. Other kinds still ask, and a
  new session asks again.

## What's new in 0.1.2

Agent Session (ACP)
- Google Antigravity replaces Gemini CLI in the agent picker. Google replaced Gemini CLI with
  Antigravity CLI for individual accounts, and Gemini CLI now turns them away with "migrate to the
  Antigravity suite of products". Nova runs `agy acp`; **Copy install command** copies
  `winget install Google.AntigravityCLI`, and sign-in uses `agy acp --login` or the method the
  agent offers. If only Gemini CLI is installed, the picker shows **Update needed** and explains
  the change. Gemini CLI with a paid license still works through **Custom** with `--acp`.
- A saved Gemini CLI choice opens as Google Antigravity.
- Claude Code (`@agentclientprotocol/claude-agent-acp`) and Codex
  (`@agentclientprotocol/codex-acp`) remain on their current packages; old `@zed-industries`
  adapters are still flagged with update commands.

## What's new in 0.1.1

Editing tools
- Wrap-around painting (grid toggle on the paint options) continues strokes across the opposite
  edge for seamless tiling textures. A Pixel perfect option for the 1 px Pencil removes the extra
  corner pixel where a freehand line turns.
- Effects › Repeat Last Effect (Ctrl+F) applies the last effect again; Last Effect Again
  (Ctrl+Alt+F) reopens it with its settings.
- `[` and `]` change the active tool's main size: brush size in steps that grow with the brush,
  shape outline thickness, or fill and colour-selection tolerance. Keys 1–9 and 0 set the active
  tool's opacity to 10–100% while the document has focus (Edit › Tool Opacity).
- Alt-click picks a colour with Fill and Gradient too; Shift-drag snaps a gradient to 45°. Fill,
  Gradient, Eyedropper, Magic Wand and Colour Range outline the pixel under the cursor.
- The options bar shows Radius, Sides and Inner only for the shapes that use them, keeps shared
  values (such as fill and gradient opacity) in step across pages, and has tooltips for every
  control. The status bar always shows the active tool's hint, and more tool settings are kept
  between sessions.

MCP for agents
- Calls sent while another runs now wait in a short queue instead of failing as busy; request
  validation is faster.
- New abilities: selections and the active layer, 26 more image operations (adjustments, blurs,
  sharpen, noise, normal map, flip, rotate, offset, crop, trim, canvas resize and more), opening
  models, closing unmodified documents, multi-step undo and redo, progress notifications for bulk
  and workflow runs, enlarged pixel-grid previews of vanilla textures, three starter prompts and
  rule-topic completion. Every tool now has a title and destructive/idempotent hints.

Agent Session (ACP)
- Streaming is batched and process tracking throttled, so long replies no longer slow the window;
  starting an agent no longer blocks it.
- Mode and model pickers (permissive modes ask first), slash-command completion, session title,
  token and cost display, resource links, tool kinds and files, withdrawn permission requests,
  and a bounded transcript. Allow editing continues the same conversation when the agent can load
  sessions. An option mentions the open asset in a prompt.

Size and speed
- `nova-studio.exe` is about 60% smaller: the bundled icon font is subset to the icons Nova
  uses, and resources and code sections are compressed and trimmed. Editing, canvas and model
  preview paths do less work per change.
- Textures that no block or item model uses (armor and equipment, player skins, mobs, block
  entities, paintings, items, fluids and sprites) get a built-in 3D preview.

## Features

- Edit textures with layers, selections, brushes, colour tools, filters and batch operations.
- Create animated textures, edit models and UVs, and preview supported Minecraft item and block models.
- Use a verified local vanilla texture and model baseline, downloaded from Mojang on request.
- Test a pack in a managed Minecraft Java 1.21.11 Fabric runtime, reload changes and compare icons.
- Search commands and assets with Ctrl+K. Nova saves atomically and offers recovery after a crash.
- Connect an AI agent through MCP to inspect or edit a pack with your permission. Agent Session
  (ACP) starts only when you open it; automated tests use a scripted agent and real provider
  conversations remain unverified.

## Requirements and installation

Windows 11 x64 and an OpenGL 2.1 or later graphics driver are required. Testing has been on one
development PC, not a clean Windows installation or other GPUs. See [installation](INSTALLATION.md).
The installer and application are **unsigned**; Windows SmartScreen may show a warning. Check the
download against `SHA256SUMS.txt` before running it. Do not disable Windows security features.

## Source and licenses

Nova Studio is GPL-3.0-or-later. The package contains the corresponding source archive, license
and third-party notices, Qt source and patch. The matching Nova source and GCC runtime source
sidecars accompany the release downloads. See `licenses/THIRD_PARTY_NOTICES.md`, the package's
`docs/BUILDING.md`, and Help › Licenses and Source Code.
