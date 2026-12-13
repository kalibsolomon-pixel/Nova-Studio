# First run

Choose **Getting started** on the first launch or press **F1** to search the guide.
Try a task like `safe fixes` or a shortcut like `Ctrl+S`.

## Open a resource pack

- **File › Open Resource Pack** (Ctrl+Shift+O) and choose the folder that contains `pack.mcmeta`,
  or **File › New Resource Pack** to create one for a chosen Minecraft Java version.
- For a new pack, the suggested folder follows your project name. Use **Browse** to choose a
  parent directory or enter a custom folder path to keep it independent of the project name.
- In **File › Project Properties**, edit the description or target version and choose **Save**.
  **Apply description and target** previews the formatted JSON before you save. **Revert fields**
  discards pending form edits. Edit structured descriptions directly in `pack.mcmeta`.
- Choose **View all** under **Recent packs** on the welcome screen or **File › Recent Projects ›
  Manage Recent Packs**. Use **Locate folder** to update a moved pack's location or **Remove
  from list** to forget it. Both actions leave the pack files untouched. While the list is
  open, **Ctrl+Z** undoes each removal or folder change, starting with the most recent.
- The **Assets** panel lists the pack's files. Double-click a texture, or select it and press
  Enter, to open it. Model JSON opens in the **Models / UV** panel. [Model preview guide](MODEL_PREVIEW.md)
- Type a filename or part of its path in **Search assets** to reveal a match in **Tree** or
  **Grid**. Use **Up** and **Down** to move between matches across folders. Press **Enter**
  to open the highlighted asset or **Esc** to clear the search and return to your starting folder.
- Use the menu next to the parent-folder arrow to jump up several folders at once. In **Grid**,
  the number beside the slider shows the thumbnail size in pixels.
- Right-click a texture, model, item definition or blockstate and choose **Copy Minecraft ID**
  to copy a reference such as `nova:item/apple`. Use **Copy relative path** for the full path
  inside the pack.

## Find anything: Ctrl+K

Press **Ctrl+K** (or **Help › Search**) and type what you want: `undo`, `layers`, `uv`,
`export animation`, `test in minecraft`, a setting such as `theme`, or a texture name. Use the arrow
keys and Enter. See [SEARCH.md](SEARCH.md).

## Create a linked block or item

Choose **Resources › Create Minecraft Asset…** and pick **Block set** or **Item set**.
Enter the ID of an existing block or item, such as `minecraft:diamond` for a diamond item.
Nova links the model, blockstate or item definition, and a starter texture. Resource packs
change the appearance of game content. Adding a new game ID requires support from the game or a mod.

Already have artwork? Right-click a saved PNG in Assets or its tab and choose
**Create Set from Texture…**. Nova fills in the texture reference and suggests an ID.
The original PNG stays untouched.

You can also check **Use an existing texture** in the creation window. If the pack already
has a matching texture, Nova fills in its ID. Choose **Browse…** or press **Alt+Down** in
the reference field to see the pack's textures or models. Type part of an ID to narrow the
list, then use the arrow keys and **Enter** to choose one.

Select a file in the preview to see its JSON or pixels. Choose what opens after creation, then
click **Create**. If any destination already exists, choose another ID or reuse an existing texture.
Press **F8** to check the pack for missing references.

Use **Resources › Related Assets…** to trace the model and texture links. Search by name,
folder or relationship. **Explore links** follows a reference without opening a tab. **Back**
restores your last filter, page and selection. For a missing texture, **Create texture…**
prepares a new PNG with the referenced ID. Review the path and size before creating it.

## Use one adjustment on several textures

Open an adjustment or filter and tune the preview. Choose **Use in batch…** to take those
settings into Batch Processor. The open canvas stays unchanged. The batch starts with saved
PNGs in the texture's folder. Check the target list because a canvas selection or layer
selection does not carry over. For an operation that needs a map layer, switch its height
source to **Luminance** or **Alpha bevel** first.

Add more operations or reorder them. **Preview samples** shows before and after images.
**Dry run** checks every target and destination without writing files. Changing a setting
clears the previous plan. **Issues only** shows conflicts and invalid targets when a plan
also contains ready files. This filter affects the results list. The batch still processes
every ready file. Review the plan and choose **Run batch** when ready.
The default output folder keeps your original PNGs intact.

## Workspaces

The workspace switcher in the application bar arranges the panels for **Essentials**, **Texture
Editing**, **Animation**, **Model Editing** and **UV Editing**. Switching workspaces never changes
your documents.

## Preferences

Open **Edit › Preferences** or use **Ctrl+K** to jump to a setting by name.

- **General** previews theme and accent colours as you choose them. **Cancel** brings
  back the original colours. You can also choose what happens at startup.
- **Editing** controls the pixel grid, Inspector tips and undo memory. To restore the
  default panel layouts, select **Reset all saved panel layouts on Apply** and click
  **Apply**. This returns you to Essentials and leaves your files open.
