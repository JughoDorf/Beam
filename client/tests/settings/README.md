# Adaptive Windows settings test

Build in an MSVC x64 environment with Qt 6.5 or newer (Core, Gui, Qml, Quick,
QuickControls2, Network, Test) and the client's SDL2 SDK available:

```bat
mkdir settings-test
cd settings-test
qmake C:\path\Beam\client\tests\settings\settings_test.pro
nmake release
set QT_QPA_PLATFORM=offscreen
set QSG_RHI_BACKEND=software
release\beam-settings-test.exe C:\path\Beam\client\app\gui C:\path\Beam\client\app\languages\qml_ru.qm
```

The translation argument is optional. Repeat with `QT_SCALE_FACTOR=1.5`
and `QT_SCALE_FACTOR=2` in separate output folders. The test writes screenshots
to its current directory.

The fixture loads the production settings QML and real StreamingPreferences.
Network, EasyTier, gamepad and display services are stubs; preferences use a
temporary INI directory. It does not connect to or change an installed Beam.

Appearance checks run first in every invocation. Fresh profiles default to
Neo-Swiss plus System; explicit classic/Swiss light/dark preferences and the
original light-only Swiss preview migrate without changing their appearance.
The fixture emits the native QStyleHints color-scheme signal to exercise the
production connection and actual BeamStyle.qml palettes; it does not set a
Qt color-scheme override or change the Windows theme. It checks light/dark
notifications, duplicate events, manual-mode independence, persistence of all
three choices, the compatibility bool setter, and preservation of both stream
profiles plus opaque host/account/session settings. Pass `--appearance-only`
to run just these isolated checks. Layout tests continue to choose their manual
palette using `--light` and `--swiss`; repeat all four combinations for the
complete rendering matrix. The settings interaction also verifies the System
choice remains selected while native dark/light notifications arrive.

It checks all six categories at 900×600, 640×480 and 480×360: horizontal
control bounds, group overlap, adaptive navigation and unloading inactive
pages. Browsing must preserve every preference, including HDR on an
unsupported test display, disabled frame pacing and custom bitrate/FPS.
It also exercises keyboard capture clicks, focus scrolling, a user bitrate
change, persistence, separate Full/Work profiles and access to the EasyTier
dialog. These tests do not measure video latency or WAN connectivity.

Network adaptation checks cover its enabled default, explicit disabling,
persistence and restoration without changing the chosen bitrate or FPS.

BeamPiP checks cover the off default, settings and preconnection switches,
persistence without changing the main video profile, and the production toolbar
at widths 640/760/900/1040/1280. Only navigation predicates are stubbed in that
toolbar fixture; its layout, labels and preference bindings come from main.qml.

The production quality panel is exercised through mouse and keyboard selection:
resolution and FPS stay independent, custom values remain visible, automatic
bitrate updates and manual bitrate preservation are checked. The FPS dropdown and
panel must fit a 480-pixel-tall window. Search hints stay inline on focus;
unchecked sound uses a muted icon and neutral mouse-focus border while keyboard
focus stays visible. Card fixtures verify filtered actions use the source row,
lazy menus open next to the three-dot button, and offline cards fade with a sleep
icon. Screenshots include the quality selectors, context menus and full home page.

The settings refresh also verifies compact resolution/FPS fields in two columns
or a single column at 480 pixels, numerical resolution labels, separate display
cards, cancellation of the original custom-mode dialogs, and an explicit return
from manual to automatic bitrate. Menu width is capped at 248 logical pixels and
an offline-host menu is rendered separately. Extracted card translations retain
their production PcView context, so the Russian catalog measures real captions.
