# Test harness

Everything here runs unattended from a plain PowerShell on Windows. No IDE,
no manual steps.

## Prerequisites (already on the dev machine)

| Tool | Where | Notes |
|---|---|---|
| MSVC x64, CMake, Ninja | Visual Studio 2022 Build Tools | `tools/env.ps1` finds them via vswhere |
| SDL3 | fetched by CMake (`cmake/Dependencies.cmake`) | pinned to `release-3.4.20` |
| DOSBox Staging 0.83.1 | `tools/bin/dosbox-staging/` (git-ignored) | only for reference runs of the original |
| Original game | `SCREAMER/` (git-ignored) or `$env:SCREAMER_DATA` | never committed |
| Ghidra 12.1.4 | `ghidra_12.1.4_PUBLIC/` (git-ignored) | run via `tools/ghidra-headless.ps1`, which selects Temurin JDK 21 (default JAVA_HOME is Java 8) |
| Python 3.14 | `py -3.14` (not on PATH as `python`) | for data-parsing scripts |

## Build, run, test

```powershell
.\tools\build.ps1                    # debug build -> build\debug\bin
.\tools\build.ps1 -Preset release
.\tools\test.ps1                     # build + all tests
.\tools\test.ps1 -Label render       # labels: unit, render, smoke, gamedata
.\tools\run.ps1                      # windowed
.\tools\run.ps1 --headless --frames 140 --screenshot artifacts\shot.png
```

`screamer.exe` options useful for automation:

