# Screamer HD

A native Windows version of **Screamer**, the 1995 DOS arcade racer by Graffiti / Virgin
Interactive, rebuilt from a full reverse engineering of the original program. It runs the
original game's data at any resolution, in widescreen, with gamepads and modern sound, and
drives exactly like the original. A new hardware renderer adds real-time lighting, soft shadows,
reflections, rain and more, and the original look is one menu line away. Car physics, collisions, CPU cars and input timing are
reproduced bit for bit, so the original's replay files play back identically.

> [!IMPORTANT]
> **You need your own copy of Screamer. The original game data is absolutely required**, and it is
> not included: no tracks, cars, sound, music or program from the game. Use the files of the DOS CD,
> or of the GOG or Steam release.
>
> The only textures in the download are the edited ones that the port's enhanced graphics need (for
> its lighting, reflections, glowing signs and repaintable cars), with our own 3D models. They go on
> top of the game's data, cannot replace it, and nothing can be played without it.
>
> This is an unofficial fan project, not affiliated with or endorsed by the
> owners of Screamer. No licence is granted; see the [disclaimer](#disclaimer).

Version **1.2.1** · Windows 10/11 (64-bit) · built on [SDL3](https://libsdl.org)

# Screenshots

The hardware renderer, new in 1.2:

<p align="center">
<br><b>Track 1</b><br>
<a href="screenshots/screamer_20261230_125130.webp"><img src="screenshots/screamer_20261230_125130_thumb.webp" alt="The start of track 1, with the sun and its flare" width="270"></a>
<a href="screenshots/screamer_20261230_125403.webp"><img src="screenshots/screamer_20261230_125403_thumb.webp" alt="Tree shadows across the road" width="270"></a>
<a href="screenshots/screamer_20261230_125630.webp"><img src="screenshots/screamer_20261230_125630_thumb.webp" alt="A plane over the start straight" width="270"></a>
<br><b>Track 2</b><br>
<a href="screenshots/screamer_20261230_130019.webp"><img src="screenshots/screamer_20261230_130019_thumb.webp" alt="Cars in the shade of the tunnel" width="270"></a>
<a href="screenshots/screamer_20261230_130119.webp"><img src="screenshots/screamer_20261230_130119_thumb.webp" alt="The waterfall" width="270"></a>
<a href="screenshots/screamer_20261230_130140.webp"><img src="screenshots/screamer_20261230_130140_thumb.webp" alt="Deer's Castle" width="270"></a>
<br><b>Track 3, in the rain</b><br>
<a href="screenshots/screamer_20261230_130217.webp"><img src="screenshots/screamer_20261230_130217_thumb.webp" alt="The start in the rain" width="270"></a>
<a href="screenshots/screamer_20261230_130326.webp"><img src="screenshots/screamer_20261230_130326_thumb.webp" alt="A helicopter in the rain" width="270"></a>
<a href="screenshots/screamer_20261230_130427.webp"><img src="screenshots/screamer_20261230_130427_thumb.webp" alt="The cathedral" width="270"></a>
<a href="screenshots/screamer_20261230_130354.webp"><img src="screenshots/screamer_20261230_130354_thumb.webp" alt="Drops on the windscreen" width="270"></a>
<a href="screenshots/screamer_20261230_130533.webp"><img src="screenshots/screamer_20261230_130533_thumb.webp" alt="The wipers" width="270"></a>
<br><b>Track 4, at night</b><br>
<a href="screenshots/screamer_20261230_130651.webp"><img src="screenshots/screamer_20261230_130651_thumb.webp" alt="Floodlights at the start" width="270"></a>
<a href="screenshots/screamer_20261230_130809.webp"><img src="screenshots/screamer_20261230_130809_thumb.webp" alt="The fairground and the moon" width="270"></a>
<a href="screenshots/screamer_20261230_130851.webp"><img src="screenshots/screamer_20261230_130851_thumb.webp" alt="Headlights on the road" width="270"></a>
<a href="screenshots/screamer_20261230_130909.webp"><img src="screenshots/screamer_20261230_130909_thumb.webp" alt="Headlights and their shadows" width="270"></a>
<a href="screenshots/screamer_20261230_130934.webp"><img src="screenshots/screamer_20261230_130934_thumb.webp" alt="The city at night" width="270"></a>
<a href="screenshots/screamer_20261230_131114.webp"><img src="screenshots/screamer_20261230_131114_thumb.webp" alt="A drift between the towers" width="270"></a>
<br><b>Repainting the cars</b><br>
<a href="screenshots/screamer_20261230_130159.webp"><img src="screenshots/screamer_20261230_130159_thumb.webp" alt="A tan Panther" width="270"></a>
<a href="screenshots/screamer_20261230_130555.webp"><img src="screenshots/screamer_20261230_130555_thumb.webp" alt="A maroon Yankee" width="270"></a>
<a href="screenshots/screamer_20261230_130607.webp"><img src="screenshots/screamer_20261230_130607_thumb.webp" alt="A purple and lime Yankee" width="270"></a>
</p>

The software renderer:

<p align="center">
<img src="screenshots/screamer_20261127_162319.png" alt="The software renderer" width="270">
<img src="screenshots/screamer_20261127_162531.png" alt="The software renderer" width="270">
<img src="screenshots/screamer_20261127_162611.png" alt="The software renderer" width="270">
<img src="screenshots/screamer_20261127_162751.png" alt="The software renderer" width="270">
<img src="screenshots/screamer_20261127_162822.png" alt="The software renderer" width="270">
<img src="screenshots/screamer_20261127_162955.png" alt="The software renderer" width="270">
</p>

---

## Contents

- [What's new in 1.2.1](#whats-new-in-121)
- [What's new in 1.2](#whats-new-in-12)
- [Features](#features)
- [System requirements](#system-requirements)
- [Installing](#installing)
- [Default controls](#default-controls)
- [The game](#the-game)
- [The hardware renderer](#the-hardware-renderer)
  - [Lighting](#lighting)
  - [Shadows](#shadows)
  - [Reflections and highlights](#reflections-and-highlights)
  - [Rain](#rain)
  - [Lamps, headlights and floodlights](#lamps-headlights-and-floodlights)
  - [Ambient occlusion (SSAO)](#ambient-occlusion-ssao)
  - [Track geometry](#track-geometry)
  - [Repainting the cars](#repainting-the-cars)
- [Systems in detail](#systems-in-detail)
  - [Simulation and timing](#simulation-and-timing)
  - [Collisions](#collisions)
  - [Software renderer](#software-renderer)
  - [Display, resolution and widescreen](#display-resolution-and-widescreen)
  - [Sound and music](#sound-and-music)
  - [Controls and controllers](#controls-and-controllers)
  - [Replays, ghosts and records](#replays-ghosts-and-records)
  - [Menus and options](#menus-and-options)
  - [Saved files](#saved-files)
- [Making your own textures, models and lights](#making-your-own-textures-models-and-lights)
  - [Replacement textures](#replacement-textures)
  - [Lighting and glow maps](#lighting-and-glow-maps)
  - [Paint layers](#paint-layers)
  - [Menu and HUD graphics](#menu-and-hud-graphics)
  - [3D models](#3d-models)
  - [Suns, moon and weather](#suns-moon-and-weather)
  - [Floodlights](#floodlights)
  - [Track edit mode](#track-edit-mode)
- [Command-line switches](#command-line-switches)
- [Untested and known limitations](#untested-and-known-limitations)
- [Troubleshooting](#troubleshooting)
- [Building from source](#building-from-source)
- [FAQ](#faq)
- [Disclaimer](#disclaimer)
- [Credits and third-party licences](#credits-and-third-party-licences)

---

## What's new in 1.2.1

- **Laptops with two graphics chips**: the game asks the NVIDIA or AMD driver for the fast one.
- **F11** also shows the graphics card in use and the resolution, and F12 screenshots now include it.
- **OPTIONS > VIDEO > ADVANCED has no API line any more.** Its DIRECT3D also meant the software renderer. The
  game uses OpenGL, and Direct3D by itself where there is no OpenGL 3.3.

## What's new in 1.2

**A hardware renderer**, on by default, that draws the 3D view on the graphics card (OpenGL 3.3):

- **Real-time lighting**: sun, sky, lamps and floodlights light the tracks and the cars. The lamps'
  light is baked once per track, with shadows and a bounce.
- **Soft shadows** from the sun for the track, its scenery and everything that moves, and shadows from
  headlights and floodlights.
- **Reflections** of the surroundings in the cars and in the scenery's windows, and the sun's
  highlights on the cars.
- **Rain** on track 3: wet road, puddles, spray, drops on the cars and the windscreen, wipers, and
  sound.
- **A real night** on track 4: a moon, street lamps, floodlights, and headlights that light the road
  and cast shadows.
- **Bloom**, brake light glow, headlight and sun lens flares, a sun in the sky, a sheen on the road,
  motion blur of the road and ambient occlusion.
- **Live screens**: the big screens at the start of tracks 1 and 4 show the race as it happens.
- **Picture quality**: trilinear and 16x anisotropic filtering, up to 8x anti-aliasing, smoothly
  shaded cars.
- **Reworked tracks**: geometry repaired by hand on tracks 1 to 5, so a normal depth buffer works.

**In the game**

- **Repaint your car** on the car select: up to three paint colours and the wheels.
- **Mirrored tracks**: every track also as its mirror image.
- **WEIGHTY collisions** (optional): walls and cars with mass. The original's are the default.
- **Headlights** on a key (H), on any track.
- In the cockpit view the world outside is muffled, and the rain drums on the roof.
- Menus move at the display's rate, and a race fades in from its loading screen.
- Holding B quits from the main page on pads without a Back button.
- The announcer calls a new lap record as the original does, and drops news that is out of date.

**For tinkerers**

- **Custom textures** in full colour at any whole multiple of the original size, with maps for gloss,
  glow, light and paint; replacement menu and HUD graphics; and 3D models in place of scenery.
- `texextract.exe`, which writes out the game's textures to work on.
- A **track editor** and a floodlight placer in photo mode, and a profiler (F11).

**Changed defaults**: fullscreen, widescreen, native resolution, the hardware renderer and its highest
quality settings. The DETAIL option is gone, because the tracks are always in high detail. If you
played 1.1, its saved FULLSCREEN, WIDESCREEN and RES stay as you had them.

## Features

- **The whole game**: every track forwards and reversed (12), all cars including the secret
  one, single races, the championship with its four leagues and unlocks, Time Attack with
  ghosts, Cone Carnage and Slalom, the intro demo, records, replays, the cheats, the P
  "car stereo" panel and the announcer.
- **Identical driving**: physics, collisions, CPU cars and the original's 100 Hz frame clock
  are reproduced bit for bit and checked against recordings of the DOS game. Original `.RPL`
  replays play back exactly. Heavier collisions are there as an option.
- **Hardware renderer** (OpenGL, the default): real-time lighting and soft shadows, reflections, rain,
  bloom, night driving by headlights, custom textures and 3D models. See
  [The hardware renderer](#the-hardware-renderer).
- **Repaintable cars** and **mirrored tracks**.
- **Any resolution**: from the original 320x200 up to 8K, or the window's own size, with the
  original's high-resolution (640x400) menus and HUD from 400 lines up.
- **Widescreen**: 16:10, 16:9, 21:9, 32:9 and anything in between. Races show more to the
  sides, the HUD keeps to the screen edges, and menus stay 4:3 with a blurred backdrop.
- **Smooth motion**: the game still runs at its original 50 steps a second, but pictures are
  drawn at your display's rate (60, 144, 240 Hz...), blended between steps.
- **Longer view distance**: 1x to 8x the original's draw distance, or no limit, fading out
  softly at the edge, so the designers' shortcuts and scenery show from far away.
- **Cleaner picture**: mipmapped textures (steady road lines in the distance), welded road
  joints, no cracks between road pieces, the sky follows the camera's roll, obstacles stand on
  the road, smooth turning at high resolutions. Each one can be switched back to the original
  look.
- **Fast multi-core software renderer** with SSE2 and AVX2 builds of its pixel filler, for the
  original's look (OPTIONS > VIDEO > RENDER SOFTWARE).
- **Sound**: the original's sound effects and announcer, CD music played straight from the CD
  image or from the CD's tracks ripped to MP3/FLAC/OGG/WAV, or the original's MIDI music through
  an emulated OPL3 (Sound Blaster 16) chip and a port of HMI's own MIDI driver. Separate
  volumes for announcer, engine, effects, rain and music.
- **Controllers**: gamepads, wheels, pedals and joysticks, hot-plugging, rumble, analog or
  digital axes, and a rebinding screen for keyboard and controller. Your old `CONTROLS.CFG`
  keys are imported.
- **Fullscreen or windowed**, vsync, frame limiter, all switchable live from OPTIONS > VIDEO.
- **Screenshots** (F12) and a **photo mode** with a free camera (F8), which also holds the track
  editor.

## System requirements

| | Minimum | Notes |
|---|---|---|
| OS | **Windows 10 or 11, 64-bit** | Windows 7 SP1 and 8.1 (64-bit) should work (SDL3 and the runtime support them) but are untested; Windows 7 needs its Platform Update for Direct3D 11, or `--renderer opengl`. No Visual C++ redistributable is needed. |
| CPU | **Any x86-64 (64-bit) processor** | Every 64-bit x86 CPU has **SSE2**, which is all the game needs. |
| CPU extensions | **AVX2 optional** | With AVX2 (Intel Haswell / 2013 and later, AMD Excavator / Zen and later) the renderer's pixel filler processes 8 pixels at a time instead of 4, which makes high resolutions noticeably faster. The picture is exactly the same either way; AVX2 is detected at start-up. |
| Cores | 2 or more recommended | The software renderer draws on every CPU thread, and so does working out a track's lamp light. The game logic itself is tiny. |
| Graphics | A GPU with OpenGL 3.3 for the hardware renderer | The defaults are the highest quality: on a modest GPU lower AA, REFLECTIONS, HEADLIGHT SHADOWS or RES first. RENDER SOFTWARE draws the 3D scene on the CPU, and any GPU with Direct3D 11, Vulkan or OpenGL shows it. |
| Sound | Any sound device | Optional (`--mute`). |
| Disk | About 25 MB for the program and its textures | The hardware renderer also keeps each track's baked light in `%APPDATA%\ScreamerHD\LIGHTMAPS` (3 GB at most). Plus your Screamer install, and its CD image or ripped music tracks if you want CD music. |
| Game | **Your own copy of Screamer, always** | DOS CD (full install), GOG or Steam. Nothing can be played without its data. |

As a rough guide for the software renderer, 1080p at 60+ fps works on any recent quad-core CPU; 4K at high refresh rates
wants a modern 6- to 8-core CPU with AVX2. Lower the resolution or view distance in
OPTIONS > VIDEO if it does not keep up. The driving is unaffected either way, because the
game always steps at its own fixed rate.

## Installing

1. **Download** `ScreamerHD-1.2.1-win64.zip` from the release page and unzip it anywhere, for
   example `C:\Games\ScreamerHD`.
2. **Copy your own Screamer files** (required) into the `SCREAMER` folder inside it, so that it looks like
   this:

   ```
   ScreamerHD\
     screamer.exe
     SDL3.dll
     opl3.dll
     texextract.exe   (writes out the game's textures, to make your own)
     textures\        (comes with the port: its edited textures and models)
     SCREAMER\
       GFX\        <- from your Screamer install
       DATA\
       CONFIG\
       REPLAYS\    (optional: your old replays and records)
       SCREAM.cue  (optional: CD music, with SCREAM.bin)
       MUSIC\      (optional: CD music as MP3/FLAC/OGG/WAV files, see below)
       ...
   ```

   Where to find them:
   - **DOS CD**: the folder you installed the game to (usually `C:\SCREAMER`). Do a full
     install so that `GFX` and `DATA` are on the hard disk. For CD music, also make an image
     of the CD as `SCREAM.cue` + `SCREAM.bin` (cue/bin, raw 2352-byte sectors), or rip its
     music tracks to files in a `MUSIC` folder (next point).
   - **CD music as audio files**: if you have ripped the CD's music to MP3, FLAC, Ogg Vorbis or
     WAV files (with any CD ripper), put them in a folder called `MUSIC` inside the game folder,
     named by their CD track number:

     ```
     SCREAMER\
       MUSIC\
         02.flac  03.flac  04.flac  05.flac  06.flac  07.flac  08.flac
     ```

     The usual names rippers give work as they are: `02 - Title.mp3`, `Track02.flac`,
     `track02.cdda.wav`, `Screamer - 02 - Title.ogg`. The CD's track 1 is the game's data, so
     the music is tracks 2 to 8; a rip that numbered the music from 1 (`01` to `07`) is
     recognised and moved up by one. Any sample rate, mono or stereo. A track in the `MUSIC`
     folder is played instead of the same track of a CD image, so you can also replace single
     tracks; tracks it does not have still come from the image if there is one.
   - **GOG / Steam**: the game's install folder. Their CD image (`SCREAM.DAT` and
     `SCREAM.gog`) is used for the CD music automatically.

   Instead of copying you can also:
   - put `screamer.exe`, `SDL3.dll`, `opl3.dll` and the `textures` folder straight into the game's own folder, or
   - start `screamer.exe --data "D:\path\to\Screamer"`, or
   - set the environment variable `SCREAMER_DATA` to the game's folder.

   File and folder names are matched without regard to case.
3. **Run `screamer.exe`.** The intro demo plays, then the main menu. If the game files cannot
   be found, a message says where they go. The first race on a track with lamps waits while their
   light is worked out (see [Lighting](#lighting)).

Nothing is written into the game's folder: settings, controls and replays go to
`%APPDATA%\ScreamerHD\` (see [Saved files](#saved-files)). Saves from test builds made before
the name Screamer HD (`%APPDATA%\ScreamerRecomp`) are copied over once. The first time, your original
`CONFIG\CHOICE.DAT` (settings, records, unlocked cars and tracks) and `CONFIG\CONTROLS.CFG`
(keys) are taken over from the game's folder.

To uninstall, delete the folder and `%APPDATA%\ScreamerHD`.

## Default controls

### Driving

| Action | Keyboard | Xbox-style gamepad |
|---|---|---|
| Accelerate | Up | Right trigger |
| Brake / reverse | Space or Down | Left trigger |
| Steer | Left / Right | Left stick or D-pad |
| Gear up / down (manual gearbox) | Page Up / Page Down | Y / X |
| Look back (hold) | B | Right shoulder (RB) |
| Headlights on / off | H | (none; can be bound) |
| Car stereo panel (pause) | P | Start |
| End the race | Esc | Back / View |

All driving controls can be rebound in OPTIONS > CONTROLS.

### In a race

| Key | Action |
|---|---|
| F1 | Bumper view (full screen, compact gauges) |
| F2 | Cockpit view (the car's dashboard) |
| F3 | Chase view (default) |
| F4 | Far chase view |
| M | Radar: cycle off and three sizes |
| P | Car stereo panel: pauses the race; pick a CD/MIDI track, change volumes, EJECT switches between CD and MIDI music |
| F8 | Photo mode: freeze the race, hide the HUD and fly a free camera (see below) |
| F7 | The ambient occlusion's settings (hardware renderer; see [SSAO](#ambient-occlusion-ssao)) |
| F9 / Shift+F9 | Next / previous view distance |
| F10 | Mipmaps on/off |
| F11 | The profiler: the graphics card in use, the resolution, frame graph, frames a second and what takes the time |
| F12 | Save a screenshot to `Pictures\Screamer` (with the profiler, if it shows) |
| Esc | End the race (asks PLAY AGAIN?) / leave the panel / leave a replay |

Photo mode (F8): W/S forward and back, A/D sideways, E or Space up, Q or C down, arrow keys
to look around, Shift moves 5x faster, Ctrl 5x slower. F12 takes the picture; F8 or Esc goes
back to the race. With the hardware renderer it has a few tools as well:

| Key (photo mode) | Action |
|---|---|
| Tab | [Track edit mode](#track-edit-mode) |
| N | Put the track's sun (or moon) where the camera looks |
| K / Shift+K | Add a [floodlight](#floodlights) here, shining where the camera looks / on a new row |
| J | Take away the nearest floodlight |
| X | Wireframe: over the textures, alone, through everything, off |
| G, V | Switch, to compare: the track's depth ORIGINAL / PURE, the cars' depth |
| Shift+L | The windows' reflections off and on (a note says which) |

### Menus

The menus always answer to the arrows, Enter and Esc, and to the gamepad's D-pad / left stick,
A (confirm), B (back) and Start, whatever the driving bindings are. On the main page Esc or the
pad's Back quits the game. On a pad without a Back button, hold B for 2 seconds to quit (a ring
fills in the corner; tapping B does nothing there).

Typing letters in the menus enters the original's cheat codes.

## The game

Everything from the DOS game's menus works as it did:

- **Single race** on any unlocked track, forwards or reversed, over 3, 5, 10 or 25 laps,
  at the unlocked difficulty levels.
- **Championship**: four leagues of six races. A top-three finish goes on to the next race;
  winning a league unlocks tracks and the next league.
- **Time Attack**, against the clock and optionally your saved ghost.
- **Cone Carnage** and **Slalom**.
- **Records**: the five best laps and total times per track, with the replays of record
  races. Your original records come over from `CHOICE.DAT`.
- **Replays**: every race is recorded; an instant replay is offered after a single race.
- **Options**: the original's, plus COLLISIONS and new SOUND, VIDEO and CONTROLS pages.
- **Mirrored tracks** (new in 1.2): every track also comes as its mirror image, so there are four
  versions of each (normal, reversed, mirrored, mirrored and reversed). On the track page they
  follow the unlocked tracks, with their models and names shown as in a mirror. It is the
  original's hidden MIRRO cheat made part of the game: the 3D view is flipped left to right and
  the steering turned round, while the cars drive the very same track underneath, so the
  driving, the records and the replays stay exactly the original's. The radar and the other
  cars' engine sounds are mirrored to match; the HUD stays readable. Signs and other lettering
  on the track read backwards, as in a mirror. A replay remembers whether its race was mirrored.
- **Network game** shows a "not supported" notice; multiplayer is not supported yet.
- **Cheats** typed in the menus work as in the original (unlock the secret car, all tracks,
  other obstacles, stop the clock, mirror and upside-down worlds).

## The hardware renderer

OPTIONS > VIDEO > RENDER HARDWARE (the default) draws the 3D view on the graphics card with OpenGL 3.3.
RENDER SOFTWARE is the [software renderer](#software-renderer), which keeps the original's look.
Everything in this chapter needs RENDER HARDWARE. It is only seen and heard: races, records and replays
are the same with either renderer.

The settings are in OPTIONS > VIDEO > ADVANCED and need no restart:

| Line | Choices (default first) | What it does |
|---|---|---|
| FILTER | TRILINEAR, NEAREST, BILINEAR | How textures are smoothed; NEAREST keeps the original's hard pixels |
| ANISO | 16X, OFF, 2X, 4X, 8X | Keeps the road sharp in the distance |
| AA | 8X, OFF, 2X, 4X | Smooth edges |
| FADE | DITHER, FOG | How the view distance ends |
| SCALE | SHARP, PIXEL, SMOOTH | How a picture smaller than the window is enlarged |
| TEXTURES | CUSTOM, ORIGINAL | The `textures` folder's pictures and models, or the game's own |
| REFLECTIONS | HIGH, OFF, LOW | Reflections in the cars, with the sun's highlights |
| SHADOWS | SOFT, ORIGINAL | Cast by the sun, or the original's dark patch under each car |
| LIGHTING | REALTIME, ORIGINAL, LAMPS DEBUG | The lighting below, or the textures as painted; LAMPS DEBUG shows only the lamps' light, on grey, for making tracks |
| BLOOM | ON, OFF | The glow about signs, lamps and neon |
| HEADLIGHT SHADOWS | ALL, OFF, OWN CAR, NEAR 2, NEAR 4 | Whose headlights cast shadows |
| HEADLIGHT QUALITY | HIGH, LOW, MEDIUM | How fine those shadows are |
| RAIN | ON, OFF | Rain on the tracks that have it |

If it runs slowly, lower AA, RES, REFLECTIONS or HEADLIGHT SHADOWS first. F11 shows what takes the time.

These have no menu line. They are on, and [switches](#hardware-renderer-switches) turn them off or set
how strong they are:

- **The sun** in the sky, with a glow and a lens flare when nothing hides it. The night track has a moon.
- **A soft sheen** of the sun on the road and its painted lines.
- **Motion blur** of the road as the camera moves.
- **Brake lights** that glow, and **lens flares** on headlights that face you.
- **Live screens**: the big screens at the start of tracks 1 and 4 show the race from a camera beside
  the track.
- **Smoother motion**: the tracks' animated pieces, planes and trams move between their steps as the
  cars do.
- **Rounder cars**: their shading is smoothed across small edges, and they are drawn by depth, so
  body parts no longer show through each other.

### Lighting

With LIGHTING REALTIME the sun lights each surface by its angle, with shadows from the track itself. The
sky lights what it can reach, less under bridges and in tunnels. Lamps, lit signs and floodlights light
what is near them. The release's edited textures have the shadows that were painted into the originals
taken out, so that the two do not add up.

The lamps' light, with its shadows and one bounce, is worked out once per track and kept in `LIGHTMAPS`
beside your saves (the 64 used last, at most 3 GB). It is made again when the track or its light maps
change. The first race on such a track waits on its loading screen (LIGHTING TRACK, with a bar; about 20
seconds) and uses all but one of the computer's processors at a low priority. Esc, Enter, Space or a
pad's button starts the race at once: the light is then finished behind it, with the lamps casting no
shadows until it is done. `screamer --bake-all` does every track ahead, mirrored ones too, with the
settings and textures of OPTIONS > VIDEO, and quits.

### Shadows

SHADOWS SOFT has the sun cast the shadows of cars, planes, helicopters, trams, obstacles and the
scenery's moving parts, softer the further they fall. The cars also shade themselves
(`--self-shadow off` stops it). Headlights and floodlights cast shadows of their own, below.

### Reflections and highlights

The cars reflect the track around them, all six ways: strongest in the glass, less in
the paint and least in the wheels, and more at a glancing angle. The sun's highlights come with it. On the
car select they reflect a studio instead. The scenery's windows reflect too, where a texture says which
parts are glass, each group of windows from a picture taken in front of it.

### Rain

It rains on track 3 (MAP3): falling drops, a grey sky with the sun behind it, a wet road with rough
reflections and puddles, splashes, haze and spray behind the cars. Drops sit on the cars' paint and glass,
run down their sides and are blown back at speed. In the driver's view there are drops on the glass,
which move to the outside of a bend, and wipers in the cockpit. OPTIONS > SOUND > RAIN is its volume. The
cars drive as in the dry. OPTIONS > VIDEO > ADVANCED > RAIN turns it off, and `--rain on|off|S` sets it for
any track, S being how hard, up to 2.

### Lamps, headlights and floodlights

- **Street lamps** on track 4 light the road with a beam each, in place of their see-through cones.
- **Headlights** light the road and the cars ahead in place of the original's painted beams, and cast
  shadows. They start on only on track 4. **H** switches yours on any track, though daylight outshines
  much of them. `--headlights off` brings the painted beams back; `--headlight-reach N` sets how far they
  reach.
- **Floodlights** light parts of tracks 3 and 4, with shadows sharp enough for a fence's bars. Cars near
  the camera cast shadows from the 3 brightest rows of lights on them (`--flood-car-shadows off|N`). You
  can [place your own](#floodlights).

### Ambient occlusion (SSAO)

The track is a little darker where what is round it hides it: the ground under trees, the foot of
walls and kerbs. **F7** (in a race or in photo
mode) shows its settings over the picture: `[` and `]` pick a line, `-` and `=` change it
(Shift more, Ctrl less). The lines: SSAO on or off; RADIUS, how far round each point is looked
at (in the track's units: the road is about 2000 to 4000 across); STRENGTH, how much it darkens;
CONTRAST, darker in the tight corners; BIAS, what is less than this nearer does not count;
DISTANCE, none past this far away; SPARE BRIGHT, lamps and lit windows darkened less; SAMPLES
per pixel (more: smoother, slower); SHOW ONLY THE SSAO, the occlusion alone in grey for tuning;
and BACK TO THE DEFAULTS. They are kept in `SSAO.TXT` beside `CHOICE.DAT`. On the command line:
`--ssao on|off|show` and `--ssao-settings radius,strength,contrast,bias,distance,spare,samples`
(then `SSAO.TXT` is neither read nor written). It covers the track and its scenery, not the cars.

### Track geometry

The original has no depth buffer. It draws in a fixed order with some clever tricks, which leave things
showing through each other at high resolutions. The hardware renderer decides by depth alone, and for that
tracks 1 to 5 had some of their geometry repaired by hand: seams closed, faces that relied on the
drawing order moved, and backs added to kerbs. The repairs come with the program and are only drawn: the
car drives on the track's own surface.

`--depth original` goes back to the original's order, which is also what RENDER SOFTWARE uses. You can
change the geometry yourself in [track edit mode](#track-edit-mode).

### Repainting the cars

On the car select, **Up** opens the selected car's paint: TINT 1 to 3 and WHEELS, as many as the car's
textures have. Up/Down picks a line, Left/Right steps through 26 colours and STOCK, and Esc or Enter
closes and saves. The car on the screen changes as you go. In a race only your car wears it; the others
keep their stock paint. Each paint scheme keeps its own colours. It needs TEXTURES CUSTOM.

## Systems in detail

### Simulation and timing

The game logic is a line-by-line reconstruction of the original `STARTL.EXE`, with every
function and data structure named and documented in the source (`src/core/`). It keeps the
original's frame clock: a 100 Hz timer, game steps of at least 2 ticks (at most 50 steps a
second), the original's smoothing of the step length and its frame-rate damping table. The
x87 floating-point precision of the original is reproduced where it matters, so car physics,
collisions with walls, obstacles and CPU cars, the CPU drivers and the gearbox produce the
same numbers as the DOS game, bit for bit. This is verified by automated tests that replay
recordings of the original running in DOSBox and compare every frame.

Rendering and sound do not feed back into the simulation, so every graphics and sound option
is free to differ from the original without changing how the car drives.

### Collisions

OPTIONS > COLLISIONS (or `--collisions original|weighty`) chooses what happens when cars touch walls and
each other:

- **ORIGINAL** (default): exactly the DOS game's, bit for bit. A hit is a fixed shunt, whatever the angle.
- **WEIGHTY** (new in 1.2): walls and cars are bodies with mass. A straight hit stops the car and a
  glancing one hardly slows it, cars rub along a wall or each other instead of bouncing off, a car hit from
  behind is pushed on, and cars collide by the outline of their bodywork.

Engine, grip and steering are the same in both. A replay remembers which one its race was driven with.

### Software renderer

RENDER SOFTWARE draws the 3D view on the CPU, in the original's colours. It is a new renderer, not a copy
of the original's column fillers. View distance, mipmaps, full detail far away, smooth motion and the fixes
below are the same with the hardware renderer:

- **Perspective-correct textured polygons with a depth buffer**, in the original's 256-colour
  palette, at any resolution. The projection matches the original's at 320x200 and scales
  with the picture.
- **All the original's material types**: textured, textured with holes, flat, darkened
  (shadows), translucent (glass, water) and animated textures, moving glass reflections on
  the cars, tyre smoke, the crash tumble, wheels that steer, roll and lean.
- **Multi-core**: each picture is split into rows drawn on every CPU thread (`--threads`).
  The pixel filler is built twice, for SSE2 and for AVX2, and picks the best your CPU has
  (`--fill`). Both give exactly the same pixels.
- **Smooth motion**: the game steps 50 times a second; pictures in between are blended from
  the last two steps, so the game looks smooth on high-refresh displays without changing the
  simulation.
- **View distance** (`--view-distance`, F9, OPTIONS > VIDEO > DISTANCE): 1x, 1.5x, 2x
  (default), 2.5x, 3x, 3.5x, 4x, 5x, 6x, 7x, 8x the original's far clip, or MAX (no limit).
  The far edge fades out in an ordered dither instead of popping.
- **Full detail far away**: distant objects are drawn in full detail by default. FAR MODELS
  LOW (`--lod`) uses the original's simpler distant versions instead.
- **Mipmaps** (default on, F10, `--mipmaps`): textures seen squeezed in the distance are drawn
  from smaller averaged versions, halved separately along each axis so that the road's painted
  lines stay sharp and steady instead of breaking into dashes. Averaged in linear light and
  matched back to the palette. `--mip-sharpness` tunes it.
- **Fixes to the original's picture**, each switchable back:
  - welded road joints, so painted lines do not step at every joint (`--weld-joints`);
  - no hairline cracks between road pieces (`--seal-edges`, `--texture-edges`);
  - cones, barriers and signs standing on the road instead of half sunk into it
    (`--ground-obstacles`);
  - the sky tilts with the camera's roll (`--sky-tilt`);
  - camera, car and sky angles keep their fraction, so slow turns do not judder at high
    resolutions (`--smooth-turn`);
  - non-flat faces tested half by half, closing holes such as the cliff on track 6
    (`--folded-faces`).
- **HUD and menus**: the original's 320x200 graphics, or the 640x400 set of the original's
  high-resolution `STARTH.EXE` when the picture has 400 lines or more (`--ui`).

### Display, resolution and widescreen

The 3D scene is drawn at the **render size** (OPTIONS > VIDEO > RES, or `--render-size`) and
then scaled to the window by the graphics card: through the game's own OpenGL or, where there is no
OpenGL 3.3 or with `--video-api sdl`, through SDL3 (Direct3D; `--renderer` picks another of its drivers), which
only the software renderer can use. NATIVE, the default, draws at the window's own size. Pictures larger than the window are
averaged down (supersampling).

- **WIDESCREEN ON** (the default; `--aspect wide`): the picture takes the window's shape with square pixels.
  Races show more to the sides; the HUD keeps to the screen's edges; the menus stay 4:3 in the
  middle with a blurred copy of their backdrop in the side bars.
- **WIDESCREEN OFF** (`--aspect 4:3`): the original's picture shape, letterboxed in any window.
- Resolutions offered: NATIVE, the 4:3 sizes (including 320x200 and 640x400) and, with
  widescreen, 16:10, 16:9, 21:9 and 32:9 sizes up to 8K, each labelled with its shape.
- **Fullscreen** (the default) is borderless at the desktop's resolution.
- **Vsync** (default on) and a **frame limiter** (30, 60, 75, 120, 144, 165, 240 or off).

Every VIDEO setting applies immediately, without a restart.

### Sound and music

All sound is mixed in software at 44.1 kHz stereo and played through SDL3.

- **Sound effects** are the original's 8-bit 11 kHz samples, played with the original sound
  driver's volume, pitch, pan and looping: engine pitch from the revs, up to three CPU car
  engines with doppler and distance, skids, crashes, wall scrapes, track sounds (trucks,
  planes...). Resampling is smooth (linear) by default; `--audio-filter nearest` gives the
  original driver's crunchier sound.
- **The announcer**: countdown, wrong way, taking the lead, lapping, bends ahead and the rest.
- **CD music**: the original's soundtrack is CD audio. It is played straight from the CD image
  (`SCREAM.cue`/`.bin`, or `SCREAM.DAT`/`.gog` as GOG and Steam ship it), the same tracks the
  game picks for the menu, the intro and each track. Instead of an image, the CD's tracks can
  be MP3, FLAC, Ogg Vorbis or WAV files in a `MUSIC` folder in the game folder, named by CD
  track number (`02.flac` to `08.flac`, see [Installing](#installing)); a track found there is
  played in place of the image's. The menu plays track 4, the intro track 3, and the six
  tracks 3, 5, 6, 3, 5, 6.
- **MIDI music**: the original's MIDI versions (for players without the CD) from
  `DATA\MUSIC.DAT`, played on an emulated Yamaha OPL3 (the Sound Blaster 16's FM chip,
  [Nuked-OPL3](https://github.com/tgies/Nuked-OPL3-fast)) driven by a register-for-register
  port of HMI's original OPL3 MIDI driver, so it sounds as the DOS game did on a Sound Blaster.
- OPTIONS > SOUND: separate **ANNOUNCER, ENGINE (yours), EFFECTS, RAIN and MUSIC** volumes (0-10),
  and **CD MUSIC / MIDI MUSIC**. Without a CD image or `MUSIC` folder the MIDI music plays
  automatically.
- **In the cockpit view** (F2) the other cars, the track and the rain are heard through the car's body:
  quieter and duller, with the rain's drops on the roof and the windscreen, while your own engine and what
  hits your car are louder. The music and the announcer stay as they are. `--cabin-sound off` leaves it out.
- The P panel in a race works in both modes: track buttons, the volumes, and EJECT switches
  between CD and MIDI music.

### Controls and controllers

- **Keyboard, gamepads and joysticks** (wheels, pedals, sticks) all work at once and can be
  plugged in and out at any time. Any controller drives, or OPTIONS > CONTROLS > PAD picks one.
- **Rebinding**: OPTIONS > CONTROLS > KEYBOARD and CONTROLLER list the eight driving actions
  (accelerate, brake, steer left, steer right, gear up, gear down, look back, headlights). Each takes two
  keys and two controller inputs: a button, a hat direction or an axis direction. Enter on a
  line waits for the new key or input (Esc or the pad's Back cancels); the new one becomes the
  first and the old first moves to second. The race's own keys (P, M, F1-F12) cannot be taken.
- **Analog or digital axes**: on the CONTROLLER page, Left/Right on an action switches its
  axes between analog and digital (read as a key, like the original's "joystick as keys").
  Pedals that rest at one end of their travel use the whole travel.
- **RUMBLE ON/OFF**: vibration follows what the car does (crashes, wall hits, skids, bumpy
  ground). It never feeds back into the driving. Applies at once.
- **DEFAULTS** puts all bindings back.
- **Your old keys**: the first time, the keys set in the original's SETUP.EXE
  (`CONFIG\CONTROLS.CFG`) become each action's first key, with the defaults second.
- **Identical handling**: whatever is bound, the game receives its inputs exactly as the
  original's control code produced them (keys at full value with the original's ramps; axes
  through its clamp and dead zone; a brake pedal set directly; the stick as the steering
  angle), so the car handles as in the original and replays stay exact.

### Replays, ghosts and records

- Every race is recorded in the original's `.RPL` format (the inputs of every frame) and
  played back by running the race again, so replays are tiny and exact.
- After a single race, an **instant replay** is offered. Record-breaking races keep their
  replay, viewable from the records page ("R"). Replays use the original's TV-style trackside
  cameras.
- Original replays from the DOS game's `REPLAYS` folder play back too, as do its Time Attack
  ghosts (`MAPn.ATK`).
- `--replay FILE.RPL --track MAPn` plays a replay file from the command line.

### Menus and options

The menus are the original's 3D menus, rebuilt. Pages with more than six lines scroll. New ones:

- **OPTIONS > COLLISIONS**: ORIGINAL or WEIGHTY (see [Collisions](#collisions)).
- **OPTIONS > SOUND**: ANNOUNCER, ENGINE, EFFECTS, RAIN, MUSIC volumes; CD MUSIC / MIDI MUSIC.
- **OPTIONS > VIDEO**: FULLSCREEN, WIDESCREEN, RES, DISTANCE, RENDER (SOFTWARE/HARDWARE) and ADVANCED.
- **OPTIONS > VIDEO > ADVANCED**: VSYNC, FPS LIMIT, FAR MODELS (FULL/LOW), MIPMAPS, and the
  hardware renderer's settings, listed in [its chapter](#the-hardware-renderer).
- **OPTIONS > CONTROLS**: KEYBOARD, CONTROLLER, RUMBLE, PAD, DEFAULTS.
- **The car select**: Up opens the car's paint (see [Repainting the cars](#repainting-the-cars)).

The original's DETAIL option is gone: the tracks are always the high-detail ones, with their moving
scenery. With WIDESCREEN OFF, RES offers only 4:3 sizes.

### Saved files

Everything is kept in `%APPDATA%\ScreamerHD\`:

| File | Contents |
|---|---|
| `CHOICE.DAT` | The original's settings file (car, track, name, records, unlocks, options), with our SOUND, VIDEO, collision and paint settings appended. The DOS game can still read the original part. |
| `CONTROLS.INI` | Key and controller bindings, rumble, chosen pad (plain text). |
| `SUNS.TXT`, `LIGHTS.TXT`, `SSAO.TXT` | Each track's sun and light, the floodlights, and the ambient occlusion's settings (see above). |
| `TRACKS\` | The tracks' reworked geometry, and your own edits of it. |
| `LIGHTMAPS\` | The tracks' baked lamp light (at most 3 GB). Safe to delete: it is made again. |
| `REPLAYS\` | Replays of record races (`REPLAY<track><n>.RPL`). |
| `MAPn.ATK` | Time Attack ghosts, in the original's format. |

`SUNS.TXT`, `LIGHTS.TXT`, `SSAO.TXT` and the files of `TRACKS` are written at the start where they
are missing, and never touched where they are there: delete one to have the original back.

In all of these text files, and `tints.txt` in the textures folder, `#` starts a comment, on a line of
its own or after what a line says; a `#` before a line switches it off. The game keeps your comments
when it saves a file. One at the end of a line goes when that line does, as when you take a
floodlight away:

    # MAP3 in the evening
    MAP3 0.9 0.2 0.3 0.6 255 200 150   # was 0.35

Screenshots (F12) go to `Pictures\Screamer\`. Command-line options override the saved settings
for that run only.

## Making your own textures, models and lights

All of this needs the hardware renderer, except that 3D models also show in the software one. The release's own textures and models are in the `textures` folder
beside the program; your files go there too, or in a folder of your own given with `--textures DIR`.

### Replacement textures

Any texture of the game can be replaced by a full-colour PNG, at the original size or any whole
multiple of it (4x, 8x ...):

1. Run `texextract.exe` once. It writes every texture of the game to `textures_original`
   beside the program, sorted into `cars\AUTO00` ... (named after the model part and face using them:
   `MV_mauto` is the body, `fauto` / `rauto` the front and back, the short ones the wheels; `_paint1` /
   `_paint2`: the car's first or second paint scheme, as the two cars of each model wear them),
   `objects\...` (smoke, shadows, the moving scenery) and `tracks\MAP1` ... with `road`, `scenery`, `sky`, `other` and `unused`
   folders (`low` holds what the low-detail tracks have of their own), plus `textures.csv`
   listing each texture's size, type and what uses it.
2. Copy the ones you want to change into a `textures` folder beside the program (any
   subfolders) and edit them. Keep the `_<12 hex digits>` part of the file name: it names the
   texture, and `_f<N>` right after it a frame of an animated one and every frame showing the same
   picture (a car's 8 frames are mostly two pictures, one per paint scheme; a file without `_f` serves
   every frame). Anything before or after is free: `MAP1_sky_<hash>_edit.png` works. Only the words of
   the maps and layers below mean something there. Copy only what you change: if two files name the same
   texture, the first by name is used.
3. OPTIONS > VIDEO > ADVANCED > TEXTURES CUSTOM uses them (the default); TEXTURES ORIGINAL
   turns them off. Turning them on again reads the folder again, so edits show without a
   restart.

A car's or object's texture is named after the part of the model that uses it, so one file
changes it on every track (each track's copy differs by a stray texel or so). Where a track has
another picture of it (the night track's hoods of `AUTO00` and `AUTO05`, with their headlights
open), that is written too, with the track in its name (`MV_mauto_02_paint1_MAP4_<hash>_f0.png`):
it is replaced by a file of that name on that track, else by the one for every track.

A track's name as a word of its own before the hash makes any file one for that track alone, also
where the texture is the same on every track: `MV_mauto_01_paint1_MAP4_fadd85043b53_f0_fullbright.png`
lights `AUTO01`'s lamps on MAP4 only. It works for pictures and for every layer (`_fullbright`,
`_glow`, `_emit`, `_light`, `_bloom`, `_gloss`, `_tint<N>`, ...). On its track it wins over the file
of that kind and frame for every track; what it has no file for comes from those. (As the first word
it means nothing: `MAP4_m40_<hash>` serves every track with that texture.)

A track's texture is named after its colours, which are the track's own. Transparent textures take
their holes from the PNG's alpha, and so do solid ones whose PNG has transparent pixels. The
translucent and darkening materials (glass, shadows, smoke) work through the palette's
tables and cannot be replaced. The software renderer always draws the originals.
`--textures DIR` reads another folder, `--textures off` none.

### Lighting and glow maps

A texture may come with maps: pictures named like it with one more word right after the hash (or after
the frame). They need LIGHTING REALTIME, except `_gloss` and `_bloom`. They replace nothing by themselves.

| Map | On | What it does |
|---|---|---|
| `_gloss` | cars, the scenery's glass | A greyscale picture: white reflects the most, mid grey about what paint does without one, black not at all. A car with some gloss maps is matte wherever it has none. Other moving objects do not use it |
| `_emit` | track and scenery | Its opaque texels glow in their own colour and light what is near |
| `_light` | track and scenery | Lights what is near as `_emit` does, but the texture is drawn as it is |
| `_fullbright` | everything | A mask of the texels that show the texture's own colour at full brightness, whatever the light, and light nothing else. Its alpha says how much, or its brightness in a picture without transparent texels |
| `_bloom` | everything | A soft halo about the texels, as on a neon sign, in the picture's colour (black: none); its alpha says how strong |
| `_glow` | cars | Marks the headlights and brake lights (below) |

For example `MAP1_m10_<hash>_emit.png`, or `MAP4_m40_<hash>_f0_fullbright.png` for one frame. With both
`_emit` and `_light` their light adds up and only `_emit` glows; neither lights anything from a moving
object. Where they change between a texture's frames, the lamps switch as they show, with their shadows.

Where an animated texture has both a map for one frame and one for all frames (`MAP4_m169_<hash>_f3_fullbright.png`
and `MAP4_m169_<hash>_fullbright.png`), that frame gets the two together: `_fullbright` and `_bloom` where
either is, `_emit` and `_light` the frame's where it glows and the other's elsewhere, `_gloss` the frame's
over the other's. The frames without one of their own get the one for all frames as it is.

On a car `_bloom` is for what always glows, on every track, such as the thruster at the back of
`AUTO06`: one map for each of its pictures (`MV_mauto_37_<hash>_f0_bloom.png`: braking, `_f2`: not
braking, `_f3`: not braking and slow), each in its picture's colours, and the halo changes with them. In
a race a car's texture with `_bloom` maps fades from one picture to the next over half a second, its
`_fullbright` and its halo with it; a car's textures without them (the brake lights) change at once.

A car's `_glow` (`rauto_16_paint1_<hash>_f0_glow.png`, on any of its textures) marks its lamps: each
patch of opaque texels is one, with a halo in the patch's average colour:

| Lamp | What it is |
|---|---|
| on the car's front, white, yellow, blue, ... (anything but red and orange) | a headlight: its halo, with a white middle, shows whenever the car's headlights are on (MAP4 with the lighting on), and its lens flare sits there |
| on the back, or red or orange | a brake light: shows while the car brakes. White or grey there means the usual red |

Only the hue counts, not how light it is painted, and all of a texture's frames' maps count
together. A texture with a `_glow` shows only the lamps marked in it; without one its brake lights are
found by themselves (an empty, fully transparent `_glow` turns them off), and a car without marked
headlights has its flares where the game finds its lamps.

### Paint layers

A car texture can also come as layers, so that the player's car can be repainted:
greyscale `_tint1`, `_tint2`, `_tint3` layers, a `_tintwheel` layer for the wheels' colour and an
optional `_notint` layer, named like the
texture with the layer after the frame (`MV_mauto_21_paint2_<hash>_f4_tint3.png`). Each layer
covers its own texels (the rest transparent); tint layers take their group's colour, the
`_notint` layer stays as it is. Layers win over a plain file for the same frame. A group's
average grey shows exactly the chosen colour; darker greys come out darker, lighter ones
towards white, so the shading and highlights stay.

An area with more than one colour of its own (a number running from yellow to dark orange) can be a
`_hue1`, `_hue2` or `_hue3` layer instead, in its full colours. It goes on the same paint line as
the tint layer with its number; its colours are turned round the colour wheel by as much as the
chosen colour is from their average, with their saturation and brightness scaled the same way, so
they keep their differences. On STOCK it shows as it is.

Layers can have a part of the gloss map each (`_tint1_gloss`, `_notint_gloss`), put together into the
frame's. STOCK is the texture as it is under the layers, or the colour a `tints.txt` in the `textures`
folder gives, e.g. `AUTO00 1=#1040e0 2=#ffd000` (first paint scheme) and `AUTO00/2 3=#c81010` (second);
`W=` is the wheels'.

### Menu and HUD graphics

The menus', logos' and HUD's graphics work the same way. `texextract` writes them, from the
640x400 set, to the `ui` folder:

| Folder | Holds |
|---|---|
| `ui\backdrops` | The menu pages' backdrops, the title and the loading picture |
| `ui\sprites\MENU`, `GAME`, `LOGO` | Menu graphics; start lights, gauges and other race graphics; logos |
| `ui\fonts\<sheet>_font<N>_mode<M>` | One picture per character. The mode is the colouring the game draws that font in, so each colouring has files of its own |
| `ui\overlays` | The dashboards of the cockpit view and the other full-screen overlays |
| `ui\models\ALETTER` | The faces of the 3D block letters that spell the menu lines |

- One file serves both the 320x200 and the 640x400 graphics, and these pictures can be any size, not
  only whole multiples: they are fitted to the space of the original, so keep its shape.
- A picture of the original size keeps its hard pixels; any other size is drawn smoothly.
- Alpha is used in full (half-transparent works), except in backdrops, which are opaque.
- Lines and needles (the radar, the gauges' hands, the radio's level meter) are drawn by the game, not
  from pictures, and stay as they are. Three championship pages colour a font slightly
  differently in the original; a replacement has the same colours on all pages.

### 3D models

A track's scenery object (a street lamp, a sign; not the road, walls or anything else the cars touch,
and nothing that moves) can be replaced by a 3D model in a `models` folder of the textures folder:

1. Find the object, with a tool that is [built from the source](#building-from-source):
   `objexport.exe MAP4 --near X,Z` lists the objects placed near a spot (photo
   mode, F8, shows where you are), each with its key. `objexport.exe MAP4 --object 260 --out DIR`
   writes it as `MAP4_object260_<key>.obj`, to model on.
2. Save the model as a Wavefront `.obj` whose name ends in `_<key>.obj` (as the textures' hash:
   `MAP4_streetlamp_7830290e356b.obj`). Game units, y up, as the exported object is; faces turning
   anticlockwise seen from their front (Blender's export does that with Y up, forward -Z).
   A `.glb` (glTF) model becomes one with the source's `py -3.14 tools/glb2obj.py model.glb DIR NAME_<key> --height H
   --bottom B` (H and B from the exported object), its materials' pictures beside it (`--edges Glass=0.15`:
   a material without a texture darkening a little towards each piece's edges); Draco-compressed
   ones need `pip install DracoPy`.
3. Each `usemtl` names a picture beside it in the `models` folder, `usemtl lamp_pole` being
   `lamp_pole.png`, with its maps as `lamp_pole_emit.png`, `_fullbright`, `_bloom`, `_light` and
   `_gloss`; or one of the track's own materials by the name the export gives it
   (`213_7db0a217b6aa_58x100_t14`: MAP4's light cones, which also says where the lamp's light is).
   Transparent texels in a picture are holes.

The model is drawn wherever the track places the object, by both renderers (the software one in the
track's colours), and casts shadows; collisions keep the original. It is read when the track loads.

### Suns, moon and weather

`SUNS.TXT` beside `CHOICE.DAT` has a line for each track. **N** in photo mode puts the sun where the camera
looks and saves it there. A line is the track, the direction towards the sun, its strength, and then, each
if wanted, its colour, `moon` or `sun`, the light from all round and the rain:

    MAP4 -0.928 0.369 -0.053 0.25 200 200 255 moon ambient 0.2 0.25 0.4 rain 0.5

Colours are on a 0-255 scale, but may go higher, up to 1000, for a brighter sun; `ambient` multiplies
the sky's light (1 1 1: as it is, up to 4); `rain` is how hard (0 none, 1 the usual, up to 2). Two
pictures straight in the textures folder change what is seen: `moon.png`, and `studio.png`, what the
cars reflect on the car select (all round in one picture twice as wide as high, straight up along its
top edge).

### Floodlights

Spotlights placed by hand, with the lighting on, from a `LIGHTS.TXT` in the
textures folder (it goes with the textures) and one beside CHOICE.DAT (your own; where it has a
track's lights, the pack's for that track are left out). Each lights what it is aimed at, with
shadows sharp enough for a fence's bars (a shadow map for each of a track's first 32; further
ones are baked with the other lamps), and the cars as they pass. The cars cast shadows from them
too, onto the track and onto each other: each car near the camera from the 3 brightest rows of lights
on it, each row casting one shadow as if from a light in its middle (a light of no row: from itself;
`--flood-car-shadows N` for another number, `off` for none). A line a light, `#` for a comment:

    TRACK  X Y Z  aim AX AY AZ  R G B  STRENGTH  CONE  [row N]  [size S]  [to X2 Y2 Z2 COUNT]

where it is (y up), the way it shines, its colour (0-255), how bright (1: about one of MAP4's
street lamps; across a track takes a hundred or so), the cone's width in degrees; lights of one
`row` hang under a dark bar drawn along them (without: a disc alone); `size` is the glowing
disc's width (140); `to` makes COUNT lights evenly from the first place to the second. In photo
mode (F8) **K** puts a light where the camera is, shining where it looks, on the row of the last
one (**Shift+K**: a new row), and **J** takes away the nearest; both are saved at once to your own
LIGHTS.TXT. A picture of your own takes the place of the bars and discs: `MAP4_floodframe.png`
(the track's name first; anywhere in the textures folder), drawn once for each light, its middle
where the light is and facing where it shines, level along the row; clear texels are cut out. It is 4
times `size` wide, but no wider than from one light of its row to the next, so a row's pictures
meet end to end. `MAP4_floodframe_bloom.png` is its glow, as the other textures' `_bloom`, and where
it glows the picture shows at full brightness (or where a `_fullbright` map says). The
light itself still comes from LIGHTS.TXT: without lights there, no picture is drawn. For
example, over the grandstands left of MAP4's start straight:

    MAP4 -9000 5830 -30200 aim 0.86 -0.5 0 255 245 220 120 45 row 1 size 360 to -9000 5830 -23000 6
    MAP4 -9000 5830 -14200 aim 0.86 -0.5 0 255 245 220 120 45 row 2 size 360 to -9000 5830 -7000 6

### Track edit mode

Tab in photo mode: fix gaps and misaligned corners of the track by hand.
The mouse points (hold the right button to look around); WASD and the rest still fly.

| Key | Action |
| --- | --- |
| Click / Shift+click | Pick a corner / add one to the picked (click it again to take it out) |
| Ctrl+click | Pick an edge (both its corners); Ctrl+Shift+click adds one |
| F / Shift+F | Pick the face under the mouse (all its corners) / add one |
| K | Pick all of the piece (its corners and faces) something is picked of |
| N | Copy the piece something is picked of (only to look at: the car does not drive on it); the copy is picked, to be dragged (DEPTH PURE only) |
| Shift+N / Ctrl+N | Copy it next to itself along the axis shown (R picks it, Shift+R the piece's own), the way the axis points / the other way: the copy's edge on the piece's, as for a grid of ground pieces. Again to go on (the copy is picked) (DEPTH PURE only) |
| Drag | Move what is picked across the screen (Shift: up and down; Ctrl: along the ground) |
| B | Cut the picked faces up: every edge halved and joined in the middle; the parts are picked then (DEPTH PURE only) |
| V | Add a corner to the face under the mouse, or to its edge (DEPTH PURE only) |
| H | Hide the picked faces (DEPTH PURE only) |
| T | The piece's texture tiles where you move its corners, or stretches with them; ground sheets and cliffs tile to begin with (DEPTH PURE only) |
| Mouse wheel, [ / ] | Turn what is picked about the axis shown, 1 degree (Shift: 15, Ctrl: a tenth; K first for the whole piece) |
| O | The wheel (and [ / ]) scales instead: 5% a step (Shift: 50%, Ctrl: 1%); again: turns |
| R / Shift+R | The next axis (x red, y - up - green, z yellow; scaling: or every way) / the world's axes or the piece's own |
| Ctrl+R | Lock moves to the axis shown (drawn thicker): dragging, the arrows and Page Up / Down, and N's copies then only go along it, and R / Shift+R change which it is. To move copies of a group along one axis: Shift+click a corner of each object, K, Ctrl+R, N, then drag. Ctrl+R again: free |
| P | Swap DEPTH ORIGINAL and PURE, which have edits of their own |
| X | Wireframe over the textures, wireframe alone, wireframe through everything, off (also outside the edit mode) |
| M | Two corners (or two edges, end to end) meet half way; more than two: all meet in their middle |
| J | The second corner (or edge) is moved onto the first |
| L | A ball at the mouse (on the corner it points at, else on what is there): the wheel sizes it (Shift faster, Ctrl finer), Enter or M puts every corner inside it, hidden ones too, together in their middle; L or Esc puts it away |
| Arrows, Page Up / Down | Nudge the picked corners 1 unit (Shift: 8, Ctrl: a quarter) away from you, sideways, up or down |
| Del / Backspace | Put the picked corners back where they were |
| Ctrl+C | Copy what is picked as text (every corner and face of the picked pieces and of those touching them) to the clipboard and to `TRACKS\MAPnH_PICKED.TXT` beside the edits, to work on outside the game |
| Alt+arrows | (Depth pure) Slide the texture on the picked faces (F), or at the picked corners on every face there: left and right across it, up and down along it (Shift: 8 steps; 256 steps is once across the texture). Neighbouring faces that share those corners stretch to follow |
| Ctrl+T | (Depth pure) Make the picked faces one flat wall: their corners move straight onto one plane (closing the small depth steps the shading darkens), and each material's texture is laid evenly over them, fitted to how it lies now in steps finer than the original's, so it runs straight across the quads. Works across pieces. Ctrl+Shift+T instead puts the picked faces (one texture, filling one shape without notches) away for a single new face over them, the texture laid on it the same way: no seams between them at all |
| Ctrl+B | (Depth pure) Close the picked face's texture behind, all over the track: every face of that texture standing on the edge of another face whose far edge has nothing on it (a kerb's side along the road, its top behind it) gets a copy on that far edge, facing the other way, so the skybox no longer shows through from behind. Once per texture (MAP3's kerbs use two); Ctrl+B again on it takes the backs away |
| Ctrl+Z, Ctrl+Y | Undo, redo |
| Ctrl+F | (Depth pure) Make a flat over the picked corners (three or more), seen from both sides |
| Ctrl+L | Line up the picked corners on the straight line between the first and the last picked |
| U | Lock the road: its faces, corners and pieces cannot be picked. Again: unlocked |
| G / Shift+G | Fly to the next / previous gap the automatic welding left open (red) |
| Esc | Drop the picked corners (with none picked: leave photo mode) |
| Tab | Leave the edit mode |

Every change is saved at once to `TRACKS\MAPnH.TXT` (with DEPTH PURE: `MAPnH_PURE.TXT`, which is
only used with it, on top of the other) next to your saves
(`%APPDATA%\ScreamerHD`) and used every time the track is
drawn. The game's files are not changed, and the edits only change the picture: the car drives on
the track's own surface whatever you move, so races stay exactly as in the original. `MAPnH_PURE.TXT`
holds the release's own repairs to begin with: delete it and they are written again at the next start.
Delete `MAPnH.TXT` to undo everything in it. `--track-edits off` leaves all edits out.

## Command-line switches

`screamer.exe --help` lists them all. Options given on the command line win over the saved
settings for that run.

### Everyday

| Switch | Meaning |
|---|---|
| `--data DIR` | The original game's folder (default: `SCREAMER_DATA`, then a `SCREAMER` folder next to the program, then the program's own folder). |
| `--fullscreen` / `--windowed` | Borderless fullscreen or a window (default: as OPTIONS > VIDEO). |
| `--size WxH` | Window size. |
| `--render-size WxH` | Internal resolution of the 3D view (e.g. `1920x1080`). |
| `--aspect MODE` | `4:3`, `wide` (widescreen), `stretch` or `square` (default: as OPTIONS > VIDEO > WIDESCREEN, which starts on). |
| `--ui low\|high\|auto` | HUD and menu graphics: 320x200, 640x400, or auto (640x400 from 400 lines). |
| `--vsync on\|off` | Wait for the display's refresh (default on). |
| `--frame-limit N` | At most N pictures a second (0: no limit). |
| `--view-distance X` | Times the original's draw distance (1-8; 0: no limit; default 2). |
| `--level N` | Opponent level 0-4 (default 1). |
| `--renderer NAME` | SDL renderer: `direct3d11`, `direct3d12`, `vulkan`, `opengl`, `software`, `gpu`. |
| `--renderer3d software\|hardware` | The 3D view drawn by the CPU or on the graphics card with OpenGL (default: as OPTIONS > VIDEO > RENDER, which starts on HARDWARE). |
| `--depth original\|pure` | What covers what on the tracks: the original's drawing order, or depth alone, with the reworked track geometry (default: `pure` with the hardware renderer, `original` in software). |
| `--collisions original\|weighty` | See [Collisions](#collisions). |
| `--video-api sdl\|opengl` | The picture through SDL's renderer or the game's own OpenGL 3.3 context (default: `opengl`; `sdl` needs `--renderer3d software`). |
| `--textures on\|off\|DIR` | Replacement textures from the `textures` folder beside the program, or from DIR (hardware renderer; OPTIONS > VIDEO > ADVANCED > TEXTURES). |
| `--threads N` | Threads drawing the 3D view (default: all CPU threads). |
| `--mute` | No sound at all. |
| `--volumes A,E,F,M[,R]` | Announcer, engine, effects, music and rain volumes 0-10. |
| `--sfx-volume N`, `--music-volume N` | Overall effects / CD music volume 0-100. |
| `--no-music`, `--no-speech` | No music / no announcer. |
| `--music-source cd\|midi\|auto` | CD audio (image or `MUSIC` folder), MIDI on the OPL3, or CD when there is CD audio. |
| `--audio-filter linear\|nearest` | Smooth or original-style resampling of the effects. |
| `--replay FILE` | Play back a `.RPL` replay (with `--track` for its track). |
| `--cabin-sound on\|off` | In the cockpit, the sounds outside the car muffled (default on). |
| `--save-dir DIR` | Keep settings and replays in DIR instead of `%APPDATA%`. |
| `--version`, `--help` | Version / list of options. |

### Hardware renderer switches

Those with a line in OPTIONS > VIDEO > ADVANCED start as that says. *S* is a strength: 1 the usual, 0 none.

| Switch | Meaning |
|---|---|
| `--filter nearest\|bilinear\|trilinear`, `--aniso 0\|2\|4\|8\|16`, `--msaa 0\|2\|4\|8` | FILTER, ANISO and AA. |
| `--fog on\|off`, `--scaling sharp\|pixel\|smooth` | FADE and SCALE. |
| `--lighting on\|off\|lamps\|S` | LIGHTING; `lamps`: only the lamps' light, on grey. |
| `--shadows soft\|original`, `--self-shadow on\|off` | The sun's shadows of what moves; the cars in their own shadows. |
| `--reflections off\|low\|high`, `--specular on\|off` | The cars' reflections; the sun's highlights that come with them. |
| `--fresnel HEAD_ON[,GLANCING]\|off` | How much the paint reflects head on and at a glancing angle (0.4,0.7). |
| `--glass off` | No reflections in the scenery's windows, nor in the glass one looks through (MAP5's box by the start and its bridges' windows; it still darkens what is behind it). |
| `--rain on\|off\|S` | Rain on any track, up to 2. |
| `--bloom on\|off\|S`, `--brake-glow on\|off\|S`, `--headlight-flares on\|off\|S` | The glow about signs and lamps, brake lights (default 0.5), and the headlights' flares. |
| `--sun on\|off\|S`, `--road-sheen on\|off\|S`, `--motion-blur on\|off\|S` | The sun in the sky with its flare, its sheen on the road, and the road's motion blur. |
| `--ssao on\|off\|show`, `--ssao-settings ...` | See [SSAO](#ambient-occlusion-ssao). |
| `--headlights on\|off`, `--headlight-reach N` | Headlights as lights or as the original's beams; how far they reach (18000 track units). |
| `--headlight-shadows off\|own\|2\|4\|all`, `--headlight-shadow-quality low\|medium\|high` | HEADLIGHT SHADOWS and HEADLIGHT QUALITY. |
| `--flood-car-shadows off\|N` | The cars' shadows from at most N rows of floodlights each (3). |
| `--live-screen off` | The trackside screens show their animation, not the race. |
| `--car-smoothing DEGREES\|off`, `--car-depth on\|off` | The cars' shading smoothed across edges up to that angle (60); the cars drawn by depth. |
| `--track-edits off` | The tracks as the game has them, without the reworked geometry. |
| `--bake-all`, `--bake-dir DIR` | Work out every track's lamp light and quit; keep it in DIR. |

### Picture tweaks (each restores an original behaviour or tunes ours)

| Switch | Meaning |
|---|---|
| `--mipmaps on\|off` | Mipmapped textures (default on). |
| `--mip-sharpness X` | 1 sharper ... 2 softer (default 1.4). |
| `--lod` | The original's simpler models in the distance (default: full detail). |
| `--weld-joints off` | Road pieces exactly where the track file puts them. |
| `--seal-edges all` | Road pieces extend past every face edge (older method). |
| `--texture-edges wrap` | Texture coordinates wrap at polygon edges (older method). |
| `--ground-obstacles off` | Obstacles half below the road, as the original. |
| `--sky-tilt off` | The sky stays level when the camera rolls. |
| `--smooth-turn off` | Angles in whole 2048ths of a turn, as the original. |
| `--folded-faces off` | Non-flat faces judged by one normal, as the original (shows its holes). |
| `--face-lists off` | Draw every front-facing face, not only those in the draw order. |
| `--fill sse2\|avx2` | Force a build of the pixel filler (same picture). |
| `--upload index\|rgba` | How the picture is passed to the graphics card. |

### Developer and testing

| Switch | Meaning |
|---|---|
| `--headless` | No window, software renderer, no audio device; deterministic (each frame is two ticks of the 100 Hz clock). |
| `--hidden` | Like `--headless` but on the real graphics driver, with a window that is never shown. |
| `--frames N` | Quit after N game frames. |
| `--screenshot FILE` | Save the final picture (`.png`/`.bmp`). |
| `--dump-fb FILE` | Save the final internal framebuffer. |
| `--capture-every N`, `--capture-from N`, `--capture-dir DIR` | Save the framebuffer every N frames. |
| `--record-audio FILE` | Write the sound of the run to a 44.1 kHz `.wav` (works headless). |
| `--scene NAME` | Start in `menu`, `title`, `track`, `drive` or `testpattern` instead of the intro demo. |
| `--menu-keys LIST` | Scripted menu keys, e.g. `40:down,60:enter`. |
| `--track MAPn`, `--reversed` | Track for `track`/`drive` scenes and replays (MAP1-MAP6). |
| `--car-index N`, `--view N`, `--start X,Z`, `--game-mode N`, `--race-options N` | Race setup for `--scene drive`. |
| `--hold KEYS` | Controls held every frame in `--scene drive` (e.g. `accel,left`). |
| `--record FILE` | Save the `--scene drive` race as a `.RPL`. |
| `--positions FILE` | Write every car's position every frame. |
| `--camera X,Y,Z,YAW,PITCH[,ROLL]`, `--car NAME[,...]`, `--flat` | Camera, cars and untextured mode for `--scene track`. |
| `--perf` | Print render timings every 5 seconds. |
| `--profile PREFIX` | Write the whole profile to `PREFIX.txt`, `.csv` and `.json` at the end. |
| `--realtime` | A headless run paced by the clock, as a window is. |
| `--tween-test`, `--audio-log` | Test the in-between pictures; log every sound. |

## Untested and known limitations

- **Controllers other than Xbox-style pads are untested.** Only Xbox-layout gamepads have
  been tried. PlayStation, Switch Pro and other pads that SDL3 recognises should work with the
  same layout (A = bottom face button, B = right, X = left, Y = top), and wheels, pedals and
  flight sticks should work through rebinding, but none of these has been tested. Rumble has
  only been tried on an Xbox pad. Reports are welcome.
- **Windows 7, 8 and 8.1** should work but are untested.
- **Multiplayer** (IPX network and serial link) is not supported; NETWORK GAME shows a notice.
- **Only Windows** builds are provided. The code uses SDL3 throughout, but other platforms have
  not been built or tested.
- **Tracks 5 and 6 are not reworked yet**: the release has no edited textures for them, so with LIGHTING
  REALTIME the shadows painted into their originals show as well as the real ones. Track 6 has no
  repaired geometry either (`--depth original` draws it in the original's order).
- **Gloss maps** do nothing on moving objects other than cars.
- **The first race on a track** with LIGHTING REALTIME works out its lamps' light, which takes a
  while (Esc skips it); it is kept for the next time.
- Some odd-looking things on tracks (seams, small gaps in the scenery) are in the original
  track data. Many are repaired for the hardware renderer, not all.
- The game files have only been tested with the DOS CD version; the GOG/Steam layout (with
  `SCREAM.DAT`/`SCREAM.gog` for the music) is supported from their known file names.

## Troubleshooting

- **"Game files not found"**: the folder given (or `SCREAMER` next to `screamer.exe`) must
  contain `GFX` and `DATA` directly, not in a subfolder.
- **No music**: the CD music needs the CD image next to the game files, or the ripped tracks
  in a `MUSIC` folder there, named by CD track number (`02` to `08`). The log (see below) says
  how many ripped tracks were found. Switch OPTIONS > SOUND to MIDI MUSIC to use the built-in
  MIDI music instead.
- **Slow**: press F11 to see which graphics card is used and what takes the time. If a laptop with two
  graphics chips shows the integrated one (Intel, for example), add `screamer.exe` in Windows' Settings >
  System > Display > Graphics, choose High performance there and start the game again. With RENDER HARDWARE lower AA, RES, REFLECTIONS or
  HEADLIGHT SHADOWS. With RENDER SOFTWARE lower RES or DISTANCE, or turn widescreen off.
- **A track waits on LIGHTING TRACK**: only the first time. Esc starts the race at once.
- **It looks like the original**: the new graphics need OPTIONS > VIDEO > RENDER HARDWARE, with TEXTURES
  CUSTOM and LIGHTING REALTIME under ADVANCED, and the `textures` folder beside `screamer.exe`.
- **Black screen or display trouble**: try `--windowed`, then `--renderer3d software --video-api sdl`,
  which does without OpenGL (add `--renderer vulkan` or `--renderer direct3d12` for another driver).
- **Start over**: delete `%APPDATA%\ScreamerHD\CHOICE.DAT` (settings) and/or
  `CONTROLS.INI` (bindings).
- **Log output**: start `screamer.exe` from a command prompt; it prints its log there.

## Building from source

Requires Windows, Visual Studio 2022 (or its Build Tools) with the C++ workload. CMake, Ninja,
SDL3 and Nuked-OPL3 are fetched or found automatically.

```powershell
.\tools\build.ps1                    # debug build
.\tools\build.ps1 -Preset release    # optimised build
.\tools\test.ps1                     # build and run the tests (headless)
.\tools\run.ps1                      # play
.\tools\package.ps1                  # the release zip (artifacts\release)
```

For development, put your game files in `SCREAMER\` at the repository root (it is ignored by
git) or set `SCREAMER_DATA`. Tests that need the game data skip themselves without it.

See [docs/HARNESS.md](docs/HARNESS.md) for the test harness (headless runs, golden images,
physics comparisons against the original in DOSBox) and
[docs/REVERSING.md](docs/REVERSING.md) for how the original program was reverse engineered.

```
src/core/        the game: simulation, renderer, sound, menus (no window code)
src/main.cpp     SDL3 frontend: window, display, audio device, main loop
src/input.cpp    keyboard, gamepads, joysticks, bindings
src/tools/       image and physics-trace comparison tools
tests/           unit, render, smoke and physics tests
tools/           build, test, run and packaging scripts; DOSBox and Ghidra harness
reference/       symbol map and hashes of the original (never the original files)
docs/            documentation
```

## FAQ

**Q: Do I still need the original game?**

A: Yes, absolutely. The tracks, cars, sound, music and nearly all of the graphics are read from your own
copy. The textures in the download are only the ones edited for the new graphics.

**Q: How do I get the original look back?**

A: OPTIONS > VIDEO > RENDER SOFTWARE. Turn WIDESCREEN off and pick RES 320x200 or 640x400 to go all the way.

**Q: Why are there still visible seams and gaps?**

A: Graffiti didn't always line things up precisely, and they often cut out
polygons entirely when they thought they were insignificant to the final presentation. These 
cracks are also present in the original game, but at the 320x200 and 640x400 resolutions 
available they were essentially invisible. I've closed the gaps in the roads and made sure the 
lines on the roads are contiguous as much as possible, and for the hardware renderer I've repaired 
a lot of the geometry of tracks 1 to 5 by hand, but not everything.

**Q: Why do the car wheels have no upper portions?**

A: Likely because Graffiti were trying to keep the fill rate as low as possible to keep 
performance up on 1995 hardware. They were pretty ruthless with their trimming. It also 
prevented the upper parts of the wheels from clipping through the car body when the car 
leans. Just another shortcut, basically.

**Q: Why when using extended draw distances are buildings and other track objects seemingly 
appearing incomplete?**

A: Again, fill rate. At the native (very short) draw distance those would never be drawn so the 
player wouldn't see them, and the low resolutions helped disguise any visual anomalies. I 
recommend using 1.5x to 2x view distance to minimise the undesirable effects while maintaining a 
reasonable range of vision, but you can go nuts if you want.

**Q: Why are there lots of holes in the geometry off the track?**

A: I'm sure you get it by now but: fill rate. A pixel not drawn is time saved. This is just 
how the game was built. The worst of it is fixed for the hardware renderer on tracks 1 to 5.

**Q: Why can I sometimes see objects through the track/scenery?**

A: The original game has no depth buffer. It divides the world into cells, determines which faces should 
draw from 16 lookup tables per cell which are selected based on which direction the camera
is facing. The scene is then rendered from back to front (painter's algorithm). This system falls down
in a few scenarios so they implemented some clever solutions (hacks) to improve the look while
maintaining framerate. The solutions they came up with are not perfect, but in 320x200 and 640x400
it didn't really matter. It matters more now, so the hardware renderer uses depth alone on reworked 
tracks. You will still see it with the software renderer, which draws the original's way.

**Q: Did you do all of these texture and geometry edits manually?**

A: Yes, and it is by far the most time-consuming part of the whole ordeal. The glossmaps, the bloom, the
lights, etc. are all created manually, as are the vast majority of the geometry edits to cover up the
most obvious blemishes in the presentation. I am not an artist nor a 3D modeller, so it takes me
literally days to do a single map. I have no desire to rebuild the entire maps, so I just patch them
up as I go along. If you can do better, please feel free!

**Q: Can I build an entire new course in the in-game editor?**

A: No. It's just for making corrective edits, plugging literal gaps in the geometry, fixing some bugs
and making the world look a bit more solid. A true track editor is out of the scope of this project, but
I'm sure Claude could knock one up in an hour or two.

**Q: Why did version 1 have only a software renderer?**

A: I was intrigued by how far performance could be pushed with a software rendering solution.
The answer is: pretty far on modern hardware! I also wanted to focus on it being stable and 
feature-complete before moving onto changing its visuals significantly. The
hardware renderer came with version 1.2.

**Q: Was the original software renderer that bad?**

A: Absolutely not. It was a highly optimised piece of x86 assembly, about as good as you could
write for machines at the time. Graffiti did a great job with it, but time has moved on.

## Disclaimer

Screamer HD is an **unofficial fan project**. It is not affiliated with, authorised or
endorsed by Graffiti, Virgin Interactive, their successors, HMI (Human Machine Interfaces) or
any other rights holder.

- **Screamer**, its name, program and data (graphics, tracks, cars, sound, music, text) are
  the property of their owners: Graffiti / Virgin Interactive and their successors. The MIDI
  music driver reproduced here is the work of HMI and remains theirs.
- **The game is not included** in this repository or in the release downloads, and its original data is
  absolutely required: you need your own legally obtained copy of Screamer to play. The release's
  `textures` folder holds only the textures edited for the port's enhanced graphics (in some places
  another of the game's own textures stands in for one with painted shadows) and our own 3D models. The
  originals they are made from remain their owners'.
- Parts of this program are a reconstruction of the original program's behaviour, made for
  preservation and so that owners of the game can play it on modern systems.
- **No licence is granted.** All rights are reserved; this code is not offered under an open
  source licence. The third-party components below keep their own licences.
- The software is provided **as is**, without warranty of any kind. Use it at your own risk.

If you are a rights holder and have concerns, please contact the repository owner.

## Credits and third-party licences

- **Screamer** (1995) was developed by Graffiti and published by Virgin Interactive.
- [SDL3](https://github.com/libsdl-org/SDL), zlib licence: window, graphics, audio and input.
  Licence in `LICENSES\SDL3.txt`.
- [Nuked-OPL3-fast](https://github.com/tgies/Nuked-OPL3-fast) by Nuke.YKT and contributors,
  GNU LGPL 2.1: the OPL3 emulation, shipped as its own `opl3.dll`, which you may replace with
  your own build. Its licence and the exact source used are in `LICENSES\` and
  `third_party\Nuked-OPL3-fast\` in the release.
- [dr_libs](https://github.com/mackron/dr_libs) (dr_mp3, dr_flac, dr_wav) by David Reid, public
  domain or MIT-0: MP3, FLAC and WAV decoding for the `MUSIC` folder. Licence in
  `LICENSES\dr_libs.txt`.
- [stb_vorbis](https://github.com/nothings/stb) by Sean Barrett, public domain or MIT: Ogg
  Vorbis decoding for the `MUSIC` folder. Licence in `LICENSES\stb_vorbis.txt`.
- ["Lamppost [FREE]"](https://skfb.ly/ootys) by harimada is licensed under
  [Creative Commons Attribution](http://creativecommons.org/licenses/by/4.0/). It is the lamp post on
  track 3, resized and converted for the game.
