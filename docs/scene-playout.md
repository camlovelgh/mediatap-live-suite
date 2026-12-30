# MediaTap Playout scene source

This integration uses upstream MediaTap Live Suite v1.0.0 as its base. The
dock and existing MediaTap OBS hotkey IDs now drive the same scene source.
The playlist editor retains seek, drag-and-drop, context actions and JSON
backup. Applied items retain their gain, enabled selection and cue delay.

Add **MediaTap Playout** to an OBS scene. Either add files in its source
properties or choose the source in the dock's scene-source panel and use
**편성 적용** to copy the current playlist and repeats. This is an explicit
copy. Editing the original playlist does not change a source already on air.

In Studio Mode, placing the configured scene in Preview prepares its first
frame silently. Promote it to Program to cue playback after the transition
and any configured cue delay. The existing Preview Cue hotkey can select a
unique scene containing the selected source. A source already in Program starts in silent standby.
Use its source media control or the dock's scene-source play button. A
completed playlist keeps the last video frame and emits no more media audio.

## Live edits and return

Edit the dock playlist, then click the teal **편성 적용** button. During
playback or pause the dock asks for confirmation. The active decoder keeps
playing, even if its row was removed. The newest confirmed edit becomes the
schedule at the next item boundary. A rejected edit leaves playback unchanged.
The active row uses its stable item ID and is highlighted independently of selection.

The default completion is a silent hold on the last frame. To return on normal
completion, choose the end action and an OBS scene in settings before applying
the playlist. The scene is stored by UUID. Invalid destinations leave the last
frame on screen. Automatic item fade defaults to 300 ms and uses a fade through
black. Automatic scene-return fade defaults to 1 second. Named return transitions
use the OBS transition settings. The scene-source item switches for non-fade
effects are cuts, while the legacy dock can use OBS scene transitions.

## PA with SJ-Audio Router

Register **MediaTap Playout** in SJ-Audio Router's **＋ 미디어 추가**, or add
its filter manually to the scene source. Choose the speaker or audio interface
in Router, which owns the PA endpoint and levels. For scene sources, MediaTap
changes the filter's PA switch and the source's broadcast track assignment,
and disables native OBS monitoring to avoid a duplicate PA feed. Without an
enabled Router filter the dock asks for registration before switching to a PA
mode. Existing broadcast track assignments are restored on leaving PA-only.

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