| Option | Effect |
|---|---|
| `--headless` | SDL `offscreen` video driver, software renderer, dummy audio. No window appears. |
| `--frames N` | Run exactly N simulation frames, then exit. A frame is 2 ticks of the original's 100 Hz clock (`src/core/sim_clock.h`); headless runs advance exactly 2 ticks per loop, so output depends only on N, never on timing. |
| `--scene NAME` | `title` (the title screen from the game files; the default when they are found) `track` (a track drawn by the new 3D renderer) or `testpattern`. The tests use `testpattern` so they run without game data. |
| `--track NAME` | Track for `--scene track` (default `MAP2`, loaded from `GFX/<NAME>L.DAT`). |
| `--camera X,Y,Z,YAW,PITCH[,ROLL]` | Camera for `--scene track` in game units (angles 0..2047). Default: the first placement. `48459,196,7124,472,2005,0` is the intro race at the start gate. |
| `--render-size WxH` | Framebuffer size for the 3D scene (default 320x200), e.g. `1280x800`. |
| `--ui low\|high\|auto` | HUD and menu graphics: the original's 320x200 set, STARTH.EXE's 640x400 set (`GAMEH.*`, `*_H.PKC`, `COCKnn?H`, `MENUH.*`, `*H.PCX`), or auto (default): 640x400 when the render size has 400 lines or more. The 640x400 set is drawn the way STARTH.EXE does it: every position doubled. |
| `--threads N` | Threads that draw the 3D view (default: one per CPU thread). The picture is the same for any number. |
| `--fill sse2\|avx2` | Which build of the pixel filler runs (`src/core/render3d_fill.inl`, built for both; default: AVX2 when the CPU has it). Both give the same picture. |
| `--mipmaps on\|off` | Draw squeezed (distant) textures from smaller versions averaged from them (`src/core/mipmaps.h`; halved along u and v separately, matched to the palette). Steadier and softer in the distance. On by default; F10 switches in a race. `--mip-sharpness X`: a level is used once a pixel covers 1/X of its texels (default 1.4; 1 sharper, 2 softer). |
| `--seal-edges all` | Road pieces reach past every edge of every face, as they did before; now only past the edges a face shares with no other face of its part (the pieces' outlines), and the painted lines (long narrow faces) are kept about a pixel wide where they get thinner. With `all` the faces beside a line paint over it and it breaks into dashes and specks. |
| `--texture-edges wrap` | Texel coordinates wrap at the edges of every polygon, as before; now polygons whose corners all lie inside the texture stay on its edge texels. |
| `--track-edits off` | Leave out the corners moved by hand in photo mode's edit mode (Tab in F8; `core/track_edit.h`). They are kept in `TRACKS\<track><detail>.TXT` next to CHOICE.DAT (headless runs: none) and only move what is drawn, like the welding. `--track-edits-file F` uses (and saves to) file F instead, also in headless runs. |
| `--weld-joints off` | Road pieces where the track file puts them. The files place the road as pieces with whole-number positions and angles, and neighbouring pieces miss each other by some twenty units, so the painted lines step sideways at every joint; by default the corners of neighbouring pieces are drawn half way between (`weld_road_joints` in `core/track.h`; drawing only, the physics uses the file's vertices). `--seal-edges all --texture-edges wrap --weld-joints off --mipmaps off` is the picture of the renderer before these four (what `render-compare.ps1` baselines from before then need as `-ExtraArgs`). |
| `--smooth-turn off` | Camera, car and sky angles in whole 2048ths of a turn, as the original keeps them. By default they keep their fraction and the sky follows the yaw exactly: on a large picture a slow turn otherwise moves the scene nearly two pixels at a time and the sky a whole panorama column. Drawing only. |
| `--car-slack N\|off` | Cars are drawn as the original draws them, parts far to near (wheels first) and each part's faces in its draw order, but a part covers the car's earlier parts only where it is less than N units (default 64) behind them; wherever a wheel is drawn or drawn over the order alone decides, as do the faces within a part. `off`: the original's order everywhere (the look from 26 to 28 Nov). Both renderers. |
| `--car-cards off` | A car part's free-standing cards (`Face::card`: two faces with the same corners facing opposite ways, sharing edges only with other cards: wings, fins, supports) are drawn after the rest of their part, each by depth alone against everything of the car, so the black car's spoiler supports stay under the wing and the wing's ends over the body. `off`: in the original's face order (supports showing through the wing, one coming and going with the angle). |
| `--folded-faces off` | Faces that are not flat (a few cliff faces are folded along a diagonal) are tested for facing the eye as a whole by their one normal, as the original does; that leaves a hole where such a face is skipped although half of it faces the camera. By default each half is tested on its own. |
| `--face-lists off` | Draw every face that faces the eye instead of only those in the part's draw order for the viewing direction (no visible difference in the compare scenes). |
| `--ground-obstacles off` | Cones, barriers and signs where the original draws them: their models are centred on their middle and stand with it at the ground, so the base is below the road and seems to slide along it as the camera nears. By default they are drawn raised, base on the road (the picture only). |
| `--sky-tilt off` | The sky panorama stays level when the camera rolls (a banked car), as it was drawn before; by default it turns about the projection centre with the rest of the scene. |
| `--hidden` | Like `--headless` (fixed steps, no sound device), but with the real video driver and renderer (Direct3D on the graphics card) on a window that is never shown. For checking and timing what a real run does: `--screenshot` reads the picture back from the graphics card, `--perf` shows the real upload and present times. |
| `--renderer3d software\|hardware` | The hardware renderer (`src/video/gl_scene.h`): the software renderer's geometry stage runs as before and hands its screen-space triangles to the graphics card (`SceneSink` in `core/render3d.h`) instead of the pixel filler; textures in full colour from the track's palette, the translucent and darkening palette tables fitted as a multiply-add per channel. The HUD is drawn over it in software (Framebuffer layer mode: a cover byte per pixel). Needs OpenGL (implies `--video-api opengl`) and so `--hidden` in tests; `--dump-fb`, `--capture-every` and F12 read the picture back from the graphics card. Photo mode's track edit mode draws with the software renderer (its picking needs the depth buffer). |
| `--filter nearest\|bilinear\|trilinear`, `--aniso 0\|2\|4\|8\|16`, `--msaa 0\|2\|4\|8`, `--fog on\|off` | The hardware renderer's quality (OPTIONS > VIDEO > ADVANCED: FILTER, ANISO, AA, FADE; `video::Quality`, applied live): texture filtering (nearest keeps the software renderer's look and mip choice), anisotropic filtering, multisampling with alpha to coverage for see-through texels, and the view distance's last quarter fading as fog towards the sky behind each pixel instead of the ordered dither. The software renderer ignores them. |
| `--textures on\|off\|DIR` | Replacement textures (`core/texture_pack.h`): PNGs named `..._<hash>[_f<N>][_anything].png` anywhere under DIR (default `textures` beside the program; none there in the build folder, so tests draw the originals). A texture is known by its colours in the track's palette (`texture_hash`) or, the cars' and objects', by the object, part and face that use it first (`ObjectTexture::key` in `core/track.h`: their texels differ a little from track to track). The hardware renderer makes its texture arrays again when they change (OPTIONS > VIDEO > ADVANCED > TEXTURES, live). `texextract [--data DIR] [--out DIR] [--force]` writes every texture so named (default `textures_original` beside it), with `textures.csv`. Menu, logo and HUD graphics (`core/ui_art.h`) are known by sheet and number (`ui_sprite_key` ...) and drawn through the framebuffer's true-colour plane (`Framebuffer::plane`), which exists only when there are such files. |
| (models) | `.obj` files named `..._<key>.obj` in the textures folder replace the track object whose `object_key` (`core/model_replace.h`) is key, wherever it is placed, when the track loads (`replace_models`, in `main.cpp` after the textures are read); their pictures are `<name>.png` in a folder named `models`, made into new materials of the track (`MaterialLibrary::add`, in the palette for the software renderer). Scenery only (no slot-0 placement, nothing animated): collisions are untouched. `objexport TRACK [--detail H\|L] [--near X,Z[,R]] [--object N [--out DIR]]` lists objects near a spot with their keys and writes one as an .obj. |
| (paint) | `..._glow.png` (opaque texels) marks where a car texture's lamps are and their glow's colours: brake lights (otherwise found from the braking frames), and on the car's front, if not red or orange, headlights (`GlScene::Impl::sort_lamp`; README). Tint layers (`..._tint<N>.png`, `..._tintwheel.png` (the wheels, one colour per car model; `W=` in `tints.txt`), `..._notint.png`, core/texture_pack.h) make a second copy of a car material's frames, coloured from the car select's paint (`Menu::paint`, CHOICE.DAT ext values 22..63, the wheels after the lighting) or the pack's `tints.txt`; only the player's car draws with it (`Pose::paint`, `Fill::paint`). With `--renderer3d hardware` the menus' 3D (and their backdrop: `Renderer::set_backdrop`) is drawn on the graphics card too. Test: `--scene menu --menu-keys "150:enter,250:enter,350:enter,450:up,480:right"` reaches the car select and opens the paint. |
| `--car-depth on\|off\|W[,L[,C]]` | The cars by plain depth instead of the original's drawing order (`Renderer::set_car_depth`; V in photo mode; hardware renderer only, default on): wheels W nearer, the black linings of their arches L (100) further, the bodywork over wheels and linings less than C (150) in front of it. With the hardware renderer the cars are then drawn from meshes on the graphics card (`ObjectMesh`, `core/track_mesh.h`). |
| `--body-lean DEGREES` | The most the player's car is drawn leaning sideways (18: the original; default that, or 14 with plain-depth cars). Drawing only. |
| `--self-shadow on|off|<offset>` | (hardware renderer, soft shadows) The cars in their own shadows too, tested from `offset` units off their surface towards the sun (on: 6). On by default. |
| `--fresnel <head-on>[,<glancing>]\|off` | (hardware renderer, reflections) The paint's and wheels' reflection like a clear coat: `head-on` times their usual amount (or their gloss map's) where seen straight on, rising to `glancing` (0-1) of the reflection at the most glancing angle. Default `0.4,0.7`; `off` is as before (`1,0.55`). |
| `--car-smoothing <degrees>\|off` | The cars' shading smoothed across the edges between faces up to this angle (each corner's normal the average of the faces there within it). Default `60`; `45` as the scenery; `off` (0) flat faces. The body's pieces (front, middle, rear) are smoothed as one surface, their joins matched to within 8 units. |
| `--shadows soft\|original` | With the hardware renderer, the sun's soft shadows of the 16 nearest moving objects (`GlScene::Impl::find_shadows`, a square of the shadow picture each), in place of the original's dark patch under each car. The tracks' suns: `suns` in main.cpp, `SUNS.TXT` next to CHOICE.DAT (N in photo mode). |
| `--car NAME,X,Y,Z,YAW,ANIM,PITCH,ROLL` | (`--scene track`) also: Y `nan` puts it on the ground, tilted as it is; PITCH and ROLL lean its body (radians, as the physics has them). |
| (floodlights) | `LIGHTS.TXT` (core/flood_lights.h; the README has the format) from the textures folder and beside CHOICE.DAT (that one wins per track). `Renderer::set_flood_lights` puts their rig at the end of the track mesh (`add_flood_rig`, `TrackMesh::rig`: drawn whatever is in view; bars flat `kRgbFlat`, discs `kGlow`: unlit, in the bloom) and the lights in `TrackMesh::floods`; `GlScene::Impl::find_lamps` makes each a lamp (a square inside the disc, `focus` from the cone, `lift`: its shadow rays start off the face, for a lamp low over a bumpy road). The first 32 (`kMaxFloods`) are lit live (`floods_at` in the shader) with a shadow map of the track each (`draw_floods`: 2048 a side up to 8 lights, 1536 up to 16, 1024 above; drawn when the lamps are found, not each frame; cars cast none in them), and only their light off what they light is baked (`BakeLamp::live`); any more, or a card with fewer than 32 texture units, are baked with the rest. With `TRACK_floodframe.png` in the textures folder (`TexturePack::load_flood_frame`, its `_bloom` and `_fullbright`) the rig is that picture for each lamp, front and back, in place of bars and discs: its two sides are the two materials after the track's own (`FloodPicture`, `SceneSink::set_flood_frame`, the last `entries` in `build_textures`). Photo mode K / Shift+K / J add and take away (saved). Test with a textures folder of your own holding a LIGHTS.TXT (`--textures DIR --bake-dir DIR2`); unit test `test_flood_lights.cpp`. |
| (race loading) | main.cpp's `load_screen`: `load_stage` draws the loading screen (`Menu::draw_loading` with a bar and a label; without the menu a bar on black) between the loading's steps; the audio device stays paused. The race's first step is made and drawn under it (`Gate::First`), then the bake if one is needed (`Gate::Bake`), then the loading screen as shown (`Presenter::set_overlay`) fades over the race's picture in 0.8 s while the clock stands still (`Gate::Fade`), and the sound starts. Headless runs skip it all unless `--hold loadseq` (the fade then 40 pictures); `loadscreen` / `loadmid` take the run's screenshot at the fade's start / half way and end the run. |
| `--bake-all`, `--bake-dir DIR` | The hardware renderer's baked light (core/light_bake.h): `--bake-all` bakes every track, mirrored too, with OPTIONS > VIDEO's settings and the textures chosen, into the user's `LIGHTMAPS` (or `--bake-dir`) and quits, printing each one's time (no window). `--bake-dir DIR` keeps the bakes in DIR in headless runs too (made once, then read: quick repeated checks of a lit track). Interactive races bake a track not kept on their loading screen (main.cpp's `Gate::Bake`, `SceneSink::bake_progress`), on `bake_threads_most()` (all processors but one; bake threads below normal priority); Esc skips (`bake_give_way`: two threads left to the game). `--hold bakescreen` draws that screen with its bar at 42% in a headless run's last picture. `_light` maps (`kLightLayer`, `TexturePack::load_light`): lamps as `_emit`'s, added to them per frame (`lamp_maps` in `GlScene::Impl::ensure_textures`), but no emission layer for the shader. Animated `_emit` maps: each picture's lamps (`AnimLamp`, repeats merged) bake into patches of their own (`LightBake::patch_*`, one channel, the lightmap's layout per triangle) added in `baked_at` times each lamp's colour now (`anim_frame`: `material_frame`, as the texture's frame). |
| `--headlights on\|off`, `--headlight-reach N` | MAP4's cars' headlights as spotlights in the hardware renderer with the lighting on (`SceneFrame::headlights`, `headlights_at` in gl_scene.cpp), in place of their beams. They fall off as a point's light out to 1500 units, then more gently (nearer 1 / distance), to nothing at their reach: `--headlight-reach` (default 18000, `SceneSink::set_headlight_reach`). The HEADLIGHTS key (H) switches the player's on any track (`Pose::headlights`; cars without beams: `Renderer::find_headlights`); `--hold headlights` starts with them the other way round. |
| `--headlight-shadows off\|own\|2\|4\|all`, `--headlight-shadow-quality low\|medium\|high` | Whose of them cast shadows: the player's car's (default), also the nearest 2 or 4 other cars', or all (OPTIONS > VIDEO > ADVANCED > HEADLIGHT SHADOWS, HEADLIGHT QUALITY; `SceneSink::set_headlight_shadows`; first in CHOICE.DAT's ext values after the mirror). `GlScene::Impl::draw_head_shadows` draws the track and the moving objects, but for the light's own car, for each headlight every frame, into squares of the sun's shadow map array after its own layers (`place_head_shadows`: low 512 a side, medium 1024, high 2048 for the player's car's and 1024 for the others'; the layers are made for the setting); `hl_shadow` in the track shader reads them, through a filter 3 texels wide at low and 5 above. Nearest is by distance from the camera, and the last ones chosen fade out as the next car comes as near. In the timings: `headlight shadows`. |
| `--ssao on\|off\|show`, `--ssao-settings R,S,P,B,D,K,N` | (ours) The hardware renderer's SSAO (`SsaoSettings`, core/render3d.h; F7 in a race or photo mode shows and changes them, kept in SSAO.TXT unless given here; `--hold ssaopanel` shows the panel in headless runs). The track mesh is drawn again where it shows (as the motion blur's mask) writing its true 1 / z into a fourth colour attachment (`ensure_ao`; holes of see-through faces left out), resolved; `kAoFs` samples N points in the half sphere of radius R off each pixel's face and counts those behind something nearer by more than B, faded out from 60% of D; `kAoApplyFs` blurs it 4 x 4 (not across depth) and multiplies the picture by it, times S, less where the picture is bright (K), before the motion blur and bloom. `show`: the occlusion alone. About 0.25 ms a frame at 1920x1080. |
| `--cabin-sound on\|off` | (ours) In the cockpit view (F2) the engine and the effects are heard through the car's body (`Mixer::inside`: quieter, low-pass), and the rain as drops on the roof and the windscreen (`RainSound`). The announcer and the music stay as they are. |
| `--rain on\|off\|S` | (ours) The hardware renderer's rain on any track, S times as hard (0 to 2; default: MAP3 alone, or `rain S` on the track's line of SUNS.TXT; OPTIONS > VIDEO > ADVANCED > RAIN). `GlScene::Impl::draw_wet`, `draw_rain` and `draw_lens` over the finished picture, shaders in `src/video/rain_shaders.h`; needs the lighting for its picture from above (what is under a roof stays dry, splashes). Moves by the picture's time: the same run to run. |
| `--bloom on\|off\|S` | The hardware renderer's glow about textures with a `_bloom` map (OPTIONS > VIDEO > ADVANCED > BLOOM; S: times as strong, default 1). The track's and moving objects' faces with one are drawn again, where they show (the depth test, as the motion blur's mask), into a third colour attachment (`GlScene::Impl::ensure_bloom`; with MSAA a multisampled one, resolved); that is halved down to about an 11th of the picture's height and added back up (`draw_bloom`), then onto the picture after the motion blur, before the HUD. Nothing of it runs when no material has a `_bloom` map; not in the reflections' cube or the live screen. |
| `--cube-faces auto\|all\|half` | The reflections' cube drawn whole every picture, or three of its faces a picture, turn about (`GlScene::draw_cube`, `set_cube_halves`). auto (default): halves while pictures come more than about 110 times a second (never in plain headless runs, which stay the same every time); to time it hidden, use `half`. Always whole after a jump, a new track, the menus or the glass's probes. The two far sun cascades and the picture from above take turns likewise, one a picture (`draw_csm`, `csm_turn`), at any frame rate. |
| `--reflections off\|low\|high`, `--specular on\|off`, `--dump-cube PREFIX` | The hardware renderer's car reflections and highlights (OPTIONS > VIDEO > ADVANCED > REFLECTIONS; the highlights come with them). Main draws the track around the player's car into a cube of six faces (`cube_face_camera`, `SceneSink::set_cube_face`), all six faces a frame; the shader finds the face of a reflected direction with the faces' own view matrices (so no cube-map orientation conventions) and blends it in by Fresnel, per surface (`Fill::reflect`: paint, glass, wheels; smooth normals from `Face::smooth`). Menus: a studio (`src/video/assets/studio.png`, built in), or the texture folder's `studio.png`. `--dump-cube` saves the faces of the last frame (PREFIX0.png ..). Tests pass `--reflections off --specular off` when comparing renderers. |
| `--scaling sharp\|pixel\|smooth` | A picture smaller than the window (OPTIONS > VIDEO > ADVANCED > SCALE): sharp (default; OpenGL: nearest-neighbour with the seams between pixels blended over one screen pixel, so every pixel keeps its size; SDL's renderer: nearest), pixel (shown at a whole multiple of its height only, borders round it), smooth (bilinear). `nearest` (command line only): plain nearest-neighbour, as before (the `gpu` API comparisons use it). |
| `--video-api sdl\|opengl` | How the finished picture reaches the window (`src/video/presenter.h`): SDL's renderer (default) or our own OpenGL 3.3 core context, which looks the palette up in a shader and scales as SDL's path does (the same picture; the `gpu` tests compare them). OpenGL needs a real video driver: with `--headless` it falls back to SDL's renderer, so use `--hidden`. There is no menu line for it: interactive runs use OpenGL. Choosing RENDER HARDWARE over SDL's renderer makes the window again with OpenGL. |
| `--upload index\|rgba` | How the picture gets to SDL: as an 8-bit texture with the palette (default; the graphics card looks the colours up) or converted to RGBA first (the old way; still used with SDL's software renderer, which scales RGBA faster). Same picture. |
| `--perf` | Profile the main loop (core/profiler.h): pictures and game steps per second, and the time per picture in each part (events, game step, blending, 3D geometry, 3D fill, HUD, texture upload, present), every 5 seconds and at exit. |
| `--view-distance X` | How far the 3D view reaches, in multiples of the original's far clip on HI detail (43,808 units); the last quarter fades out in a 4x4 ordered dither. Default 2; 0 draws everything. In a race F9 / Shift+F9 step through 1, 1.5, 2, 2.5, 3, 3.5, 4, 5, 6, 7, 8. |
| `--realtime` | Headless runs paced by the clock as a window is: steps that fall behind are skipped and pictures are drawn between steps, so `--capture-every` saves what a real run would show (`_t` files are the pictures between steps). Not deterministic; for finding stalls and hitches, e.g. `--hidden --realtime --renderer3d hardware --scene attract --capture-every 1`. |
| `--tween-test` | Headless: one tick per loop, so every other picture is drawn between game steps (checks the blending; with `--perf`, measures the cost per picture). `--capture-from N` starts `--capture-every` at frame N. |
| `--lod` | Draw distant objects in the original's simpler versions (from 4000/7000 units, cars from 12000/16000). Off by default: full detail everywhere. |
| `--reversed` | Drive the track the other way (the menu's tracks 7-12): racing lines and the rest from `DATA/MAPnI.DAT`. |
| `--race-options N` | The cheats' `g_race_options`: 1 / 2 the other obstacles (MONTY / JOINT), 4 the clock stops (CLOCK), 0x10 mirror world (MIRRO), 0x20 upside down (UPDOW). In the menus the cheats are typed as words. |
| `--replay FILE` | Play a `.RPL` replay back: the race runs again from the recorded frame times and inputs, seen from the trackside cameras of `MAPnRPL.SPL` (F1-F4 switch to the usual views). The file's header gives car, laps, level, mode and options; `--track` gives the map (`REPLAY<t><n>.RPL` is map t+1). With `--view N` it is seen from that view instead, e.g. the cockpit at full speed in a headless run. |
| `--record FILE` | `--scene drive`: save the race as a `.RPL` when the run ends (playing it back with `--replay` must end at the same spot). |
| `--save-dir DIR` | Keep `CHOICE.DAT`, ghosts and `REPLAYS/` in DIR instead of the user's pref path (headless runs save nothing without it). |
| `--flat` | Draw faces with each material's average colour instead of textures. |
| `--scene drive` | Drive a car on the track with the ported physics and the chase camera, with the controls of OPTIONS > CONTROLS (`src/input.h`; defaults: Up accelerate, Space or Down brake, Left/Right steer, Page Up/Down gears; a gamepad's triggers, left stick or D-pad, Y/X gears; see the README). `--car-index N` picks the car from `CARS_DATA`, `--start X,Z` the start position, `--hold accel,left` holds controls in every frame for headless runs (`accel`, `brake`, `left`, `right`, `gearup`, `geardown`); headless runs use the default bindings and save none; the last frame logs the car's state. With CPU cars (tracks with racing lines, e.g. `--track MAP1`) the race starts with the countdown and shows the HUD; F1-F4 switch the view (bumper, cockpit, chase, far chase; `--view N` starts in one), M cycles the radar size. B (or the gamepad's right shoulder button) held looks back: the camera faces the other way, and in the chase views goes to the other side of the car (the picture only; `--hold rear` for headless runs). F8 (in a race) is photo mode: the race freezes and goes quiet, the HUD hides and a free camera flies about (WASD, Q/E or Space/C up/down, mouse or arrows to look, Shift faster, Ctrl slower; F8 or Esc to return; `--hold freecam` enters it at frame 150 flying forward, `--hold photocam --camera X,Y,Z,YAW,PITCH` enters it at frame 150 with the camera there, still). Tab in photo mode is the track edit mode (see the README); `--hold edit` enters it at frame 150 looking down at the widest open gap, `--hold editmeet` also makes that gap's corners meet (saved to `--track-edits-file`), `--hold editcam --camera X,Y,Z,YAW,PITCH` puts the camera there instead (`--edit-mouse X,Y` is in the 320x200 picture's pixels). F12 (in any scene) saves the frame as drawn, at the render size, to Pictures/Screamer/screamer_DATE_TIME.png. |
| `--scene menu` | The front end (the default when the game files are found): main menu, options, then NORMAL GAME goes name, track and car selection into a race and back. `--menu-keys 200:enter,300:down` presses keys at given frames for headless runs (`200-300:key` holds one over those frames; `padback` is a pad's Back, `padb` B on a pad without Back: held 2 s on the main page it quits, the ring in the corner showing from 0.2 s). In a race from the menu, Esc or the end of the race asks PLAY AGAIN?; P opens the car-stereo panel: previous/next switch the CD track or MIDI tune at once (MUSICn.HMP shows as track n+1), eject plays the track from the other source (CD <-> MIDI, saved as OPTIONS > SOUND's CD MUSIC / MIDI MUSIC), MODE picks one of four of OPTIONS > SOUND's volumes (AN, EN, FX, MU; not RAIN) and VOL -/+ step it as that page does (saved). The music plays on while it is up. `--hold pause` opens it at frame 150 in headless runs; `--hold pausevol` also presses previous, VOL - on AN, MODE, VOL - on EN and eject (add `--record-audio` so there is music). |
| `--game-mode N` | `--scene drive` in a special mode: 4 time attack, 0x20 cone carnage, 0x40 slalom (alone, their obstacles). |
| `--car NAME[,X,Y,Z,YAW[,ANIM]]` | Add a car object (`AUTO00`..`AUTO06`) with its shadow; repeatable. `ANIM` is the object's animation word in hex (`8000` = second paint scheme). Without a position the car stands in front of the camera. |
| `--dump-fb FILE` | After the last frame, save the native 320x200 framebuffer (palette applied). Directly comparable with DOSBox raw captures. |
| `--screenshot FILE` | After the last frame, save the presented output (scaled, letterboxed) at `--size`. |
| `--capture-every N` / `--capture-dir` | Dump the framebuffer every N frames. |
| `--size WxH`, `--aspect 4:3\|stretch\|square\|wide`, `--renderer NAME`, `--fullscreen`, `--data DIR` | `wide`: widescreen. Square pixels on a picture of any shape (as large as the window unless `--render-size` says otherwise): races show more to the sides, the HUD keeps to the screen edges, menus stay 4:3 in the middle. Without it nothing changes. |
| `--windowed`, `--vsync on\|off`, `--frame-limit N` | OPTIONS > VIDEO (and its ADVANCED page) keeps fullscreen, widescreen, the render size (RES NATIVE: the window's pixels), view distance, vsync, frame limit, far models (LOD) and mipmaps in `CHOICE.DAT` after the volumes. Interactive runs start with them; the command line's `--fullscreen`/`--windowed`, `--aspect`, `--render-size`, `--view-distance`, `--vsync`, `--frame-limit`, `--lod`, `--mipmaps` win for that run. Headless runs ignore the saved ones. Every change takes effect at once (the menu's picture is made again at the new size; a NATIVE menu also follows window resizes); a render size larger than the window is filtered down (supersampling). In a window a chosen render size gives the window the picture's shape (4:3, or the size's own with widescreen), kept when it is resized, at the largest whole multiple of the picture that fits above the taskbar, or as large as fits when the picture is larger than the desktop (`apply_window`). With OpenGL, fullscreen is a borderless window one pixel taller than the display (`set_fullscreen`: Windows would otherwise switch it to its own fullscreen presentation with a moment of black). |
| `--record-audio FILE.wav` | Write the run's sound (effects, announcer and CD music) to a 44.1 kHz WAV, one 1/50 s block per frame, so headless runs give the same file every time. |
| `--music-source cd\|midi\|auto` | Music from the CD image, or the MIDI versions in DATA/MUSIC.DAT on the built-in FM synth (auto: CD when the image is found). `cd` and `midi` override the game's own setting, OPTIONS > SOUND > CD MUSIC / MIDI MUSIC (saved in `CHOICE.DAT` after the volumes; CD MUSIC behaves as `auto`). |
| `--audio-log` | Log every sample that starts, with its frame: `frame 300: sound 19 go`. |
| `--mute`, `--sfx-volume N`, `--music-volume N`, `--no-music`, `--no-speech`, `--audio-filter linear\|nearest` | Sound options (volumes 0..100: the car-stereo panel's FX and CD/MU levels). The music is the CD audio, read from the CD image in the game directory (`SCREAM.cue`/`.bin`, or `SCREAM.DAT`/`SCREAM.gog` as the Steam and GOG releases name them). |
| `--volumes A,E,F,M[,R]` | The OPTIONS > SOUND settings for this run, 0..10 each: announcer, the player's engine, all other effects (CPU engines, skids, crashes, scenery, menu clicks), music and, if given, the rain. Without it they come from `CHOICE.DAT`, which keeps them after the original's 0x460 bytes (`SCRX`, a count, then the values); the original's own file gives 10 for all. |

## Test types

* **unit** (`tests/unit/`): one executable, self-registering cases (`tests/testing.h`). Add a
  `test_*.cpp` file and list it in `tests/CMakeLists.txt`. Use `SKIP("...")` for cases that
  need the original game files so CI still passes without them.
* **render** (`tests/CMakeLists.txt`, `add_render_test`): runs `screamer --headless`, then
  compares the image with `tests/golden/*.png` using `imgcmp`. On failure the actual image
  and a diff (`*.diff.png`, differing pixels in red) are in `build/<preset>/test-output/`.
  After an intentional rendering change run `.\tools\update-golden.ps1`, look at the new
  images, and commit them.
* **smoke**: the executable starts and exits cleanly.
* **gpu** (`add_api_test`, `tests/cmake/compare_apis.cmake`): runs `screamer --hidden` (the
  graphics card, a window that is never shown) once with `--video-api sdl` and once with
  `opengl` and compares the two screenshots; skipped where there is no OpenGL 3.3. Also the
  menu's live switch to OpenGL when RENDER HARDWARE is chosen.
* **gamedata**: checks the local original files against `reference/manifest/screamer_files.sha256`
  (skipped when the files are absent).

## Renderer changes: same picture, how fast

The 3D pictures come from the game's data, so there are no golden images of them in the
repository. A change that must not alter the picture is checked against the build before it:

```
.\tools\render-compare.ps1 -Exe <old screamer.exe> -Out artifacts\perf\base    # before (keep a copy of the old bin folder)
.\tools\render-compare.ps1 -Out artifacts\perf\new -Against artifacts\perf\base  # after: "all scenes identical"
```
It runs 22 headless scenes (a race on every track at 1600x1000, odd sizes, the original size,
the view-distance, detail, flat and cheat options, every view, pictures between steps, time
attack, cones, the intro demo, the menu, a still with cars, a whole replay), saves about 480
frames and the game's state at the end, and compares them file by file. `-ExtraArgs` adds
options to every run (`'--fill','sse2'`, `'--threads','1'`), `-Filter` picks scenes.
`tests/unit/test_render_fill.cpp` does the same in small without game data: a made-up scene
through every build of the filler, with the hashes of the pictures the renderer gave before
its fill loop was rewritten.

`.\tools\render-bench.ps1 [-Exe a.exe, b.exe] [-Runs 5] [-Size 1600x1000] [-ExtraArgs ...]` times a
headless race with `--perf` and prints the best and median per part of the loop; several
builds are run turn by turn. (Headless, "texture upload" and "present" are SDL's software
renderer; use `--hidden --perf` for the graphics card's.)

## imgcmp

```
imgcmp expected.png actual.png [--tolerance N] [--max-diff-fraction F] [--diff out.png]
       [--resize-actual WxH | --resize-to-expected] [--crop X,Y,W,H]
```
Prints `RESULT match|differ size=... differing=... max_delta=... mae=...`; exit 0 = match,
1 = differ, 2 = error. Reads PNG and BMP.

## Reference runs of the original game (DOSBox Staging)

`tools/dosbox/run-original.ps1` starts the original in DOSBox Staging with a generated
config (user's own DOSBox config is ignored), mounts `SCREAMER/` as C: and the CD image as D:.

* **Input**: `-Autotype '<args>'` uses DOSBox's built-in `AUTOTYPE` command, which types into
  the emulated keyboard, so no window focus is needed. Example: `-Autotype '-w 6 -p 1 enter down enter'`
  waits 6 s then presses Enter, Down, Enter one second apart. Run `autotype -list` inside DOSBox
  for key names.
* **Screenshots**: `-Shots 8,12.5` posts the screenshot hotkey (remapped to F11) to the DOSBox
  window at those times. Captures are `raw`, i.e. the exact 320x200 framebuffer, saved as
  `artifacts/dosbox/<Name>/shot_NN_<t>s.png`. The DOSBox window does appear on screen but
  focus is not stolen.
* **Memory/CPU**: `-Webserver` enables the DOSBox REST API on `127.0.0.1:8086`. While running,
  `tools/dosbox/read-memory.ps1` reads memory (e.g. `-Address 0xA0000 -Length 64000` for the
  mode 13h screen) or `-Cpu` for registers. Works with the DOS4GW protected-mode game.
* **Headless**: `-Headless` sets SDL's offscreen video driver, so no DOSBox window appears
  (cannot be combined with `-Shots`; read memory through `-Webserver` instead).
* **Screen capture without a window**: `tools/dosbox/capture-vga.ps1 -Name x -Delay 9 -Autotype '-w 4 esc'`
  runs DOSBox headless, reads VGA memory and the game's own `g_palette`, and writes
  `artifacts/dosbox/x/vga.bmp`. The palette is the full-brightness one, so capture screens
  that have finished fading in.
  `-Freeze` (races and the intro demo) patches `JMP $` in after `render_race_scene`, so the game
  stops with the finished 3D scene in its back buffer; that buffer is captured instead of VGA,
  together with the memory it was drawn from. `-KeepMemory` keeps the dump (`mem_00.bin` holds
  the first MB, where the 3D object instances live). With both, camera (`g_camera`), car
  instances (`g_objects[].instance`: x, y, z, angles, animation word) and screen are from the
  same frame, so `screamer.exe --scene track --camera ... --car ...` can be compared with
  `imgcmp` directly.
* **Debugger**: `-Debugger` uses `dosbox_with_debugger.exe` (Alt+Pause breaks in).
* `-Cycles 'fixed 60000'` gives more repeatable timing than `max`. Audio is off unless `-Sound`.

  .\tools\dosbox\record-race.ps1 -Out artifacts\traces\gears.trace
  -Frames 450 -Script '170:accel,60:accel+left,40:brake' [-Skip N]` starts a new game (MAP1, default
  name) headless, then patches a small hook over the game loop's `CALL race_frame`: every frame it
  writes the scripted controls over `g_input_*` and copies the frame time, damping-table row, race
  flags and `g_player_car` to a buffer at 15 MB, read back at the end (`step_race.py`). `-Skip N`
  drives N frames before recording. Stepping through the web API instead (JMP $ traps) hangs
  DOSBox after a frame or two. `tracecmp TRACE GFX/MAP1H.DAT MAP1` then starts every frame from
  the recorded state, runs our `Car::update` and lists the fields that differ from the next record.
  With `RECORD_OPPONENTS=1` in the environment the recording also holds `g_opponents` (about 65
  frames fit); `tracecmp ... --data DATA/MAP1.DAT` then steps the whole race (player and CPU cars).
  Player-only recordings (trace version 5) keep the control setup (`g_control_bindings`) and the
  gear inputs too, so the analog paths can be checked: `-Setup analog` (accel and brake on one
  joystick axis, accel the negative way, the brake a pedal, the steering a joystick axis) or
  `-Setup digital` (the same axes read as keys) switches the bindings before recording (and off,
  so `controls_update` leaves the scripted values alone; no joystick is read), `-Manual` gives the
  car a manual gearbox, and the script takes values as well as keys: `'150:accel=-700+steer=300,
  40:brake=600,10:accel+gearup'` (`accel=`, `brake=`, `steer=`, `right=`, `gearup`, `geardown`).
  `artifacts/traces/analog.trace`, `digital.trace` and `gears.trace` are the `physics.analog`,
  `physics.digital` and `physics.gears` tests, recorded with:

  ```powershell
  .\tools\dosbox\record-race.ps1 -Out artifacts\traces\analog.trace -Setup analog -Skip 200 -Frames 400 -Script '200:accel=-1023,80:accel=-1023,60:accel=-600+steer=300,40:accel=-800+steer=-700,30:accel=500+steer=150,40:brake=400,30:brake=-300+steer=-1023,50:accel=-1023+steer=1023,30:brake=1023+steer=-200,40:accel=-900'
  .\tools\dosbox\record-race.ps1 -Out artifacts\traces\digital.trace -Setup digital -Skip 200 -Frames 400 -Script '200:accel=-1023,80:accel=-1023,60:accel=-1023+steer=700,60:accel=-1023+steer=-300,40:brake=800,40:accel=-1023+steer=-1023,40:brake=300+steer=200,80:accel=-400+steer=450'
  .\tools\dosbox\record-race.ps1 -Out artifacts\traces\gears.trace -Manual -Skip 190 -Frames 420 -Script '190:accel,20:accel,5:accel+gearup,60:accel,5:accel+gearup,1:accel,5:accel+gearup,60:accel,3:accel+geardown,40:accel,10:accel+gearup+geardown,20:accel,4:geardown,37:brake,150:accel'
  ```
  They start after the countdown (`-Skip`) on the track the game's `CHOICE.DAT` had (MAP2 here;
  the default `-Autotype` takes the menu's last track), so the tests compare them with MAP2.
  

Comparing our output with the original:

```powershell
.\tools\dosbox\run-original.ps1 -Name menu -Autotype '-w 4 esc' -Shots 9 -Duration 10
.\tools\run.ps1 --headless --frames 500 --dump-fb artifacts\ours_menu.png
.\build\debug\bin\imgcmp.exe artifacts\dosbox\menu\shot_00_9.0s.png artifacts\ours_menu.png --diff artifacts\menu_diff.png
```

Timing in DOSBox is wall-clock based, so animated scenes will not line up frame-for-frame;
compare truly static screens exactly, use `--crop` to isolate static regions, and use
`--tolerance` / `--max-diff-fraction` for the rest. For exact state comparisons prefer reading
game memory through the REST API (below) over screenshots.

## Known observations

* The original (STARTL.EXE) boots to an intro (Virgin "PRESENTS", Graffiti logo) over a
  moving road background, in VGA mode 13h 320x200x256, within ~2 s of launch.
* `-Autotype '-w 4 esc'` skips the intro to the main menu (NORMAL GAME, CHAMPIONSHIP,
  SPECIAL MODES, NETWORK GAME, OPTIONS), reached by ~6 s. The menu animates (the
  background and title shimmer), so two captures of it are not pixel-identical.
* Several Escs in a row quit the game back to DOS.

## Reverse engineering

Ghidra import, the symbol map and the DOSBox memory probe are described in
[REVERSING.md](REVERSING.md).

## Where the picture depends on drawing order

`build\release\bin\depthcheck.exe MAP2 [--step 4500] [--images 8] [--out DIR] [--camera x,y,z,yaw,pitch,roll]`
draws views all along a track with the renderer's depth tricks, by real depth alone, and in the
original's own drawing order (`vis_sort_cells`), and counts where the first two differ: `needed`
where the original shows what the tricks show, `wrong` where it shows what depth shows. It writes
MAPn.csv (pairs of parts, with a camera for the worst view), MAPn_faces.csv (the faces in the way)
and pictures of the worst views: tricks, depth / the original's order, the pixels (red needed,
green wrong, yellow unclear, blue: only the original's order differs). `--rank-order` picks the
views by the last kind. Translucent polygons, cars and moving objects are left out.

`--pure` / `--patch FILE` compare what `--depth pure` draws (with the pure edits in FILE, `core/track_edit.h`) instead of
plain depth; `--fix FILE` writes edits that end a track's cliff walls under their road. The pure edits built in are
`src/core/depth/*.txt`, used while there is no `TRACKS\<track>_PURE.TXT` (`--pure-edits-file F`: that file instead).
`--depth pure` (the default with the hardware renderer) or G in photo mode draw by depth alone; `--hold wire` / `wireonly` with `--camera` is
photo mode's wireframe at frame 150.

## Profiling

`--profile PREFIX` (also with `--hidden --realtime`, which paces the run like a window: several pictures per game step)
writes `PREFIX.txt` (mean, median, 99th percentile and worst of every part of the frame: the main loop, zones on the main
and worker threads, the graphics card's passes, counts), `PREFIX.csv` (frame by frame) and `PREFIX.json` (the last 300
frames as a trace for ui.perfetto.dev). The first 60 frames are left out (`--profile-skip N`). F11 shows the frame graph
(green: the frame, yellow: the graphics card; lines at 60 and 144 FPS), the averages, the graphics card's name and the resolution. F12 screenshots include it (`--hold perfgraph,f12`: F12 pressed at frame 150 of a headless run). New zones: `prof::Zone`
(core/profiler.h), `gl::GpuZone` (video/gl_prof.h).

The hardware renderer keeps the track on the graphics card (`core/track_mesh.h`); `--static-mesh off` gives it triangles
made on the CPU, as the software renderer, for comparing pictures.

The scene's fragment shader is the cost of a lit track (MAP4 most of all). Draws that only set depths (the cars' wheels and
bodywork, obstacles) run it with `u_depth_only`, which stops before the lighting; the moving objects' soft shadows look
closely only where the shadow picture's cells (`kShadowCellsFs`: the nearest and furthest depth round each) say that a
point may be partly hidden. Tried and not worth it: a depth pass of the track or of each car before the lit one.

On a track with 500 lamps or more (MAP4) the lamps' light on the moving objects is worked out once a picture on a small
lattice round each (`kLatticeFs`), not per pixel; with fewer (MAP1) that pass costs more than it saves. The floodlights are
picked per cell of the lamps' grid (`flood_cell`), and their shadows' and the sun cascades' outermost taps are looked up
first (all alike: the rest are skipped). Two traps: a `const` array indexed in the fragment shader made the picture 3 times
slower on an RTX 3070 Ti (a uniform array does not), and the 1 ms the GPU shows in "shadows" is waiting for that picture's
uploads: a ring of buffers takes it out of the profile, but gave no more frames per second on MAP4 and fewer on MAP1. In
hidden runs the first draw after `SDL_GL_SwapWindow` waits until the GPU is idle, so the two take turns; in a visible window
they overlap (the GPU idle 1% of the time) and the upload wait is not there either, so hidden runs show fewer frames per
second than the game gives. Judge by frames per second, not by the GPU's time alone.
