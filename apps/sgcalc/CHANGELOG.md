# SGCALC revisions

Version format: `Rxx.yyy`.

- Major `xx` is raised only when explicitly requested.
- Minor `yyy` is incremented for every feature addition or bug fix.
- No program change means no version change.

## R02.003 — 2026-11-19

- The top menu bar ("1 File", "2 Edit", …) is yellow with blue text; the
  selected menu is the inverse.  The spacing follows the translated titles,
  so longer translations do not overlap.
- All alert/confirm messages translate their format before filling it in.
  Messages that were put together before drawing ("Folder: %s", the cell
  type line, the About lines, macro errors) are translated too.
- The standalone `build_sgx.sh` now sets `SGX_F_LOCALIZE` (the firmware
  build already did), so an external `sgcalc.sgx` follows the display
  language as well.
- New Japanese keys: "Version %s", "SGX ABI %u.%u", and the four macro
  build errors.

## R02.002 — 2026-11-16

- The status line is translated with the firmware's display language: `app_status` translates the
  format before filling it in (a finished line such as "Saved BOOK1.ods" never matched the table).
  Lines that were put together from two English pieces ("%s %s" with "Saved", "Cleared %s" with
  "the cell", "%s colour = %d", "Graph: %s") are now one format each, and "Run %d macro%s" became
  "Macros: %d. Run them all ..." so that every language can translate it. The 42 new strings are in
  all 28 locale files.

## R02.001 — 2026-11-16

- Renumbered from R01.007: the macros work, so the major number goes up (user's decision).
- From this version SGCALC is managed in the sgnano repository (`apps/sgcalc`). The old separate
  repository stopped at R01.006.

## R01.007 — 2026-11-15

- Macros: text cells headed `#!ruby`, `#!python` or `#!basic` (and the cells below them) run in the
  firmware's mruby, MicroPython or SG BASIC (SGX ABI 5.10 `macro_run`). The `Sheet` object reads and
  writes cells. New `Macro` menu: Run current, Run selection, Run all, Last error.
- IME in the cell editor (SGX ABI 5.9; Ctrl+Space, starts off), drop-down menus, GUI keys focus the
  menu bar, the menu key opens the cell's context menu, the function-key rows follow the modifiers.
- Mode 3 is opened without the lowres planes (SGX ABI 5.8) so the text plane gets all 30 rows.

## R01.006 — 2026-11-01

- Added a Mixed graph: the first numeric series is drawn as bars and the
  remaining series as lines.
- Added `Mixed` to the `F10` graph menu.
- Updated `graph_mixed.ods` to demonstrate Profit (bars) and Target (lines).

## R01.005 — 2026-11-01

- Row-number gutter now has the same bottom and right borders as data cells.
- Reserved the bottom three screen rows for a filer-style function-key bar
  and status line.
- Added the F1-F12 key bar with the same two-row layout as the filer,
  including `[SHIFT]` / `[CTRL]` / `[ALT]` display and modifier-specific
  labels/actions.
- Data grid is now 23 rows (5-27) to make room for the bottom bar.

## R01.004 — 2026-11-01

- Fixed the SGX startup hang: GCC folded the SDK's `malloc` + `memset`
  `calloc` implementation into a `calloc` self-call.  `build_sgx.sh` now
  compiles with `-fno-builtin-malloc`, so `calloc` calls `malloc` again.
- Fixed ODS round-trip of palette index 8 (the bright-side black) by
  preserving the `ce<fg>_<bg>` style name when the RGB matches.
- Added `make demos` and the `demo/` sample set (22 files) covering basic
  editing, formulas, formatting, graphs and CSV/ODS/FODS handling.
- Added `tests/check_demos.py` so `make test` also checks the demo files.

## R01.003 — 2026-11-01

- Added cell borders: bottom and right lines on every data cell.
- Added per-cell text and background colours (`Edit > Text color...` /
  `Edit > Background...`), using the 16-colour PC-98 palette.
- Added per-row heights (1..8 text rows) and multi-line text wrapping.
- Column width and row height now apply to the selected columns/rows.
- Added `F7` auto-fit: fits column widths and row heights to cell contents.
- ODS/FODS now saves and restores cell colours and row heights in addition
  to formulas and column widths. CSV remains value/formula-only.
- Added host UI regression checks for borders, colours, auto-fit and
  wrapped multi-row cells.

## R01.002 — 2026-11-01

- Added revision management: `src/version.h`, `VERSION`, this changelog,
  About display, and git tag `R01.002`.
- Finished graph drawing as a first-class feature:
  - Line, bar and pie charts in the 640x480 CLUT8 FB.
  - Explicit graph-range prompt (`Graph > Range...`), in addition to the
    current selection / used range.
  - Transparent text-plane labels for title, axis ticks, categories,
    series legend and pie percentages.
  - Redraw-last-graph, multi-series bar/line data, and pie "Other"
    aggregation.
- Added host UI regression checks for line, bar and pie graph screens.
- Added the operation manual (`MANUAL.md`).

## R01.001 — 2026-11-01

- Initial version: Lotus 1-2-3 style screen, cell editing, formulas,
  CSV / ODS / FODS loading and saving, and basic graph support.

## R02.004 — 2026-11-30

- A cell can carry a graph instruction: `#!graph line A1:C10`
  (`line` / `bar` / `mixed` / `pie`).  F10 on that cell draws the graph
  directly; the cell context menu also gets the matching graph item.
  The instruction is an ordinary text cell, so CSV / ODS / FODS keep it.
- F10 on a broken `#!graph` instruction shows a message instead of opening
  the graph menu.
- The screen composer now sends the cursor (or the active menu item) before
  the rest of the changed cells, so a moved cursor is not cleared before its
  new cell is drawn (2026-12-01).
