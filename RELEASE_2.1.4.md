# Windows client 2.1.4 / server 2.1.1

Opening a BeamPiP preview or an additional monitor window no longer announces
another connection/disconnection on the server. The client supplies its primary
channel; the server accepts this exception only while a channel belonging to the
same authenticated device certificate is running. Regular connections and account
silent/global notification settings keep their existing behavior. Update both
Windows client and server for this exception; older clients retain normal notices.

Additional windows leave the local cursor free to reach the caption and resize
borders. Detaching PiP restores the ordinary resizable window, releases mouse
capture, removes preview-only native styles and stops further mailbox events from
recentering it or consuming input. Its renderer still stops before native window
changes, preserving the previous fix for DXGI resize hangs.

PiP and additional windows use audio callbacks that discard samples without
opening a playback endpoint or an Opus decoder. Audio stays in the primary window,
including after PiP detaches or restreams. The auxiliary media menu explains this
and cannot turn on duplicate playback. Primary audio and the original media/network
implementation are unchanged.

Validation: Release builds and unpacked installer payloads; notification policy
matrix including assigned-user/global precedence and auxiliary exceptions;
rejected unknown, self, malformed and expired parent channels; simultaneous real
120-FPS primary/30-FPS auxiliary streams on an isolated loopback fixture; Windows
audio endpoint enumeration confirming main playback and no helper endpoints;
ordinary and detached window movement; 450 real-video resize gestures across
close, detach and owner-exit; primary survival; source baseline checks for 59 media
files, seven encoder option sets and the original transport.

After the screenshot picker was closed, the complete lifecycle suite passed in
default strict mode, including desktop pixel readback of hardware-decoded video
in all three DWM preview lifecycles. The native window suite also passed its
compositor pixel check. Only one physical monitor is available in this fixture;
selection/exchange of two distinct physical monitors still requires hardware
acceptance. These are functional stress checks, not a matched latency benchmark.

Installers are local test artifacts. Website downloads remain client 2.1.3,
server 2.1.0; Android and EasyTier module versions are unchanged.
