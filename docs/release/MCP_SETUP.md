# Connecting an AI agent (MCP)

Nova Studio includes `nova-mcp.exe`, a local [Model Context Protocol](https://modelcontextprotocol.io)
server. With it, an AI agent on your PC can inspect the resource pack open in Nova Studio and, only
if you allow editing, change it through Nova Studio's normal undo, save and recovery rules.

## How access works

- **Setup** tells an agent where `nova-mcp.exe` is. It does not grant access to anything.
- **Access is off until you choose Allow** in Resources › MCP Integration › Access, for the
  project that is open now. **Allow read-only** lets the agent inspect; **Allow editing…** also lets
  it open textures, change documents and initialize an authorized pack folder (you confirm this
  separately).
- An authorization stays on until you choose **Revoke access**, open another project, or close Nova
  Studio. One agent is connected at a time; when it disconnects, Nova Studio offers a fresh
  connection code so the agent's next session reconnects on its own.
- Agents never get file-system access outside the open pack through Nova Studio.

## Set up an agent

Open **Resources › MCP Integration** (or press Ctrl+K and type `mcp`), then the **Agent Setup** tab.
Choose your agent. Nova Studio shows whether it found the agent and whether Nova Studio is already
configured.

| Agent | What **Add Nova Studio…** does | Then |
| --- | --- | --- |
| Claude Desktop | Adds a `nova-studio` entry to `claude_desktop_config.json`, leaving everything else in the file unchanged, after backing it up. Quit Claude Desktop first. | Choose Allow, then start Claude Desktop. |
| Claude Code | Runs `claude mcp add --scope user nova-studio -- "<path>\nova-mcp.exe"`. | Choose Allow, then start Claude Code, or run `/mcp` and reconnect `nova-studio`. |
| Codex | Runs `codex mcp add nova-studio -- "<path>\nova-mcp.exe"`. | Choose Allow, then start a new Codex session. |
| Other MCP clients | Nothing automatic. **Copy configuration** gives the command and a JSON entry. | Add a stdio server that runs `nova-mcp.exe` with no arguments. |

Nova Studio always shows what it will change and asks first. If a configuration file is not valid,
is ambiguous (for example, two possible Claude Desktop files), or the agent's command-line tool is
not found, Nova Studio changes nothing and shows the configuration to copy instead. Backups are kept
in `%LOCALAPPDATA%\Nova Studio\Nova Studio\mcp\client-backups`.

## Each session

1. In Nova Studio, open the pack, then **Resources › MCP Integration › Access › Allow read-only**
   (or **Allow editing…**).
2. Start your agent or reconnect its `nova-studio` server. This works at any time while the access
   is on; after a disconnect the agent reconnects with the freshly offered code.
3. The Access tab shows **Client connected** with the agent's name. Workflow activity and **Review
   changes** list what the agent did; every edit can be undone.

## Saving, guides and style notes

- **Create pixel art.** With editing access, an agent can send a complete drawing as palette rows
  or a generated PNG in one `nova.texture.create_png` call. It opens as a draft unless the agent
  requests `save: true` for the new texture. Existing files stay protected. See the
  [pixel art example](MCP_TEXTURE_TOOLS.md#create-pixel-art-in-one-call).

- **Edits are drafts until saved.** An agent's edits change the open documents in Nova Studio. Use
  **Save** (Ctrl+S) for the active document or **File › Save All** (Ctrl+Alt+Shift+S) to write every
  unsaved document into the pack; the status bar shows how many are unsaved. An agent with editing
  access can also save with `nova.drafts.save` and `nova.drafts.save_all`; it can only save a document
  to its own resource path, and the result lists what was saved and what was not.
- **Save writes the pack.** Saving a texture writes its PNG into the pack. Layered textures also save
  their editable layers, and animations write the PNG and its `.png.mcmeta` (one column) plus their
  editable source. If any part fails, the document stays unsaved and keeps its recovery copy.
  **Save All is not atomic:** each document is saved separately and the result shows which failed.
  Open **MCP Integration › Access › Latest operation** after an agent saves. **Draft kept** rows come first.
  Select one to see the reason, then choose **Open asset** to return to the unsaved work.
  In a long list, **Show issue** or **Next issue** takes you directly to a file that needs attention.
- **Texture editing.** With editing access, an agent can paint a whole region from a palette
  (`nova.texture.put_pixels`), replace colours (`nova.texture.palette_remap`), recolour by brightness
  (`nova.texture.gradient_map`) or erase (`nova.texture.erase`) in one call each. Combine these tools
  with native adjustments, generators and resize commands in a batch or workflow stage. Use
  `nova.texture.adjust_bulk` for up to 64 related textures. Each texture has its own result, revision
  and undo step. Exact rules and schemas are in
  [MCP_TEXTURE_TOOLS.md](MCP_TEXTURE_TOOLS.md).
- **Texture workflow.** Read pack or cached vanilla pixels with `nova.texture.read` and plan a palette.
  Edit using the current revision, opening the texture with `nova.asset.open` if needed. Use
  `nova.asset.preview_image` with `compare` to review the edit and `nova.texture.analyze` to check
  contrast, seams and layout. Request `returnPreview` during an edit to get an enlarged image immediately.
  An agent sees and sets the selection that limits its edits (`select_rect`, `select_color`, `deselect`
  and others), chooses the layer it paints with `layer_select`, and has Nova's image operations
  (blurs, curves, flips, rotation, crop, trim, canvas resize, alpha cleanup, normal maps and more).
  `nova.edit.undo` and `nova.edit.redo` move up to 32 of its own steps in one call.
- **Documents.** `nova.asset.open` opens pack textures and pack models; `nova.asset.close` closes a
  document that has no unsaved changes and refuses one that has (Nova never discards edits for an agent).
- **Agent efficiency.** When the agent knows texture names, it can include up to 64 in
  [the first project lookup](MCP_TEXTURE_TOOLS.md#find-known-textures-in-the-first-call)
  to get revisions and a ready-to-use selection for a bulk adjustment.
  An agent may send several calls at once. Nova runs them one at a time, in order,
  and refuses only a sixth outstanding call (`busy`). Long bulk and workflow edits report progress when
  the client asks for it. Every tool carries MCP annotations (a title, read-only, destructive — only the
  two saves — and idempotent hints). Nova also offers workflow-starter prompts (`pixel-art`, `retexture`, `audit-pack`,
  `recolor-set`) and completes guide versions and topics for `nova://rules/{version}/{topic}`.
- **Response size.** Edits accept `include: "summary"` to omit editor state. Clients that read only
  text can pass `verbosity: "full"` for the complete JSON result. The default text summary keeps
  essential handles and revisions.
- **Starting a pack or copying a texture.** With editing permission, an agent can initialize an
  authorized folder with Java 1.21.11 pack metadata using `nova.pack.bootstrap`. Use
  `nova.asset.create` with `source` to copy a pack or cached vanilla texture and its animation into
  an unsaved draft.
- **Vanilla textures, relationships and validation (read-only).** Any connected agent can list and
  read the vanilla textures in Nova's verified local cache (`nova.vanilla.list`,
  `nova.vanilla.texture`), see how an asset is selected and used (`nova.asset.relationships`), and
  validate saved files together with open unsaved drafts (`nova.pack.validate`). A baseline
  downloaded or repaired with this version also holds vanilla models, blockstates and item
  definitions, so vanilla parents resolve without setup; a verified vanilla source you add under
  **Models › Resource stack** takes precedence. Agents cannot download a version: add it in Nova (Resources ›
  Vanilla Baseline). Details: [MCP_ASSET_TOOLS.md](MCP_ASSET_TOOLS.md).
- **Guides.** Agents can read Nova's resource-pack guides, including `pixel-art` (`nova.guide.get`, or the MCP resources
  `nova://rules/<version>/<topic>`). Guides exist for Minecraft Java 1.21.11 only, checked against
  the official 1.21.11 client; other versions return "no verified guide".
- **Style notes.** **File › Project Properties › Edit style notes…** stores an optional style brief
  (theme, audience, palette, things to preserve) in `.nova/project.json`. Agents can read it but not
  change it, and it is not exported with the pack.

## Agent Session (ACP)

Open **Resources › Agent Session…**, search for **Agent Session**, or choose
**Open Agent Session…** from **MCP Integration**. Open a resource pack before starting a session.

Choose **Return to editor** between messages to work on the pack while keeping your conversation,
unsent message and access settings. The **Agent** button in the status bar shows the current
access level. Click it to return to the conversation. Closing the session window ends access.

To start from **Assets**, right-click a texture folder and choose **Create Pixel Art with Agent…**.
Nova selects that folder for you. You can prepare a chat preview before starting the agent.
Start a session when ready, review the message and choose **Send**. If you already have an
unsent message, Nova keeps it and returns you to the conversation.

Once the agent connects, choose a shortcut in the empty conversation or **Tasks…** under the
message box. Anything you've already typed becomes the description. You can edit it before sending.
With Nova tools connected, the welcome screen shows the active pack tab. **Retexture…** starts
a task for an open PNG. **Find related assets…** works with textures and models. Switch tabs
to change the suggested asset. Neither shortcut sends a request until you choose **Send**.

Use the target list to choose a different open tab without leaving the task. A prepared
request keeps its target when you return to the editor and switch tabs. If you close the
target, change its active layer or frame, or resize it, choose **Edit task…** to review
the target before sending. Selecting a different texture clears the previous image attachment.

Even if your agent never starts the MCP bridge, you can request a pixel art preview and make
variants in chat. Editing, open texture references and pack inspection require the bridge.
For **Create pixel art**, choose an existing folder, a new filename and the size.

- **Review in chat** asks the agent to reply with a drawing directly, without tool calls.
  Nova previews one inline PNG or a JSON palette and pixel rows at the requested size.
  Text-only agents can also return a complete static PNG as `{"pngBase64":"..."}` with
  raw base64 and no other fields. The PNG must fit within 45 KiB. In an
  editing session, **Open as draft** brings the preview into the editor. To use the drawing
  immediately, choose **Create set…**, pick a block or item and check the three proposed paths.
  **Create 3 files** writes the new PNG, model and blockstate or item definition together.
  Cancelling leaves the drawing in chat. With a read-only bridge, **Use with editing…**
  asks permission to restart the agent with editing access. Nova keeps your selected preview
  even if the agent forgets the conversation. Nothing opens or saves automatically.
  Choose **Make variant…** on a small preview to use its colours and
  pixel rows as the starting point for a new drawing. Nova suggests a separate name and keeps
  the result in chat by default.
- **Open as a draft** asks the agent to create the drawing in the editor in one call.
  Review it and press **Ctrl+S** when ready.
- **Save the new PNG to the pack** asks for one call that creates and saves just this texture.
  Both creation options require editing access.

When the agent creates the requested PNG through Nova, the reply shows a preview from the
editor. Choose **Show in editor** for an unsaved draft. For a saved PNG, choose **Create set…**
to prepare a matching block or item set. Check the suggested ID and files, then choose **Create**.
Nova reuses the PNG, so the agent can finish after drawing the texture.

Use **Presets…** to choose a common square size or match the open texture or chat preview.
In **Colours**, select **Use** to share the swatches shown. Choose **Active palette** for up to
the first 62 colours of your palette. Choose **Open texture** or **Chat preview** to sample
all its visible colours, including partial transparency, from an image up to 256 × 256 with
at most 62 colours. Sampling shares colour values only. To share a reference image as well,
check the separate reference option. For a chat preview with a fixed palette, Nova asks
the agent for just the pixel rows.

For **Create pixel art** or **Retexture the open texture**, you can **Include open texture as a
reference**. The thumbnail shows the size and format. If you opt in, Nova sends the visible
frame including unsaved edits. Agents that accept images receive a PNG up to 256 × 256 and
45 KiB, stripped of file metadata. Text-only agents receive exact pixel rows for textures up to
64 × 64 with at most 62 colours. Both formats skip a separate request to read pixels.
If you change the reference before sending, reopen **Tasks…** to review the new frame.

If Nova cannot preview a drawing, expand **Agent reply** to inspect the response. Choose
**Revise request** to restore the task and edit it before sending again. This works for recent
tasks in the same session while your message box is empty.

For a stamp, highlight or other detail, choose **Retexture the open texture** and **Review overlay
in chat**. The agent can return an inline PNG or indexed drawing without a tool call. Nova shows
the original texture, the transparent overlay and the result side by side. The result uses your
selection and layer settings locally. With editing access, choose **Apply to layer** to paint
it over the active layer within the current selection. Transparent pixels preserve the artwork
underneath. The edit stays unsaved and takes one undo step. If the texture, frame or layer has
changed since you sent the task, request a new preview. Overlays support frames up to 256 × 256.

For **Recolour a set of textures**, choose **All textures**, **Open tabs** or **This folder**.
Open tabs includes new unsaved textures in the pack. This folder shows the files directly
inside the folder shown below the list. Search by folder, filename or Minecraft ID. Check individual
thumbnails or use **Select matches** to add a group. Your selection persists across searches.
Press **Enter** to toggle a single match or **Down** to browse results and **Space** to check a row.
When **Select matches** is unavailable, hover over it to see why.
Turn on **Selected only** to review your picks and uncheck any you want to leave out. **Clear all** removes
all selections. The message lists every selected path. Each task can include up to 64 textures,
subject to space for opening more documents. Nova supplies the corresponding tool handles in order.
In editing mode the task asks the agent to recolour the group in one call and check a labelled
preview of up to 16 results. Chat shows before and after images for up to four changed textures,
using the same comparisons as **Agent Changes**. Choose **Review…** beside a texture to jump to
its latest comparison, or **Review changes** to inspect the full group before saving.

If the pack has style notes, **Review notes…** shows what **Include pack style notes** will attach.
It starts unchecked. Write or change these notes in **File › Project Properties**.

**Use in message** puts the request in the message box. The line below shows the task and any
selected references, palette or style notes. Edit the description at the bottom, or choose
**Edit task…** to change the settings. Changing the heading or selected paths directly converts
the request to a plain message and removes the task attachments. Undo restores them.
Use the Up arrow to recall a task within the same session. These messages guide the agent.
The session's access setting controls what Nova allows.

### Review a group of changes

Choose **Review changes** in Agent Session, **Agent Changes** on the MCP Integration Access tab,
or **View › Panels › Agent Changes**. Select an
asset to compare the original with the agent's version. **Open asset** takes you to its editor.
After you accept or reject an edit, Nova moves to the next pending asset.

Turn on **Pending only** to accept or reject the remaining edits without changing earlier decisions.
With the filter off, **Accept All** and **Reject All** also replace earlier decisions. Review
permission requests individually. Choose **Apply Decisions** when you're done. **Undo group** and
**Redo group** act on accepted edits to existing documents. Accepting a draft leaves it unsaved.

New documents stay outside group undo. For a new unsaved texture, choose **Close draft…** and
then **Discard** to remove it, **Save** to keep it in the pack, or **Cancel** to leave it open.

### Project context

Nova includes the current project handles with prepared tool tasks. **Mention the open asset** adds
its pack path and, when available, the asset ID and current revision. This lets the agent start
with the requested operation. If a revision changes, the agent must refresh it before editing.

The agent picker detects these agents on your PATH:

| Agent | Install | Nova runs |
| --- | --- | --- |
| OpenCode | `npm install -g opencode-ai` (Node.js and npm) | `opencode acp` |
| Claude Code | `npm install -g @agentclientprotocol/claude-agent-acp` (Node.js and npm) | `claude-agent-acp` |
| Codex | `npm install -g @agentclientprotocol/codex-acp` (Node.js and npm) | `codex-acp` |
| Google Antigravity | `winget install Google.AntigravityCLI` | `agy acp` |

If an agent is missing, choose **Copy install command**, run it in a terminal, then choose
**Check again**. Restart Nova Studio instead if you just installed Node.js, because the install
changed your PATH. Sign in with the agent’s advertised method or follow the login command shown
by Nova.

The Claude Code and Codex adapters moved from `@zed-industries` to `@agentclientprotocol` on npm;
the old packages no longer receive updates. If Nova finds an old adapter, the picker shows
**Update needed** and **Copy update commands** copies an `npm uninstall` for the old package
followed by the `npm install` for its replacement. The old adapter still starts if you need it.
Google replaced Gemini CLI with Antigravity CLI for individual accounts in June 2026; Gemini CLI
now answers them with "migrate to the Antigravity suite of products". Nova offers **Google
Antigravity** instead. If it finds only `gemini`, the picker shows **Update needed** and the
Antigravity install command. Sign in once with `agy acp --login` or the sign-in method Nova offers.
Gemini CLI still works with a paid Gemini Code Assist license or API key: choose **Custom**, the
`gemini` launcher, and the argument `--acp`.

**Custom** accepts an absolute path to an `.exe` or a standard npm `.cmd` launcher. Put arguments
containing spaces in double quotes. Nova resolves npm launchers to `node.exe` and their package
script. Nova saves the agent choice, custom path, and arguments in its settings.

- **Start read-only…** asks you to approve the program, project, and access. Only a bridge
  from that agent’s process tree can use the grant. **Allow editing…** asks separately and
  restarts the agent with access to edit and save in the pack. If the agent can load sessions,
  it continues the same conversation in the same folder; otherwise the new session does not
  remember earlier messages, and the confirmation says so.
- **Revoke access** leaves the agent running. **Stop session**, closing the window, switching
  projects, or the agent exiting ends the agent session and its Nova access.
- The agent starts in an empty temporary folder. Its file, shell, and web tools follow its
  settings. When the agent requests permission, Nova presents its choices in order, including
  any always-allow or always-reject options the agent supplies. Nova adds **Allow … for this
  session** (for example *Allow file edits for this session*): it allows the request, and Nova
  answers later requests of the same kind (file edits, commands, web fetches, and so on; an
  unclassified tool by its title) with the agent's allow-once option until the session ends. Other
  kinds still ask, and a new session asks again. A request the agent withdraws disappears.
- When the agent offers modes or settings (such as its model), pickers appear beside the
  session status. Choosing a mode that lets the agent act without asking (for example,
  bypass permissions, full access, or auto-approve) asks you first. Modes change only the
  agent’s own tools; Nova’s read-only or editing access stays as you granted it.
- The session status also shows the conversation title and, when the agent reports them,
  context use and cost.
- The conversation shows plans, collapsible reasoning and tool cards, and formatted replies.
  Tool cards name the kind of action and the files involved. Links the agent sends are shown
  without opening or fetching them. Outside an explicit pixel art preview, images and audio
  appear as a short note.
  Enter sends, Shift+Enter inserts a line break, and Up recalls previous prompts. Type `/` to
  list the agent’s commands. **Mention the open asset** adds the pack path of the document
  open in Nova to your next message. For an open texture, Nova also supplies its dimensions,
  active layer and frame, selection bounds and current tool handles. Attaching pixels is optional.
  **Cancel turn** asks the agent to stop its current response. Edits through Nova appear in
  **MCP Integration › Access › Latest operation**.
- **Show agent output** displays the last 16 KB of the agent’s standard error. Nova keeps that
  output and the conversation in memory and passes no connection code to the agent.

## Diagnostics

**Agent Setup › Run diagnostics** checks, without granting access:

- `nova-mcp.exe` exists next to Nova Studio and starts with only the Windows folders on `PATH`, as an
  agent with an unrelated `PATH` would start it;
- its version matches Nova Studio;
- its protocol self-test answers and declares its tools;
- the selected agent's configuration points to this `nova-mcp.exe`;
- whether an agent is connected right now.

These checks are local. Only **Client connected** on the Access tab shows a real agent session.

## Troubleshooting

- **The agent says the server failed or disconnected:** choose Allow in Nova Studio first, then
   start or reconnect the server; access stays on until you revoke it, so an agent that reconnected
   on its own needs no new Allow. The agent's log shows the reason, for example "Nova Studio has not
   offered a connection".
- **Configured for a different copy of Nova Studio:** you moved or reinstalled Nova Studio. Choose
  **Update Nova Studio…**.
- **Claude Desktop is running:** quit it from the notification area, then Check again.
- **An agent cannot create an asset:** the error names the cause and the pack-relative path at fault.
  `missing_directory` — the folder does not exist; Nova does not create folders, so create it in the
  pack first. `asset_conflict` — a file already uses the path; Nova never overwrites it.
  `unsafe_asset` — a folder on the path is a link, a junction or not an ordinary folder.
  `access_denied` — Windows refused access to that folder or file. `stale_index` with
  `details.reason` `stale_index_entry` — Nova's index listed a file that is no longer on disk; Nova
  re-indexes the project, and the agent retries after `nova.project.info` reports a new
  `indexRevision`.
- **Advanced:** instead of the automatic offer, a client can pass the code from **Copy connection
  code** in the `NOVA_MCP_CODE` environment variable.

## Uninstalling

Uninstalling Nova Studio does not change your agents. Remove their `nova-studio` entry yourself, or
they will report that it failed to start.
