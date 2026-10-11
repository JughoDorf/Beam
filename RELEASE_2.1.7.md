# Windows client 2.1.7 — Parsec-style session menu; BeamPiP follows the window

Session menu: the Beam button is a white rounded tile with the logo (slightly translucent at
rest). Opening it keeps the tile in place and shows a dark menu beside it, to the right or the
left depending on room: line icons, shortcut hints on the right, check marks for state, and
"Отключиться" in red below a separator. The header shows the stream size and FPS and the
Ctrl+Alt+Shift+B hint. "Экраны" and "BeamPiP" open a side panel on hover or with →/Enter;
←/Esc close it and the arrow keys stay within the panel. Windows too small for a side panel
keep the previous single panel with a back row. Former "Управление" and "Изображение и звук"
items moved to the root (hide button, fullscreen, sound on/off, view only, statistics).
Clicking the tile or outside the menu closes it. Rendering uses QPainter with cached panels,
shadows and tile, painted straight into the SDL surface: 1.4 ms per hover redraw at 100% DPI,
6.4 ms at 300% (the video is presented on its own thread).

BeamPiP: the preview used to stay put while the session window was dragged by its title bar
(Windows runs a modal move loop and Session's event loop, including poll(), waits for the
release). The owner now follows the session window through EVENT_OBJECT_LOCATIONCHANGE (a
WinEvent hook limited to its own thread), which Windows also delivers inside the modal loop,
so the preview moves and re-docks immediately, including frame resizing. A window-procedure
subclass was tried first and rejected: SDL3 restores its own window procedure.

Validation: tests/overlay — 536 menu layouts at 4 window sizes × 4 DPI on both sides of the
launcher, with and without a side panel (rows inside the surface, clickable, no overlap, tile
kept or deliberately covered only in tiny windows), launcher tile and alpha; responsiveness
bar_performance — launcher loads no font, cached by size/hover, open menu redraw budget;
PiP — the new move/resize test failed on the old code and passes now, with every earlier PiP
test. Client 2.1.7 Release build without new warnings; packages verified 762/762 (payload equals
stage and the tested binaries, inner installers byte-identical, no private files). In a real
loopback session the new launcher tile is drawn; opening the menu there needs real mouse input
(SDL3 reads buttons from raw input), so it was checked with the production renderer, not live.
Local test artifacts only; the website and public releases are not updated.
