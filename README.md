# Carnet

Carnet is a native Wayland notes app for the Noctalia desktop, laid out like Obsidian and
working on the same vaults. A *carnet* is a notebook. The icon is a gold notebook with a ribbon
bookmark on an indigo disc, alongside Lucarne, Lueur, Veilleuse, Rossignol, Clarté, Cadastre,
Vigie, Sillage, Diapason, Gigogne and Luciole.

It uses the pinned Noctalia UI toolkit from Luciole (with Lucarne's editor patches), without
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

- **Ribbon** (far left): quick switcher, graph view, cards, today's daily note, command palette.
- **Sidebar**: Files, Search and Bookmarks, chosen at its top; the vault switcher at the bottom
  left lists Carnet's and Obsidian's vaults and can open any folder as a vault.
- **Tabs** in the header, one note each, with back and forward history; the menu at their right
  end lists open tabs, closes them all or bookmarks them.
- **Right sidebar** (toggle at the top right): backlinks and unlinked mentions, outgoing links,
  all tags with counts, all properties, and the note's outline (click a heading to jump to it).
- **Graph view** (ribbon or command palette): every note and the links between them. Drag to
  pan, scroll to zoom, hover to light a note's neighbours, click to open it.
- **Edit / Reading** toggle (Ctrl+E): the editor shows the Markdown with colours; reading view
  renders headings, lists, clickable tasks, callouts, quotes, tables, code, properties and
  links.
- **Cards View** (ribbon or command palette): every note as a card with its title and first lines,
  like Google Keep, in as many columns as fit. Bookmarked notes sit in their own section on
  top, the rest follow from the most recently changed. Filter at the top; click a card to open
  it, right-click for the note menu.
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

## Sync (WebDAV)

Settings › Sync connects a vault to a WebDAV folder, such as Nextcloud's
`https://cloud.example/remote.php/dav/files/USER/Notes`. Carnet syncs when the vault opens, a
few seconds after changes (yours or another app's) and every three minutes for changes made
elsewhere; **Sync now** runs it at once.

- Two-way, on the model of the Obsidian Nextcloud Sync plugin: each file is compared by its
  SHA-256 hash here and its ETag on the server against the last sync.
- A note changed on both sides is merged line by line; if both changed the same lines, the
  server's version is kept beside yours as "Note (conflict DATE).md". Nothing is lost.
- Deleted on one side means deleted on the other; files removed here go to the vault's
  `.trash`. If a sync would delete more than a quarter of the files, it stops and waits for
  **Sync now**.
- Hidden folders (`.obsidian`, `.trash`) are not synced. The password stays in the system
  keyring; the address and user are in `~/.local/state/carnet/sync.json`, and the sync state in
  `~/.local/state/carnet/sync/`.
- Do not let desktop Obsidian sync the same vault at the same time; a phone with the Nextcloud
  plugin is fine, as both meet only on the server.

## Roadmap

1. **Done (0.3)**: everything above.
2. Later, if wanted: Obsidian canvas and bases files, link updates on rename, templates.

## Package

The Arch package is **carnet-notes**: the AUR already has an unrelated `carnet`. The app, its
`carnet` command and its files keep the Carnet name, and the package conflicts with the AUR one
because both install `/usr/bin/carnet`.

## Build and run

```sh
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
./build/carnet --vault ~/some/vault
```
