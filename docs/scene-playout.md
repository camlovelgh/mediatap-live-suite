# MediaTap Playout scene source

Add **MediaTap Playout** to an OBS scene. Either add files in its source
properties or choose the source in the dock's scene-source panel and use
**편성 적용** to copy the current playlist and repeats. This is an explicit
copy. Editing the original playlist does not change a source already on air.

In Studio Mode, promote the prepared preview scene to Program to cue playback
after the transition. A source already in Program starts in silent standby.
Use its source media control or the dock's scene-source play button. A
completed playlist keeps the last video frame and emits no more media audio.

The PA device is the OBS monitoring device. Select the hardware output under
OBS **Settings → Audio → Advanced → Monitoring Device**. The dock shows its
name. Select PA + broadcast, broadcast only, or PA only in the dock.
Returning from PA only restores the previously assigned broadcast tracks.
Keep PA monitoring out of any desktop-audio loopback used by the stream.

## Dock layout

The status and three clocks stay at the top of the dock. At 680 pixels and
above, the playlist is on the left and transport, PA routing and the audio
meter are on the right. At narrower widths, the controls move above the table
and the table hides its index, transition and subtotal columns. Playlist-wide
timing and the current clip countdown remain visible. Use the gear button
for repeat, transition and return settings.

## Verification

Build through the project's OBS 33 / Qt 6 CMake setup. The
`tests/scene-playout-smoke.cpp` harness links to libobs and Qt Core on Windows
and accepts the OBS bin directory and one short local video with audio.
Launch from the OBS bin directory so libobs can find its effects. It uses
real FFmpeg decoding and feed callbacks, with simulated frontend scene
transition events. Physical PA output and interactive Studio Mode operation
require an OBS desktop and audio interface check.
