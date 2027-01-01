# Ray tracing status

1 January 2027, branch `feature/rt`. US game (BCUS98119), tested on an RX 9070 XT.
"Seen in game" means the player confirmed it or the log shows it. Causes marked "guess" are not proven.

## What works

- **Whole loaded city in ray tracing.** Shapes and positions are read from the game's memory (about 8 map tiles at a time, up to about 47,000 pieces in reach of the effects). In the debug view up to 85% of the picture matched what the game draws (seen in game).
- **Camera position** in the city is found every frame from the game's own draws; 80-99% of the matching draws agree to a centimetre (log).
- **Ray traced AO and street lamp shadows** run with the city.
- **Sun shadows** run with the city, but are not steady yet (see below).
- **People and vehicles** looked fine in the last test. They are still captured from the game's drawing each frame.
- City pieces are no longer rebuilt every frame. Loaded but hidden pieces are detected and left out.

## What's broken

Player's report from the last run (1 January):

1. **Shadows still pop in and flicker, worst on Cole.** Guess: his animated model is not captured reliably.
2. **Buildings look odd:** they seem to appear as you approach. Cause unknown.
3. **Low health, while being shot at:** only the area around the aim reticle looked patched. Cause unknown; needs a recording.
4. **Frame rate 35-55** by eye; the log shows about 35-62.

Known limits:

- Fences, leaves and other cut-out textures cast no ray traced shadow.
- New areas can take a couple of seconds to join in.
- Beyond the loaded tiles there are only the game's low-detail buildings.
- Only the US game is supported: the tile list and object types come from it.

## Files changed

In `ps3recomp/libs/video/` unless noted. Since the last commit (`df0afe3`):

| File | Change |
|---|---|
| `rsx_rt_city.cpp`, `.h` | Reads the city, its live positions and vehicles from game memory |
| `rsx_rt_city_tiles.h` (new) | List used to tell which map tiles are loaded |
| `rsx_rt_geo.cpp`, `.h` | Puts the city in the ray traced scene, finds the camera, leaves out hidden pieces |
| `rsx_d3d12_backend.c` | Skips capturing draws the city already covers |
| `RT-STATUS.md` (new, top folder) | This file |

Already committed: `rsx_rt.*` (setup), `rsx_rt_ao.*` (AO and shadows), `rsx_rt_light.*` (sun and lamps), `rsx_dlss.cpp`, `ps3recomp/CMakeLists.txt`, `build-rt.ps1`.

## Settings used in the last test

`RT_CITY=2  RT_AO=1  RT_LAMPS=3  RT_LAMP_LENGTH=40  RT_SHADOW=3  RT_CASTERS=0`

`RT_CITY_VIEW=1` on its own shows the debug colours: green matches, red is too near, blue too far, black nothing.
Log: `infamous-recomp/build-rt/play.err.log`.

## Next step

**Find out why Cole's shadow flickers.** Log each frame whether his model was captured and where it landed, then fix what that shows. A recording of Cole standing still, then walking, would help.

After that: buildings appearing on approach, the low-health picture, frame rate. Later: AMD Ray Regeneration and DLSS Ray Reconstruction, reflections, bounced light, F2 menu entries.
