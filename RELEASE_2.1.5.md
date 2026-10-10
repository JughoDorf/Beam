# Windows client 2.1.5 — corner-docked BeamPiP

BeamPiP uses a rounded video card with a small bottom caption. Close/detach
controls appear on hover; preview opacity returns to full on hover. Dragging the
card docks it to the nearest of four owner-window corners with a short animation.
The anchor follows owner movement, resizing and DPI changes. Only the four
corners resize the card; the opposite corner stays fixed during the gesture and
the video keeps its aspect ratio. Tiny owners constrain the card and hide caption
buttons if they cannot fit; the Beam menu remains available.

The hidden QML helper starts as a tool window. The SDL preview source and native
pane remain tool windows without taskbar entries. Detaching restores one ordinary
resizable taskbar window. DWM scales a fixed decoder surface; no cross-process
parenting, decoded-frame copies or decoder resize occurs during preview gestures.
The auxiliary audio role from 2.1.4 remains active after detach and display changes:
only the main stream opens a playback device. Server 2.1.1 is still needed for
authenticated auxiliary notification suppression.

Validation: Release build and unpacked installer/stage hashes; exhaustive geometry
at 100–300% DPI and tiny owner sizes; native popup/region, four-anchor dragging,
opposite-corner resize, edge movement, opacity, caption controls and lifecycle
tests. Real loopback hardware-video tests cover 450 resize gestures, all four
anchors, helper taskbar eligibility, close/detach/owner-exit, audio endpoints,
notification suppression, invalid parent channels and survival of the main stream.
Strict compositor pixel checks stay enabled. Upstream baseline confirms 59 media
files and seven encoder option sets; primary media/network implementations are
unchanged. Only one physical monitor is available: exchange of two distinct
physical monitors still needs hardware acceptance. Stress runs are functional
tests, not a matched performance benchmark or a guaranteed frame-rate result.

Unresolved user report: all remote audio is distorted even without PiP; AnyDesk
was concurrent with Beam, and the remote server froze completely and required
power-off. The cause is unconfirmed. Suppressing helper playback does not establish
a fix for this separate server problem. A read-only post-reboot diagnostics package
is prepared locally for the affected server. This build is a local test artifact;
website downloads have not been updated and it is not a confirmed stable release.
