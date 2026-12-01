# Carnet

Carnet is a native Wayland notes app for the Noctalia desktop, laid out like Obsidian and
working on the same vaults. A *carnet* is a notebook. The icon is a gold notebook with a ribbon
bookmark on an indigo disc, alongside Lucarne, Lueur, Veilleuse, Rossignol, Clarté, Cadastre,
Vigie, Sillage, Diapason, Gigogne and Luciole.

It uses the pinned Noctalia UI toolkit from Luciole (with Lucarne's editor patches and a live
preview patch that measures the caret from the formatted text), without
GTK or Qt. It appears as **Notes** in launchers; its app ID is `local.carnet.Notes`.

## Obsidian compatibility

A vault is a plain folder of Markdown files, and Carnet keeps it exactly as Obsidian does, so
the same vault works in Obsidian on a phone and in Carnet here:

- Notes are `.md` files saved as typed, frontmatter included. Nothing is converted.
- `[[Wikilinks]]`, `[[Note|alias]]`, `[[Note#Heading]]` and `![[embeds]]` resolve like
  Obsidian's (exact path first, then by note name). Following a link to a missing note
  creates it.
- Bookmarks are read from and written to `.obsidian/bookmarks.json`, groups included.
- Daily notes follow `.obsidian/daily-notes.json` (folder, Moment.js format, template).
- Deleted notes go to the vault's `.trash` folder, as with Obsidian's own trash.
- Carnet's own state (open tabs, sidebar) lives in `~/.local/state/carnet/settings.json`,
  never inside the vault.

## The window

- **Ribbon** (far left): quick switcher, graph view, today's daily note, command palette.
- **Sidebar**: Files, Search and Bookmarks, chosen at its top; the vault switcher at the bottom
  left lists Carnet's and Obsidian's vaults and can open any folder as a vault.
- **Tabs** in the header, one note each, with back and forward history; the menu at their right
  end lists open tabs, closes them all or bookmarks them.
- **Right sidebar** (toggle at the top right): backlinks and unlinked mentions, outgoing links,
  all tags with counts, all properties, and the note's outline (click a heading to jump to it).
- **Graph view** (ribbon or command palette): every note and the links between them. Drag to
  pan, scroll to zoom, hover to light a note's neighbours, click to open it.
- **Edit / Reading** toggle (Ctrl+E): the editor works like Obsidian's live preview, with
  headings, bold, italic, links, highlights, code and tasks shown formatted and their Markdown
  marks hidden except on the line being edited (a setting turns this off); reading view
  renders headings, lists, clickable tasks, callouts, quotes, tables, code, properties and
  links.
- **Right-click in the editor**: add a link or an external link; Format (bold, italic,
  strikethrough, highlight, code, math, comment, clear); Paragraph (bullet, numbered and task
  lists, headings 1–6, body, quote); Insert (footnote, table, callout, rule, code and math
  blocks); cut, copy, paste and select all. Formats toggle: applying one twice removes it.
- **Status bar**: backlinks, words and characters.
- **Settings** (the gear at the bottom of the sidebar): font and size for the editing view and
  for the reading view, and readable line length.
- Notes save by themselves shortly after typing stops. Changes made by other apps (Obsidian,
  a sync client) are picked up within two seconds.

| Shortcut | Action |
| --- | --- |
| `Ctrl+N` / `Ctrl+O` / `Ctrl+P` | New note / quick switcher / command palette |
| `Ctrl+E` | Toggle reading view |
| `Ctrl+Shift+F` | Search all notes |
| `Ctrl+T` / `Ctrl+W` / `Ctrl+Tab` | New / close / next tab |
| `Alt+←` / `Alt+→` | Back / forward |
| `F1` / `F10` / `F11` | Shortcuts / command palette / fullscreen |

## Roadmap

1. **Done (0.1)**: the layout above, editing, reading view, search, bookmarks, quick switcher,
   command palette, daily notes, right sidebar panels, graph view.
2. **WebDAV sync** (Nextcloud): built in, bidirectional, on start and after changes. It will
   follow the model of the Obsidian Nextcloud Sync plugin (SHA-256 hashes, file IDs and ETags,
   three-way merge of Markdown, mass-delete guard) so both stay in step through the server.
3. **Canvas** (JSON Canvas, the format Obsidian uses).
4. **Bases**, outline, tags pane, templates, link updates on rename.

## Build and run

```sh
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
./build/carnet --vault ~/some/vault
```
