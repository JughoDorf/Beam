# Adaptive Windows settings test

Build in an MSVC x64 environment with Qt 6 (Core, Gui, Qml, Quick,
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

It checks all six categories at 900×600, 640×480 and 480×360: horizontal
control bounds, group overlap, adaptive navigation and unloading inactive
pages. Browsing must preserve every preference, including HDR on an
unsupported test display, disabled frame pacing and custom bitrate/FPS.
It also exercises keyboard capture clicks, focus scrolling, a user bitrate
change, persistence, separate Full/Work profiles and access to the EasyTier
dialog. These tests do not measure video latency or WAN connectivity.

BeamPiP checks cover the off default, settings and preconnection switches,
persistence without changing the main video profile, and the production toolbar
at widths 640/760/900/1040/1280. Only navigation predicates are stubbed in that
toolbar fixture; its layout, labels and preference bindings come from main.qml.