- **Vanilla textures** shows the shared cache location and disk usage. Use **Copy path**
  for the full folder path. Changes made in **Manage cached textures…** take effect
  immediately, even if you later cancel Preferences.

## Edit and save

- **B** pencil, **E** eraser, **Ctrl+Z / Ctrl+Y** undo and redo.
- In **Colours**, click a swatch for the foreground or right-click for the background.
  You can also move with the arrow keys and press **Enter** or **Shift+Enter**.
  **Ctrl+C** copies the focused swatch. **Copy hex** copies the foreground colour
  as `#RRGGBB`, or `#AARRGGBB` when it has transparency.
- Choose **Save as palette…** beside **Recent** to keep up to 16 colours, newest
  first. The named palette stays the same as you paint with new colours. If another
  window saves a change, open the palette menu, choose **Reload palettes from disk**
  and retry your edit.
- In **History**, select any step to see the texture at that point. **Go to saved**
  jumps to the last save while keeping later steps available through **Redo**.
  Making a new edit replaces the steps ahead of you. If the saved step leaves
  the history, the button becomes unavailable.
- Each row in **Layers** shows that layer’s pixels. The checkerboard marks transparent
  areas. Click the eye to hide or show the layer, or press **F2** to rename it.
- Drag a layer to reorder it. Right-click and choose **Move Layer to Top** or **Move Layer to Bottom** to move
  it across the stack in one step. To transform several layers together, **Ctrl**-click
  their rows and choose **Transform Selected Layers…**.
- **Ctrl+S** saves. Layered textures and animations keep an editable Nova document beside the
  pack; **Ctrl+Alt+E** (Update Minecraft PNG) writes the PNG that Minecraft reads.
- Choose **Animation › New Animated Texture…** to start with transparent frames. Choose
  a PNG path inside your pack, set the frame size, count and ticks per frame, and check
  the total duration and sheet size. **Create** opens the draft. **Ctrl+S** writes it.
- In the animation timeline, **Ctrl**-click individual entries or **Shift**-click a range.
  **Entry** changes their timing together. Enter **0** to use **Default**. **Mixed** means
  the selected entries have different settings. **Total** includes every repeat at normal
  game speed. The speed menu changes playback in the preview only.
- Choose **Animation › Export Minecraft Animation…** to check the sheet and its metadata
  before writing both files. Click a frame to enlarge it and click again to return to the
  sheet. Stripes mark unused cells. **Metadata** shows the JSON that will be saved.
  If the files have changed on disk, choose **Change destination…** to export a copy.
- If Nova Studio closes unexpectedly, it offers to recover unsaved work the next time you open
  the same pack.
- Missed a status message? Click the bell in the status bar or open **View › Activity**.
  Search up to 200 recent messages by name, time or keyword. Select one to see the full
  message and copy it.

## The resource-pack workflow

1. Open or create the pack.
2. Edit textures, animations and models. Nova Studio saves the Minecraft files in place.
3. **Resources › Validate Resources** (F8) lists problems such as missing textures or unsupported
   fields. In **Problems**, choose a category from **All issues** or type part of a filename
   and a message to narrow the list. Press **Enter** in the filter to select the first match.
   Open a malformed JSON issue to see the reported line highlighted in a read-only preview.
   **Ctrl+F** searches the source. Use **Reported line** to jump back to the issue.
   **Apply Safe Fixes** affects only the matching issues. Exported reports include all validation
   issues, even those hidden by your filters.
4. **Resources › Test in Minecraft…** (Ctrl+Shift+M) prepares a managed Minecraft Java Edition
   1.21.11 runtime the first time (a download you confirm), copies the pack into it and starts the
   game. **Sync Test Pack** (Ctrl+Alt+M) updates the running game after more edits and reloads its
   resources for you, then reports the reload time and any resource warnings. Look for the
   **Minecraft** source in **Problems**, or open the findings in **Test in Minecraft**.
   Double-click a warning or select it and press Enter to open its linked pack file.
   To sync automatically as you save, enable **Sync and reload while Minecraft is running**
   under **Advanced** in **Test in Minecraft**. Nova waits about 1.5 seconds after the last pack
   save. If another document still has changes to write to the pack, the status bar names it.
   **Reload in Minecraft** (Ctrl+Alt+R) reloads without syncing. **Compare Icons…** in the Test in Minecraft
   window has the running game draw inventory icons and shows them beside Nova's, with a pixel
   difference for each. Nova Studio never asks for or stores your Microsoft or Minecraft account
   credentials.
5. **File › Export Minecraft Pack…** writes a clean copy of the pack to a new folder, ready to zip
   and share.

## AI agents

To let an AI agent work with the open pack, see [Agent Session](MCP_SETUP.md#agent-session-acp).
Once connected, choose **Tasks…** to prepare a pixel art request, find related assets or check the
pack. Review the message before sending. A new session starts with read-only access.
