# Search (Ctrl+K)

Use Search to run commands, change settings and open textures or models from your pack.

- Open it with **Ctrl+K**, **Ctrl+Shift+P**, **Help › Search** or **View › Search…**, from any
  workspace.
- Type part of a name, a related word or a shortcut. Matching ignores case: `export animation`,
  `minecraft`, `layers`, `opacity`, `uv`, `undo`, `mcp`, `appearance`, `ctrl+z`, `f8`.
- **Up/Down** and **Page Up/Page Down** move through results, **Enter** runs the selected result,
  **Esc** closes Search.
- Choose **Actions**, **Textures**, **Models** or **Open tabs** in the **Everything** menu to narrow the list.
  **Ctrl+Tab** cycles through these choices and keeps what you typed. **Actions** includes tools,
  settings, workspaces and panels.
- For assets, try a filename like `ruby_ore.png`, a pack-relative path or a Minecraft ID like
  `nova:block/ruby_ore`. **Assets**, **Search** and **Open tabs** also accept a full path
  copied from File Explorer inside this pack. Check the folder beside the filename to
  distinguish matching names. Thumbnails load as you scroll. Animated textures show
  the first frame in playback order. Open textures show the current frame, including
  your unsaved edits.
  In **Everything**, assets appear after two characters. **Textures** and **Models** show the
  number of matches and load more rows as you scroll. Leave the search field empty to browse
  the entire category.
- Packs with a vanilla baseline also have a **Vanilla textures** category. These textures
  appear in **Textures** and **Everything** with a Vanilla label. Opening one leaves your pack
  unchanged. When you save your own version, Search shows that file in its place.
- **Ctrl+P** opens **Open tabs** directly. Search by filename, folder or `unsaved` to switch to
  a document in its current editing state. A dot marks tabs with unsaved changes. When tabs
  share a filename, their labels include the folders or namespaces that distinguish them.
- Right-click a document tab and choose **Reveal in Assets** to see its folder, even if the
  panel is hidden or filtered. The menu also lets you copy the path or Minecraft ID and
  explore **Related Assets** without switching tabs.
- Choose **Close Other Saved Tabs** to keep the tab you right-clicked and any unsaved
  work. **Close Saved Tabs to the Right** leaves the tabs on the left open too.
  The number beside each command shows how many tabs it will close.
- **Ctrl+Shift+T** reopens the last closed tab in its previous position. Repeat to go back
  through up to 20 tabs in this workspace. Reopening loads the saved version. Any changes
  you chose to discard stay discarded.

## Find a keyboard shortcut

Press **Ctrl+/** to open **Keyboard Shortcuts**. Search by command, menu or key.
For example, `file reopen` and `Ctrl Shift T` both find **Reopen Closed Tab**.
Press **Enter** to browse the results with the arrow keys. **Ctrl+F** returns to the
search field. **Esc** clears the search, then closes the window when the field is empty.

## Use a Search result

| Result | What Enter does |
| --- | --- |
| Command | Runs the same command as the menu item. |
| Tool | Selects the tool. |
| Workspace | Switches workspace. The active one is marked *(current)*. |
| Panel | Shows the panel and brings it to the front. It never hides a panel. |
| Setting | Opens Preferences (or the panel that holds the control) with that setting selected. |
| Asset | Opens the texture or model. |

Commands that cannot run right now stay in the list, marked **Unavailable**, with the reason below
the list, for example "Open a texture to use this command."

Search reads the menus as they are when you open it, and assets from the project index Nova Studio
already keeps, so it never scans your disk while you type.
