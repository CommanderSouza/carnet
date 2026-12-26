# Handoff: find in note

Branch `duet/find-in-note`, from `main` at 0.9.19. Written by a Duet session for Claude Code on Ricardo's machine.
`lucarne` and `carnet-android` have branches of the same name.

## Finished

- **Find in the open note**: Ctrl+F or the magnifier beside the edit/reading button. Enter and F3 go to the next match, with
  Shift to the previous one, and Esc closes. `Aa` matches the case. It starts with the selected text, when there is any.
  - Editor: the match is selected in the Markdown and scrolled to.
  - Reading view: every match is marked, the current one more strongly, also across bold and links.
  - Tables: it selects the rows that match.
  - The bar stays open when you change the note or the view. It hides in the graph and Cards views.

Where it is: `src/find.*` finds the matches, `src/window_find.cpp` has the bar. `reader_selection.*` and `table_view.*` are the
copies shared with Lucarne: both branches change them the same way, so merge both and keep them in step.

## Half done

Nothing. Replace was not asked for and is not there; Lucarne has it.

## The graph's Display button

It was a circle only on the phone, and is fixed in `carnet-android`. The desktop's already follows the corner setting.

## Checked

- It builds on Ubuntu, and `meson test` passes (7, one of them new: `find`).
- Seen in a headless sway with a small vault: the editor, the reading view, a `.csv` table and its text, a match far down, the
  bar's buttons by mouse, and a click on a line to edit it while the bar is open.

## Never tested

- On Umbriel with Noctalia, with his theme, fonts, scale and corner setting, or built by the PKGBUILD on CachyOS.
- With a very long note or a very big table.
- The version is not raised, and there is no release.

## To test

1. Ctrl+F in the editor and in the reading view, with a word that comes up far down.
2. A phrase that is partly bold, and one that runs into a link.
3. Change the note with the bar open, then Ctrl+E: the matches follow.
4. Click a line in the reading view to edit it with the bar open: what you type goes into the note, not into the bar.
5. Ctrl+F in a `.csv` with its rows and as text.
6. The bar with a narrow window and with corners at 0.

## Next step

Test the list above, merge together with Lucarne's branch, raise the version and release as usual.
