#include "core/menu.h"

#include "core/archive.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace scr {

namespace {

constexpr float kPi = 3.141592741f;
constexpr float kToUnits = 1024.0f / 3.141592741f;
constexpr float kRingStep = 0.241660982f;  // 2 pi / 26
constexpr int kCameraZ = 0x1004;            // the text pages' camera distance

std::vector<std::string> text_lines(const Archive& a, const std::string& name) {
    std::vector<std::string> out;
    auto d = a.read(name);
    if (!d) return out;
    std::string cur;
    auto flush = [&] {
        if (!cur.empty() && cur.back() == '\r') cur.pop_back();
        if (!cur.empty() && cur[0] != '*') out.push_back(cur);
        cur.clear();
    };
    for (uint8_t c : *d) {
        if (c == '\n') flush();
        else cur.push_back(char(c));
    }
    flush();
    return out;
}

// Ours: text indices from kOwnText are kOwnTexts, not MENU.TXT; the actions open the SOUND
// page and change a volume (Enter or right: up, wrapping to 0; left: down).
// kActionVideo opens the VIDEO page; kActionChoice lines show their label and a value that
// Enter / right steps up and left down (both wrap round).
constexpr int kOwnText = 1000, kActionSound = 2000, kActionVolume = 2001, kActionVideo = 2002, kActionChoice = 2003,
              kActionAdvanced = 2004, kActionControls = 2005, kActionKeyboard = 2006, kActionController = 2007,
              kActionBind = 2008, kActionDefaults = 2009;
constexpr int kSoundPage = 7;
constexpr size_t kVolumeLines[] = {0, 1, 2, 4};  // the SOUND page's announcer, engine, effects, music
constexpr size_t kRainVolumeLine = 3, kMusicSourceLine = 5;  // the SOUND page's CD MUSIC / MIDI MUSIC

// kOwnTexts (MENU.TXT has none for our pages)
enum : int {
    kTxSound = 0, kTxAnnouncer, kTxEngine, kTxEffects, kTxMusic, kTxCdMusic, kTxMidiMusic, kTxVideo,
    kTxFullscreen, kTxFullscreenOn, kTxWidescreen, kTxWidescreenOn, kTxResolution, kTxDistance, kTxVsync,
    kTxVsyncOn, kTxFpsLimit, kTxFarModels, kTxFarModelsSimple, kTxMipmaps, kTxMipmapsOn, kTxAdvanced,
    kTxControls, kTxKeyboard, kTxController, kTxRumble, kTxRumbleOn, kTxPad, kTxDefaults, kTxApi, kTxApiOpenGl, kTxRenderer, kTxRendererHw,
    kTxFilter, kTxFilter1, kTxFilter2, kTxAniso, kTxAniso1, kTxAniso2, kTxAniso3, kTxAniso4, kTxAa, kTxAa1, kTxAa2, kTxAa3,
    kTxFade, kTxFadeFog, kTxScale, kTxScale1, kTxScale2, kTxTextures, kTxTexturesOwn, kTxRefl, kTxRefl1, kTxRefl2, kTxSpec, kTxSpecOn, kTxDepth, kTxDepthPure, kTxShadows, kTxShadowsSoft,
    kTxLighting, kTxLightingOn, kTxLightingLamps, kTxBloom, kTxBloomOn,
    kTxHeadShadows, kTxHeadShadowsOwn, kTxHeadShadows2, kTxHeadShadows4, kTxHeadShadowsAll,
    kTxHeadQuality, kTxHeadQuality1, kTxHeadQuality2, kTxCollisions, kTxCollisionsWeighty, kTxRain, kTxRainOn, kTxRainVolume,
};
const char* const kOwnTexts[] = {"SOUND", "ANNOUNCER", "ENGINE", "EFFECTS", "MUSIC", "CD MUSIC", "MIDI MUSIC", "VIDEO",
                                 "FULLSCREEN OFF", "FULLSCREEN ON", "WIDESCREEN OFF", "WIDESCREEN ON", "RES",
                                 "DISTANCE", "VSYNC OFF", "VSYNC ON", "FPS LIMIT", "FAR MODELS FULL",
                                 "FAR MODELS LOW", "MIPMAPS OFF", "MIPMAPS ON", "ADVANCED",
                                 "CONTROLS", "KEYBOARD", "CONTROLLER", "RUMBLE OFF", "RUMBLE ON", "PAD", "DEFAULTS",
                                 "API DIRECT3D", "API OPENGL", "RENDER SOFTWARE", "RENDER HARDWARE",
                                 "FILTER NEAREST", "FILTER BILINEAR", "FILTER TRILINEAR", "ANISO OFF", "ANISO 2X",
                                 "ANISO 4X", "ANISO 8X", "ANISO 16X", "AA OFF", "AA 2X", "AA 4X", "AA 8X",
                                 "FADE DITHER", "FADE FOG", "SCALE SHARP", "SCALE PIXEL", "SCALE SMOOTH",
                                 "TEXTURES ORIGINAL", "TEXTURES CUSTOM", "REFLECTIONS OFF", "REFLECTIONS LOW",
                                 "REFLECTIONS HIGH", "HIGHLIGHTS OFF", "HIGHLIGHTS ON", "DEPTH ORIGINAL", "DEPTH PURE",
                                 "SHADOWS ORIGINAL", "SHADOWS SOFT", "LIGHTING ORIGINAL", "LIGHTING REALTIME", "LIGHTING LAMPS ONLY",
                                 "BLOOM OFF", "BLOOM ON",
                                 "HEADLIGHT SHADOWS OFF", "HEADLIGHT SHADOWS OWN CAR", "HEADLIGHT SHADOWS NEAR 2",
                                 "HEADLIGHT SHADOWS NEAR 4", "HEADLIGHT SHADOWS ALL", "HEADLIGHT QUALITY LOW",
                                 "HEADLIGHT QUALITY MEDIUM", "HEADLIGHT QUALITY HIGH", "COLLISIONS ORIGINAL", "COLLISIONS WEIGHTY",
                                 "RAIN OFF", "RAIN ON", "RAIN"};

// The VIDEO page's steps: view distance (times the original's far clip; 0: no limit) and the
// frame limit (0: none).
constexpr float kViewSteps[] = {1.0f, 1.5f, 2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 0.0f};
constexpr int kFpsSteps[] = {0, 30, 60, 75, 120, 144, 165, 240};

// The page tables at 0x102de4 (text index, action, value, max).
std::vector<std::vector<Menu::Entry>> default_pages() {
    return {
        {{0, 0, 0, 0}, {1, 1, 0, 0}, {2, 2, 0, 0}, {3, 3, 0, 0}, {4, 4, 0, 0}},
        // (ours: the original's DETAIL line went to VIDEO, and its SPEECH ON/OFF and MUSIC ON/OFF
        // lines (texts 17, 19) gave way to SOUND, the volume page, where a volume of 0 does the same)
        {{8, 1234, 1, 2}, {13, 1234, 0, 3}, {kOwnText + kTxVideo, kActionVideo, 0, 0}, {kOwnText, kActionSound, 0, 0},
         {kOwnText + kTxControls, kActionControls, 0, 0},
         {kOwnText + kTxCollisions, 1234, 0, 1},  // (Menu::kCollisionsLine) the original's impacts, or with mass
         {21, 21, 0, 0}},
        {{3, 3, 0, 0}, {23, 23, 0, 0}},
        {{24, 24, 0, 0}, {25, 25, 0, 0}},
        {{28, 28, 0, 0}, {29, 29, 0, 0}, {30, 30, 0, 0}},
        {{26, 26, 0, 0}, {27, 27, 0, 0}},
        {{31, 31, 0, 0}, {32, 31, 0, 1}, {33, 31, 0, 2}, {34, 31, 0, 3}, {35, 31, 0, 4}, {36, 31, 0, 5}},
        // 7 (ours) SOUND: the volumes (kVolumeLines, kRainVolumeLine)
        {{kOwnText + 1, kActionVolume, kVolumeMax, kVolumeMax}, {kOwnText + 2, kActionVolume, kVolumeMax, kVolumeMax},
         {kOwnText + 3, kActionVolume, kVolumeMax, kVolumeMax}, {kOwnText + kTxRainVolume, kActionVolume, kVolumeMax, kVolumeMax},
         {kOwnText + 4, kActionVolume, kVolumeMax, kVolumeMax},
         {kOwnText + 5, 1234, 0, 1}},  // CD MUSIC / MIDI MUSIC
        // 8 (ours) VIDEO and 9 its ADVANCED page (the lines in the order of Menu::VideoLine)
        {{kOwnText + kTxFullscreen, 1234, 0, 1},
         {kOwnText + kTxWidescreen, 1234, 0, 1},
         {kOwnText + kTxResolution, kActionChoice, 0, 0},
         {kOwnText + kTxDistance, kActionChoice, 2, int(std::size(kViewSteps)) - 1},
         {5, 1234, 2, 2},  // MENU.TXT's LOW / MID / HI DETAIL
         {kOwnText + kTxRenderer, 1234, 0, 1},  // the 3D view in software or on the graphics card
         {kOwnText + kTxAdvanced, kActionAdvanced, 0, 0}},
        {{kOwnText + kTxVsync, 1234, 1, 1},
         {kOwnText + kTxFpsLimit, kActionChoice, 0, int(std::size(kFpsSteps)) - 1},
         {kOwnText + kTxFarModels, 1234, 0, 1},
         {kOwnText + kTxMipmaps, 1234, 1, 1},
         {kOwnText + kTxApi, 1234, 0, 1},  // how the picture reaches the screen: SDL's renderer or OpenGL
         // the hardware renderer's: texture filter, anisotropic filtering, multisampling, the
         // view distance's fade; and how the picture is scaled up to the window
         {kOwnText + kTxFilter, 1234, 0, 2},
         {kOwnText + kTxAniso, 1234, 0, 4},
         {kOwnText + kTxAa, 1234, 0, 3},
         {kOwnText + kTxFade, 1234, 0, 1},
         {kOwnText + kTxScale, 1234, 0, 2},
         {kOwnText + kTxTextures, 1234, 1, 1},  // replacement textures (core/texture_pack.h)
         {kOwnText + kTxRefl, 1234, 2, 2},      // the cars' reflections (video::Quality)
         {kOwnText + kTxSpec, 1234, 1, 1},      // the sun's highlights on them
         {kOwnText + kTxDepth, 1234, 0, 1},     // Renderer::set_pure_depth
         {kOwnText + kTxShadows, 1234, 1, 1},   // soft shadows (video::Quality)
         {kOwnText + kTxLighting, 1234, 0, 2},  // lit by the sun, the sky and lamps, with the track's own shadows (SceneSink::set_lighting)
         {kOwnText + kTxBloom, 1234, 1, 1},     // the glow about the textures' glow maps (SceneSink::set_bloom)
         {kOwnText + kTxHeadShadows, 1234, 1, 4},    // whose headlights cast shadows (SceneSink::set_headlight_shadows)
         {kOwnText + kTxHeadQuality, 1234, 1, 2},    // and how fine
         {kOwnText + kTxRain, 1234, 1, 1}},          // rain on the tracks that have it (SceneSink::set_rain)
        // 10 (ours) CONTROLS, 11 its KEYBOARD and 12 its CONTROLLER pages (one line per action,
        // the text from Menu::bind_text)
        {{kOwnText + kTxKeyboard, kActionKeyboard, 0, 0},
         {kOwnText + kTxController, kActionController, 0, 0},
         {kOwnText + kTxRumble, 1234, 1, 1},
         {kOwnText + kTxPad, kActionChoice, 0, 0},
         {kOwnText + kTxDefaults, kActionDefaults, 0, 0}},
        {{0, kActionBind, 0, 0}, {0, kActionBind, 1, 0}, {0, kActionBind, 2, 0}, {0, kActionBind, 3, 0},
         {0, kActionBind, 4, 0}, {0, kActionBind, 5, 0}, {0, kActionBind, 6, 0}, {0, kActionBind, 7, 0}},
        {{0, kActionBind, 0, 0}, {0, kActionBind, 1, 0}, {0, kActionBind, 2, 0}, {0, kActionBind, 3, 0},
         {0, kActionBind, 4, 0}, {0, kActionBind, 5, 0}, {0, kActionBind, 6, 0}, {0, kActionBind, 7, 0}},
    };
}

// Fly-in variants (0x102218): start x, y, z and the spiral radii.
constexpr int kVariants[8][5] = {
    {200, 200, -4500, 1000, 1000}, {3000, -3000, 1500, 200, 800}, {1000, 1000, -8000, 3000, 3000},
    {3000, 0, 5000, 0, 0},         {2000, 50, 4500, 0, 0},        {0, 0, -10500, 500, 800},
    {-2000, 2000, 3500, 0, 0},     {50, 5000, 4500, 3000, 3000},
};

// MENU.TXT lines used by the pages.
enum Text : int {
    kAutomatic = 37, kMaxSpeed = 39, kGrip = 40, kAcceleration = 41, kCarSelection = 44, kTrackSelection = 45,
    kEnterName = 46, kLoading = 47, kNewTrack = 53,
};

// The lap counts of the LAP NUMBER option (0x1021e0).
constexpr int kLaps[4] = {3, 5, 10, 25};

} // namespace

bool MenuAssets::load(const std::string& menu_dat, const std::string& graf_dat, const std::string& local_dat,
                      bool hires) {
    res = hires ? 'H' : 'L';
    graf_path = graf_dat;
    auto m = Archive::open(menu_dat);
    auto g = Archive::open(graf_dat);
    auto l = Archive::open(local_dat);
    if (!m || !g || !l) return false;
    auto mlb = m->read("MENU.MLB");
    auto col = m->read("MENU.COL");
    if (!mlb || !col || col->size() < 768) return false;
    scene.materials = MaterialLibrary::parse(std::move(*mlb));
    if (!scene.materials) return false;
    scene.palette = palette_from_vga(col->data());
    scene.darken = build_darken_table(col->data(), 0.6f);
    scene.object_textures = object_textures(*m, *scene.materials);  // (AAUTO00 as AUTO00: the race's names)
    auto model = [&](const std::string& n) -> std::optional<Model> {
        auto b = m->read(n);
        return b ? parse_model(b->data(), b->size()) : std::nullopt;
    };
    auto let = model("ALETTER.3DX");
    if (!let) return false;
    letter = std::move(*let);
    for (int i = 0; i < 7; ++i) {
        char n[16];
        std::snprintf(n, sizeof n, "AAUTO%02d.3DX", i);
        if (auto c = model(n)) {
            smooth_normals(*c, car_smoothing(), true);
            cars.push_back(std::move(*c));
        }
    }
    for (int i = 1; i <= 6; ++i)
        if (auto c = model("AMAP" + std::to_string(i) + ".3DX")) {
            maps_mirrored.push_back(mirror_model(*c));
            maps.push_back(std::move(*c));
        }
    const std::string r(1, res);
    if (auto f = g->read("MENU" + r + ".FNT")) {
        if (auto p = HudFonts::parse(*f)) fonts = std::move(*p);
        fonts.sheet = UiSheet::MenuFont;
    }
    if (auto s = g->read("MENU" + r + ".SPR")) {
        if (auto p = HudSprites::parse(*s)) sprites = std::move(*p);
        sprites.sheet = UiSheet::MenuSprites;
    }
    texts = text_lines(*l, "MENU.TXT");
    const auto cardat = text_lines(*l, "CARDAT.TXT");
    for (size_t i = 0; i + 6 <= cardat.size(); i += 6)
        car_info.push_back({cardat[i], std::atoi(cardat[i + 1].c_str()), std::atoi(cardat[i + 2].c_str()),
                            std::atoi(cardat[i + 3].c_str()), std::atoi(cardat[i + 4].c_str())});
    {
        // CHAMP.TXT: blocks of lines separated by '#'
        auto d = l->read("CHAMP.TXT");
        if (d) {
            std::vector<std::string> cur;
            std::string ln;
            auto flush = [&] {
                if (!ln.empty() && ln.back() == '\r') ln.pop_back();
                if (ln == "#") {
                    champ_text.push_back(cur);
                    cur.clear();
                } else if (!ln.empty() && ln[0] != '*') {
                    cur.push_back(ln);
                }
                ln.clear();
            };
            for (uint8_t c : *d) {
                if (c == '\n') flush();
                else ln.push_back(char(c));
            }
            flush();
        }
    }
    const auto trackdat = text_lines(*l, "TRACKDAT.TXT");
    for (size_t i = 0; i + 4 <= trackdat.size(); i += 4) track_names.push_back(trackdat[i]);
    return !texts.empty() && !cars.empty() && !maps.empty();
}

const PcxImage* MenuAssets::backdrop(const std::string& name) {
    const std::string file = name + std::string(1, res) + ".PCX";
    if (auto it = backdrops_.find(file); it != backdrops_.end()) return &it->second;
    auto g = Archive::open(graf_path);
    if (!g) return nullptr;
    auto d = g->read(file);
    if (!d) return nullptr;
    auto img = decode_pcx(*d);
    if (!img) return nullptr;
    img->ui_key = ui_picture_key(name);
    return &backdrops_.emplace(file, std::move(*img)).first->second;
}

namespace {

// The championship script (0x1022b8): kind, league/points, track, text block, next, fail,
// backdrop, race, font.
const Menu::ChampStep kChamp[] = {
    {0, 0, 1, 10, 0, 0, "CHAMP0", 0, 3},   {3, 42, 0, 10, 2, 52, "CHAMP0", 0, 3},
    {0, 0, 2, 17, 0, 0, "CHAMP5", 1, 3},   {3, 42, 0, 10, 4, 52, "CHAMP0", 1, 3},
    {0, 0, 3, 17, 0, 0, "CHAMP5", 2, 3},   {3, 42, 0, 10, 6, 52, "CHAMP0", 2, 3},
    {0, 0, 4, 17, 0, 0, "CHAMP5", 3, 3},   {3, 42, 0, 10, 8, 52, "CHAMP0", 3, 3},
    {0, 0, 5, 17, 0, 0, "CHAMP5", 4, 3},   {3, 42, 0, 10, 10, 52, "CHAMP0", 4, 3},
    {0, 0, 6, 17, 0, 0, "CHAMP5", 5, 3},   {3, 42, 0, 10, 12, 52, "CHAMP0", 5, 3},
    {1, 0, 1, 14, 13, 13, "CHAMP0", 0, 2},
    {0, 1, 1, 11, 0, 0, "CHAMP1", 0, 3},   {3, 46, 1, 11, 15, 52, "CHAMP1", 0, 3},
    {0, 1, 2, 17, 0, 0, "CHAMP5", 1, 3},   {3, 46, 1, 10, 17, 52, "CHAMP1", 1, 3},
    {0, 1, 3, 17, 0, 0, "CHAMP5", 2, 3},   {3, 46, 1, 10, 19, 52, "CHAMP1", 2, 3},
    {0, 1, 4, 17, 0, 0, "CHAMP5", 3, 3},   {3, 46, 1, 10, 21, 52, "CHAMP1", 3, 3},
    {0, 1, 5, 17, 0, 0, "CHAMP5", 4, 3},   {3, 46, 1, 10, 23, 52, "CHAMP1", 4, 3},
    {0, 1, 6, 17, 0, 0, "CHAMP5", 5, 3},   {3, 46, 1, 10, 25, 52, "CHAMP1", 5, 3},
    {1, 0, 2, 15, 26, 26, "CHAMP1", 0, 2},
    {0, 2, 1, 12, 0, 0, "CHAMP2", 0, 3},   {3, 50, 2, 12, 28, 52, "CHAMP2", 0, 3},
    {0, 2, 2, 17, 0, 0, "CHAMP5", 1, 3},   {3, 50, 2, 10, 30, 52, "CHAMP2", 1, 3},
    {0, 2, 3, 17, 0, 0, "CHAMP5", 2, 3},   {3, 50, 2, 10, 32, 52, "CHAMP2", 2, 3},
    {0, 2, 4, 17, 0, 0, "CHAMP5", 3, 3},   {3, 50, 2, 10, 34, 52, "CHAMP2", 3, 3},
    {0, 2, 5, 17, 0, 0, "CHAMP5", 4, 3},   {3, 50, 2, 10, 36, 52, "CHAMP2", 4, 3},
    {0, 2, 6, 17, 0, 0, "CHAMP5", 5, 3},   {3, 50, 2, 10, 38, 52, "CHAMP2", 5, 3},
    {1, 0, 3, 16, 39, 39, "CHAMP7", 0, 2},
    {0, 3, 1, 13, 0, 0, "CHAMP3", 0, 3},   {3, 54, 3, 13, 41, 52, "CHAMP3", 0, 3},
    {0, 3, 2, 17, 0, 0, "CHAMP5", 1, 3},   {3, 54, 3, 10, 43, 52, "CHAMP3", 1, 3},
    {0, 3, 3, 17, 0, 0, "CHAMP5", 2, 3},   {3, 54, 3, 10, 45, 52, "CHAMP3", 2, 3},
    {0, 3, 4, 17, 0, 0, "CHAMP5", 3, 3},   {3, 54, 3, 10, 47, 52, "CHAMP3", 3, 3},
    {0, 3, 5, 17, 0, 0, "CHAMP5", 4, 3},   {3, 54, 3, 10, 49, 52, "CHAMP3", 4, 3},
    {0, 3, 6, 17, 0, 0, "CHAMP5", 5, 3},   {3, 54, 3, 10, 51, 52, "CHAMP3", 5, 3},
    {2, 0, 0, 18, 0, 0, "CHAMP6", 0, 2},   {2, 0, 0, 19, 0, 0, "CHAMP4", 0, 2},
};
constexpr int kChampSteps = int(sizeof(kChamp) / sizeof(kChamp[0]));
// Points by finishing position (0x1021ec).
constexpr int kChampPoints[5] = {24, 9, 7, 5, 0};
// CHAMP.TXT blocks
enum : int { kChampPos = 0, kChampTrack = 1, kChampTime = 2, kChampScore = 3, kChampQualify = 4, kChampTotal = 5,
             kChampLeague = 6 };

} // namespace

namespace {
constexpr size_t kLapRecords = 0x6c, kTotalRecords = 0x24c, kRecordStride = 0x50;
constexpr char kExtMagic[4] = {'S', 'C', 'R', 'X'};  // our settings after the original's 0x460 bytes
constexpr size_t kExtValues = 22 + kPaintValues + 12;  // the four volumes, music_midi, the VIDEO page (17), the paint, reflections, highlights, depth, shadows, lighting, bloom, mirror, the headlights' shadows and their quality, collisions, rain and its volume
// (the paint of tint groups 1-3 (kPaintOld) first, after it the five settings that came next, then
// the wheels' (group 4), so the files from before the wheels still read the same)
constexpr size_t kPaintOld = size_t(kTintCars * kTintSchemes * 3);
constexpr size_t kBloomSlot = 22 + kPaintValues + 5;   // (ours) BLOOM: after the wheels' paint
// the chosen track mirrored. (Two builds both wrote their own in the slot above, bloom 1 on, 2
// off, or mirror 0, 1: read as bloom either is harmless, as the mirror a bloom that is on would mirror the track)
constexpr size_t kMirrorSlot = 22 + kPaintValues + 6;
constexpr size_t kHeadShadowSlot = 22 + kPaintValues + 7;  // (each 1 more than its value; 0: not set)
constexpr size_t kRainSlot = 22 + kPaintValues + 10;  // RAIN: 1 on, 2 off (0: a file from before it)
constexpr size_t kRainVolumeSlot = 22 + kPaintValues + 11;  // (1 more than its value; 0: a file from before it)
constexpr size_t kCollisionsSlot = 22 + kPaintValues + 9;  // OPTIONS > COLLISIONS: 1 original, 2 weighty (0: a file from before it)
size_t paint_slot(size_t p) {
    const size_t cs = p / size_t(kTintGroups), g = p % size_t(kTintGroups);
    return g < 3 ? 22 + cs * 3 + g : 22 + kPaintOld + 5 + cs;
}
}

std::vector<std::pair<int, int>> video_resolutions(bool widescreen) {
    static constexpr std::pair<int, int> k43[] = {{320, 200},   {640, 400},   {640, 480},   {800, 600},  {1024, 768},
                                                  {1280, 960},  {1440, 1080}, {1600, 1200}, {1920, 1440}, {2048, 1536},
                                                  {2880, 2160}, {4096, 3072}, {5760, 4320}};
    static constexpr std::pair<int, int> kWide[] = {
        {1280, 720},  {1280, 800},  {1366, 768},  {1600, 900},  {1680, 1050}, {1920, 1080}, {1920, 1200},
        {2560, 1080}, {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 1080}, {3840, 1600}, {3840, 2160},
        {3840, 2400}, {5120, 1440}, {5120, 2160}, {5120, 2880}, {7680, 4320}};
    std::vector<std::pair<int, int>> r(std::begin(k43), std::end(k43));
    if (widescreen) r.insert(r.end(), std::begin(kWide), std::end(kWide));
    // by size (pixels, then width)
    std::stable_sort(r.begin(), r.end(), [](const auto& a, const auto& b) {
        const long long pa = 1LL * a.first * a.second, pb = 1LL * b.first * b.second;
        return pa != pb ? pa < pb : a.first < b.first;
    });
    r.insert(r.begin(), {0, 0});
    return r;
}

ChoiceFile::ChoiceFile() {
    // read_choice_dat without a file
    set(0x42c, 0);       // cars unlocked
    set(0x434, 0);
    set(0x444, 0x6000);  // volumes
    set(0x448, 0x6000);
    set(0x44c, 0x6000);
    set(0x450, 1);       // radar
    set(0x438, 1);       // speech
    set(0x43c, 1);       // music
    set(0x430, 2);       // view
    set(0x45c, 2);       // difficulty max
    set(0x458, 0);
    set(0x454, 0);
    set(0x000, 0);
    set(0x004, 0);
    set(0x018, 0);
    set(0x01c, 0);
    set(0x020, 0);
    for (size_t i = 0; i < 6; ++i) set(0x3c + i * 4, -1);
    setstr(0x008, "AAA");
    for (size_t t = 0; t < 6; ++t)
        for (size_t i = 0; i < 5; ++i) {
            setf(kLapRecords + t * kRecordStride + i * 4, 180.0f);
            setstr(kLapRecords + t * kRecordStride + 0x14 + i * 4, "AAA");
            set(kLapRecords + t * kRecordStride + 0x28 + i * 4, 0);
            setf(kTotalRecords + t * kRecordStride + i * 4, 900.0f);
            setstr(kTotalRecords + t * kRecordStride + 0x14 + i * 4, "AAA");
            set(kTotalRecords + t * kRecordStride + 0x28 + i * 4, 0);
        }
    // the options the menu starts with (detail HI, difficulty NORMAL, 3 laps)
    set(0x00c, 2);
    set(0x010, 1);
    set(0x014, 0);
}

bool ChoiceFile::load(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::array<uint8_t, 0x460> buf{};
    const size_t n = std::fread(buf.data(), 1, buf.size(), f);
    if (n != buf.size()) {
        std::fclose(f);
        return false;
    }
    raw = buf;
    // our settings after the original's bytes
    volume.fill(kVolumeMax);
    rain_volume = kVolumeMax;
    music_midi = 0;
    mirror = 0;
    weighty = 0;
    video = {};
    char magic[4]{};
    int32_t count = 0;
    if (std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, kExtMagic, 4) == 0 &&
        std::fread(&count, 4, 1, f) == 1 && count > 0) {
        for (size_t i = 0; i < size_t(count) && i < kExtValues; ++i) {
            int32_t v = 0;
            if (std::fread(&v, 4, 1, f) != 1) break;
            switch (i) {
            case 0: case 1: case 2: case 3: volume[i] = std::clamp(v, 0, kVolumeMax); break;
            case 4: music_midi = v ? 1 : 0; break;
            case 5: video.fullscreen = v != 0; break;
            case 6: video.widescreen = v != 0; break;
            case 7: video.width = std::clamp(v, 0, 16384); break;
            case 8: video.height = std::clamp(v, 0, 16384); break;
            case 9: video.view_distance = float(std::clamp(v, 0, 1000)) / 10.0f; break;
            case 10: video.vsync = v != 0; break;
            case 11: video.frame_limit = std::clamp(v, 0, 1000); break;
            case 12: video.lod = v != 0; break;
            case 13: video.mipmaps = v != 0; break;
            case 14: video.opengl = v != 0; break;
            case 15: video.hardware = v != 0; break;
            case 16: video.filter = std::clamp(v, 0, 2); break;
            case 17: video.aniso = std::clamp(v, 0, 4); break;
            case 18: video.msaa = std::clamp(v, 0, 3); break;
            case 19: video.fog = v != 0; break;
            case 20: video.scaling = std::clamp(v, 0, 2); break;
            case 21: video.textures = v != 0; break;
            default:
                for (size_t p = 0; p < kPaintValues; ++p)
                    if (paint_slot(p) == i) paint[p] = std::clamp(v, 0, 255);
                if (i == 22 + kPaintOld) video.reflections = std::clamp(v, 0, 2);
                if (i == 23 + kPaintOld) video.specular = v != 0;
                if (i == 24 + kPaintOld) video.pure_depth = v != 0;
                if (i == 25 + kPaintOld) video.shadows = v != 2;  // (2 off; 0 and 1 are from before they were on to begin with)
                if (i == 26 + kPaintOld) video.lighting = std::clamp(v, 0, 2);
                if (i == kMirrorSlot) mirror = v ? 1 : 0;
                if (i == kCollisionsSlot) weighty = v == 2 ? 1 : 0;
                if (i == kRainSlot) video.rain = v != 2;
                if (i == kRainVolumeSlot && v > 0) rain_volume = std::min(v - 1, kVolumeMax);
                if (i == kBloomSlot) video.bloom = v != 2;  // (2 off; 0: a file from before it)
                if (i == kHeadShadowSlot && v > 0) video.headlight_shadows = std::min(v - 1, 4);
                if (i == kHeadShadowSlot + 1 && v > 0) video.headlight_quality = std::min(v - 1, 2);
                break;
            }
        }
    }
    if (video.width == 0 || video.height == 0) video.width = video.height = 0;
    std::fclose(f);
    return true;
}

bool ChoiceFile::save(const std::string& path) const {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(raw.data(), 1, raw.size(), f) == raw.size();
    std::array<int32_t, kExtValues> ext{};
    std::copy(volume.begin(), volume.end(), ext.begin());
    ext[4] = music_midi;
    ext[5] = video.fullscreen;
    ext[6] = video.widescreen;
    ext[7] = video.width;
    ext[8] = video.height;
    ext[9] = int32_t(std::lround(video.view_distance * 10.0f));
    ext[10] = video.vsync;
    ext[11] = video.frame_limit;
    ext[12] = video.lod;
    ext[13] = video.mipmaps;
    ext[14] = video.opengl;
    ext[15] = video.hardware;
    ext[16] = video.filter;
    ext[17] = video.aniso;
    ext[18] = video.msaa;
    ext[19] = video.fog;
    ext[20] = video.scaling;
    ext[21] = video.textures;
    for (size_t p = 0; p < kPaintValues; ++p) ext[paint_slot(p)] = paint[p];
    ext[22 + kPaintOld] = video.reflections;
    ext[23 + kPaintOld] = video.specular;
    ext[24 + kPaintOld] = video.pure_depth;
    ext[25 + kPaintOld] = video.shadows ? 1 : 2;
    ext[26 + kPaintOld] = video.lighting;
    ext[kMirrorSlot] = mirror;
    ext[kCollisionsSlot] = weighty ? 2 : 1;
    ext[kBloomSlot] = video.bloom ? 1 : 2;
    ext[kRainSlot] = video.rain ? 1 : 2;
    ext[kRainVolumeSlot] = rain_volume + 1;
    ext[kHeadShadowSlot] = video.headlight_shadows + 1;
    ext[kHeadShadowSlot + 1] = video.headlight_quality + 1;
    const int32_t count = int32_t(ext.size());
    ok = ok && std::fwrite(kExtMagic, 1, 4, f) == 4 && std::fwrite(&count, 4, 1, f) == 1 &&
         std::fwrite(ext.data(), 4, ext.size(), f) == ext.size();
    std::fclose(f);
    return ok;
}

int32_t ChoiceFile::get(size_t o) const {
    int32_t v = 0;
    if (o + 4 <= raw.size()) std::memcpy(&v, raw.data() + o, 4);
    return v;
}
void ChoiceFile::set(size_t o, int32_t v) {
    if (o + 4 <= raw.size()) std::memcpy(raw.data() + o, &v, 4);
}
float ChoiceFile::getf(size_t o) const {
    float v = 0;
    if (o + 4 <= raw.size()) std::memcpy(&v, raw.data() + o, 4);
    return v;
}
void ChoiceFile::setf(size_t o, float v) {
    if (o + 4 <= raw.size()) std::memcpy(raw.data() + o, &v, 4);
}
std::string ChoiceFile::str(size_t o) const {
    std::string r;
    for (size_t i = 0; i < 4 && o + i < raw.size() && raw[o + i]; ++i) r.push_back(char(raw[o + i]));
    return r;
}
void ChoiceFile::setstr(size_t o, const std::string& v) {
    for (size_t i = 0; i < 4 && o + i < raw.size(); ++i) raw[o + i] = i < v.size() && i < 3 ? uint8_t(v[i]) : 0;
}

void Menu::load_choice(const ChoiceFile& c) {
    choice_ = c;
    car = std::max(0, c.get(0x000));
    // (ours) CHOICE.DAT's track stays the original's 0..11; a mirrored one is 12 on in ours
    track = std::clamp(c.get(0x004), 0, kTracks - 1) + (c.mirror ? kTracks : 0);
    name = c.str(0x008);
    if (name.empty()) name = "AAA";
    option_entry(0).value = std::clamp(c.get(0x00c), 0, 2);
    option_entry(1).max = std::clamp(c.get(0x45c), 2, 3);
    option_entry(1).value = std::clamp(c.get(0x010), 0, option_entry(1).max);
    option_entry(2).value = std::clamp(c.get(0x014), 0, 3);
    set_video(c.video);
    set_weighty(c.weighty != 0);
    paint = c.paint;
    for (size_t i = 0; i < c.volume.size(); ++i) pages[kSoundPage][kVolumeLines[i]].value = std::clamp(c.volume[i], 0, kVolumeMax);
    set_rain_volume(c.rain_volume);
    pages[kSoundPage][kMusicSourceLine].value = c.music_midi ? 1 : 0;
    cars_unlocked = std::clamp(c.get(0x42c), 0, 2);
    tracks_unlocked = std::clamp(c.get(0x454), 0, 9);
    tracks_seen_ = c.get(0x458);
    champ_step = std::clamp(c.get(0x018), 0, kChampSteps - 1);
    champ_prev = std::clamp(c.get(0x01c), 0, kChampSteps - 1);
    for (size_t i = 0; i < 6; ++i) {
        champ_time[i] = c.getf(0x024 + i * 4);
        champ_pos[i] = c.get(0x03c + i * 4);
        champ_points[i] = c.get(0x054 + i * 4);
    }
    champ_failed = c.get(0x440);
    car = std::min(car, 0xb + cars_unlocked);
    if (track % kTracks > tracks_unlocked + 2) track = track - track % kTracks + tracks_unlocked + 2;
}

ChoiceFile Menu::save_choice() const {
    ChoiceFile c = choice_;
    c.set(0x000, car);
    c.set(0x004, track % kTracks);
    c.setstr(0x008, name);
    c.set(0x00c, option(0));
    c.set(0x010, option(1));
    c.set(0x014, option(2));
    c.video = video();
    c.paint = paint;
    const auto v = volumes();
    std::copy(v.begin(), v.end(), c.volume.begin());
    c.rain_volume = rain_volume();
    c.music_midi = music_midi() ? 1 : 0;
    c.mirror = track >= kTracks ? 1 : 0;
    c.weighty = weighty() ? 1 : 0;
    c.set(0x45c, pages[1][0].max);  // (the difficulty's)
    c.set(0x42c, cars_unlocked);
    c.set(0x454, tracks_unlocked);
    c.set(0x458, tracks_seen_);
    c.set(0x018, champ_step);
    c.set(0x01c, champ_prev);
    c.set(0x020, champ_total_);
    for (size_t i = 0; i < 6; ++i) {
        c.setf(0x024 + i * 4, champ_time[i]);
        c.set(0x03c + i * 4, champ_pos[i]);
        c.set(0x054 + i * 4, champ_points[i]);
    }
    c.set(0x440, champ_failed);
    return c;
}

float lap_record(const ChoiceFile& c, int map) {
    if (map < 1 || map > 6) return 0;
    return c.getf(kLapRecords + size_t(map - 1) * kRecordStride);
}

float Menu::lap_record(int map) const { return scr::lap_record(choice_, map); }

int Menu::race_result(int map, float best_lap, float total_time, int laps, bool finished, bool replay_saved) {
    // menu_replay_files: insert into the track's top five (lower is better)
    if (map < 1 || map > 6) return 0;
    const size_t t = size_t(map - 1) * kRecordStride;
    auto insert = [&](size_t table, float time, size_t extra, int extra_value) {
        int pos = 0;
        while (pos < 5 && choice_.getf(table + t + size_t(pos) * 4) <= time) ++pos;
        if (pos >= 5) return -1;
        for (int i = 3; pos <= i; --i) {
            choice_.setf(table + t + size_t(i + 1) * 4, choice_.getf(table + t + size_t(i) * 4));
            choice_.set(table + t + 0x28 + size_t(i + 1) * 4, choice_.get(table + t + 0x28 + size_t(i) * 4));
            choice_.set(table + t + extra + size_t(i + 1) * 4, choice_.get(table + t + extra + size_t(i) * 4));
            choice_.setstr(table + t + 0x14 + size_t(i + 1) * 4, choice_.str(table + t + 0x14 + size_t(i) * 4));
        }
        choice_.setf(table + t + size_t(pos) * 4, time);
        choice_.set(table + t + 0x28 + size_t(pos) * 4, table == kLapRecords ? 1 : 0);
        choice_.set(table + t + extra + size_t(pos) * 4, extra_value);
        choice_.setstr(table + t + 0x14 + size_t(pos) * 4, name);
        return pos;
    };
    if (best_lap < 10000.0f) insert(kLapRecords, best_lap, 0x3c, 0);
    if (!finished || laps != 3) return 0;
    const int pos = insert(kTotalRecords, total_time, 0x3c, game_mode);
    if (pos < 0 || !replay_saved) return 0;
    // the lowest number no other total of the track has
    int n = 1;
    for (int i = 0; i < 5; ++i)
        if (i != pos && choice_.get(kTotalRecords + t + 0x28 + size_t(i) * 4) == n) {
            ++n;
            i = -1;
        }
    choice_.set(kTotalRecords + t + 0x28 + size_t(pos) * 4, n);
    return n;
}

void Menu::show_records() {
    init_state(6);
    brightness = 0;
}

void Menu::draw_loading(Framebuffer& fb, int map, int progress, const std::string& label, bool skip) {
    const PcxImage* bg = loading_picture(map);
    if (!bg) return;
    fb.clear_plane();
    for (int y = 0; y < fb.height(); ++y) {
        const uint8_t* row = bg->pixels.data() + size_t(y * bg->height / fb.height()) * size_t(bg->width);
        for (int x = 0; x < fb.width(); ++x) fb.at(x, y) = row[x * bg->width / fb.width()];
    }
    fb.palette() = bg->palette();
    HudSurface hs(fb, a_.scale());
    hs.replacement(bg->ui_key, 0, 0, hs.width(), hs.height());
    MenuUi s(hs, a_.scale());
    const std::string t = size_t(47) < a_.texts.size() ? a_.texts[47] : "LOADING";
    s.centre(a_.fonts, t, 0x50, 3, 0);
    if (progress < 0) return;
    // (ours) how far the loading is: a bar under it filling left to right, and what it is doing
    const Palette& pal = fb.palette();
    const auto nearest = [&](int r, int g, int b) {
        int best = 0, bd2 = 1 << 30;
        for (int i = 0; i < 256; ++i) {
            const int dr = pal[size_t(i)].r - r, dg = pal[size_t(i)].g - g, db = pal[size_t(i)].b - b;
            const int d2 = dr * dr + dg * dg + db * db;
            if (d2 < bd2) bd2 = d2, best = i;
        }
        return uint8_t(best);
    };
    const uint8_t edge = nearest(0, 0, 0), empty = nearest(60, 60, 60), full = nearest(255, 255, 255);
    const int k = a_.scale(), x0 = 80 * k, x1 = 240 * k, y0 = 0x6c * k, y1 = 0x74 * k;
    const int fill = x0 + 1 + int(int64_t(x1 - x0 - 2) * std::clamp(progress, 0, 1000) / 1000);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const bool border = y == y0 || y == y1 - 1 || x == x0 || x == x1 - 1;
            hs.pixel(x, y, border ? edge : x < fill ? full : empty);
        }
    if (!label.empty()) s.centre(a_.fonts, label, 0x7a, 1, 0);
    if (skip) s.centre(a_.fonts, "PRESS ESC TO SKIP", 0xb4, 1, 0);
}

void Menu::setup_records_page() {
    // frontend_show_load_pcx: the track's loading picture behind the records
    records_track_ = pages[size_t(page)][size_t(selected[size_t(page)])].max;
    backdrop_ = a_.backdrop("LOAD" + std::to_string(records_track_ + 1));
    if (backdrop_) darken_ = build_darken_table(backdrop_->vga_pal.data(), 0.75f);
    cam_rate_ = 8.0f;
    fade_dir_ = 1;
    fade_rate_ = 1.5f;
    hide_objects();
    records_row_ = 0;
}

void Menu::draw_records(MenuUi& s) {
    // menu_draw_dialog: the best total times and best laps of the track
    const auto text = [&](int i) { return size_t(i) < a_.texts.size() ? a_.texts[size_t(i)] : std::string(); };
    const auto centre = [&](const std::string& t, int y, int font, int m) {
        s.centre(a_.fonts, t, y, font, m);
    };
    s.darken(0x30, 0x24, 0xe2, 0xa0, darken_);
    centre(text(31 + records_track_), 2, 3, 0);
    centre(text(42), 0x28, 0, 0);
    centre(text(43), 0x78, 0, 0);
    const size_t t = size_t(records_track_) * kRecordStride;
    auto line = [&](size_t table, int i, bool replay) {
        const float v = choice_.getf(table + t + size_t(i) * 4);
        const int secs = int(v);
        char buf[64];
        std::snprintf(buf, sizeof buf, "\x01%d. %3s %02d.%02d.%02d %s", i + 1, choice_.str(table + t + 0x14 + size_t(i) * 4).c_str(),
                      secs / 60, secs % 60, int((v - float(secs)) * 100.0f), replay ? "R" : " ");
        return std::string(buf);
    };
    for (int i = 0; i < 5; ++i)
        centre(line(kTotalRecords, i, choice_.get(kTotalRecords + t + 0x28 + size_t(i) * 4) != 0), 0x3c + i * 10, 1,
               i == records_row_ ? 1 : 0);  // the selected total (its replay) in orange
    for (int i = 0; i < 5; ++i) centre(line(kLapRecords, i, false), 0x8c + i * 10, 1, 0);
}

Menu::Menu(MenuAssets& assets) : pages(default_pages()), a_(assets) {}

// The original's OPTIONS lines by their place there (0 detail, 1 difficulty, 2 laps): ours moved
// the detail to the VIDEO page.
Menu::Entry& Menu::option_entry(int item) {
    return item == 0 ? video_line(kDetailLine) : pages[1][size_t(item - 1)];
}
Menu::Entry& Menu::video_line(int line) {
    return line < kVsyncLine ? pages[kVideoPage][size_t(line)] : pages[kVideoPage + 1][size_t(line - kVsyncLine)];
}
int Menu::option(int item) const { return const_cast<Menu*>(this)->option_entry(item).value; }

void Menu::hide_objects() {
    cut_ = true;
    // frontend_hide_objects
    for (Item& it : items) it.ch = -1;
    for (Shown& s : car_models) s.visible = false;
    for (Shown& s : map_models) s.visible = false;
}

void Menu::show_title() {
    // frontend_show_title
    backdrop_ = a_.backdrop("MENU1");
    // (in 320x200 units; STARTH.EXE halves its sprites' widths)
    const auto width = [&](int i) { return size_t(i) < a_.sprites.sprites.size() ? a_.sprites.sprites[size_t(i)].w / a_.scale() : 0; };
    logo1_x_ = float(((320 - width(15)) >> 1) - 400);
    logo2_x_ = float(((320 - width(14)) >> 1) - 800);
    page_stack.clear();
    built_page_ = -1;
    fade_rate_ = 0.6f;
    cam_rate_ = 0.6f;
    brightness = 0;
    cam_pow_ = true;
    fade_dir_ = 1;
    from_[0] = from_[1] = to_[0] = to_[1] = 0;
    from_[2] = to_[2] = 0x1004;
    wave_ = 0;
    cam_pitch_ = cam_yaw_from_ = cam_yaw_to_ = cam_roll_ = 0;
    cam_t_ = 0;
    flipping_ = 0;
    mode = draw_mode_ = 0;
    hide_objects();
    sounds.push_back(0);
}

void Menu::init_state(int next) {
    // frontend_init_state: fade out (and spin the camera) into the next mode
    fade_rate_ = 2.0f;
    cam_rate_ = 0.6f;
    cam_t_ = 1.0f;
    to_[2] = 20000;
    cam_roll_ = -12.566371f;
    fade_dir_ = -1;
    draw_mode_ = mode;
    next_mode_ = next;
    mode = 1;
}

void Menu::show_page_background() {
    cut_ = true;
    // frontend_show_page_background
    switch (mode) {
    case 0: show_title(); break;
    case 2: setup_car_page(); break;
    case 3: setup_track_page(); break;
    case 4: setup_name_page(); break;
    case 5: setup_champ_page(); break;
    case 6: setup_records_page(); break;
    default: break;
    }
}

void Menu::setup_car_page() {
    // frontend_screen_menu4: the cars in a row 4000 apart, the camera in front of the selected one
    backdrop_ = a_.backdrop("MENU4");
    cam_pow_ = true;
    fade_rate_ = 1.5f;
    cam_rate_ = 0.95f;
    fade_dir_ = 1;
    to_[2] = from_[2] = 0x1004;
    cam_pitch_ = -0.3926991f;
    from_[0] = to_[0] = car * -4000;
    from_[1] = to_[1] = 500;
    cam_yaw_from_ = cam_yaw_to_ = cam_roll_ = 0;
    cam_t_ = 0;
    hide_objects();
    for (size_t i = 0; i < car_models.size(); ++i) {
        Shown& s = car_models[i];
        s = {};
        s.x = int(i) * -4000;
        s.z = 0xb54;
        s.ay = 1.5707964f;
        s.visible = true;
    }
}

void Menu::setup_track_page() {
    // frontend_screen_menu3: the track models 40000 apart
    backdrop_ = a_.backdrop("MENU3");
    cam_pow_ = true;
    fade_rate_ = 1.5f;
    cam_rate_ = 0.95f;
    fade_dir_ = 1;
    from_[1] = to_[1] = 0x12c0;
    from_[2] = to_[2] = 13000;
    cam_yaw_from_ = cam_yaw_to_ = cam_roll_ = 0;
    cam_t_ = 0;
    from_[0] = to_[0] = track * -40000;
    cam_pitch_ = -0.6283185f;
    hide_objects();
    for (size_t i = 0; i < map_models.size(); ++i) {
        Shown& s = map_models[i];
        s = {};
        s.x = int(i) * -40000;
        s.z = 0xb54;
        s.ay = 1.5707964f;
        s.visible = true;
    }
}

void Menu::setup_name_page() {
    // frontend_screen_menu2: the alphabet as a ring of radius 3500, the camera 4500 out
    backdrop_ = a_.backdrop("MENU2");
    cam_pow_ = false;
    fade_rate_ = 1.5f;
    cam_rate_ = 8.0f;
    name_cursor_ = 0;
    letter_ = float(name.empty() ? 0 : std::clamp(name[0] - 'A', 0, 25));
    fade_dir_ = 1;
    if (letter_ == 0) {
        to_[0] = from_[0] = 0;
        cam_yaw_to_ = 0;
        to_[2] = 0x1194;
    } else {
        const double a = double(letter_ * -kRingStep);
        to_[0] = from_[0] = int(float(std::sin(a)) * 4500.0f);
        to_[2] = int(float(std::cos(a)) * 4500.0f);
        cam_yaw_to_ = letter_ * kRingStep;
    }
    to_[1] = from_[1] = 0x708;
    cam_pitch_ = -0.6283185f;
    cam_roll_ = 0;
    cam_yaw_from_ = cam_yaw_to_;
    from_[2] = to_[2];
    cam_t_ = 0;
    hide_objects();
    float px = 0, pz = 3500.0f;
    const float py = 160.0f;
    for (int i = 0; i < 26; ++i) {
        Item& it = items[size_t(i)];
        it.ch = i + 0x21;
        it.row = i + 0x41;
        it.x0 = int(px);
        it.x1 = it.x0;
        it.y0 = int(py);
        it.y1 = int(float((i & 1) * 500) + py * 16.0f);
        it.timer = float(double(i) * 0.04);
        it.z0 = int(pz);
        it.z1 = it.z0;
        it.angle = 2.2f;
        it.ay = float(i) * kRingStep;
        it.az = 0;
        it.turned = 1;
        it.k = 0;
        it.speed = 1.0f;
        // the next letter: the start point turned by one step about y
        const double a = double(float(i + 1) * -kRingStep);
        const float c = float(std::cos(a)), s = float(std::sin(a));
        px = 3500.0f * s;
        pz = 3500.0f * c;
    }
}

namespace {
// the usual name of a picture's shape (the nearest of them)
const char* aspect_name(bool widescreen, int w, int h) {
    if (!widescreen || h <= 0) return "4:3";
    static constexpr struct { float ratio; const char* name; } kShapes[] = {
        {4.0f / 3.0f, "4:3"}, {16.0f / 10.0f, "16:10"}, {16.0f / 9.0f, "16:9"}, {21.0f / 9.0f, "21:9"}, {32.0f / 9.0f, "32:9"}};
    const float r = float(w) / float(h);
    size_t best = 0;
    for (size_t i = 1; i < std::size(kShapes); ++i)
        if (std::fabs(kShapes[i].ratio - r) < std::fabs(kShapes[best].ratio - r)) best = i;
    return kShapes[best].name;
}
} // namespace

std::string Menu::entry_text(const Entry& e) const {
    if (e.action == kActionBind) {
        // ours: the KEYBOARD / CONTROLLER lines, from main (upper case; the letters have no others)
        const auto& t = page == kControllerPage ? pad_text : key_text;
        std::string str = size_t(e.value) < t.size() ? t[size_t(e.value)] : std::string();
        for (char& c : str) c = (c >= 'a' && c <= 'z') ? char(c - 'a' + 'A') : (c < 0x20 || c > 0x5f) ? '?' : c;
        return str;
    }
    if (e.text >= kOwnText) {
        // the cycled lines (1234) show the text of their value, like MENU.TXT's
        const bool labelled = e.action == kActionVolume || e.action == kActionChoice;
        const size_t i = size_t(e.text - kOwnText + (labelled ? 0 : e.value));
        std::string s = i < std::size(kOwnTexts) ? kOwnTexts[i] : "";
        if (e.action == kActionVolume) s += " " + std::to_string(e.value);
        if (e.action == kActionChoice) {
            char buf[32] = "";
            const int t = e.text - kOwnText;
            if (t == kTxResolution) {
                const auto r = res_list_[size_t(std::clamp(e.value, 0, int(res_list_.size()) - 1))];
                // a size: its shape after it, as shown (without widescreen every size is shown
                // 4:3), and without the label, which would not fit
                if (r.first == 0) std::snprintf(buf, sizeof buf, "NATIVE");
                else return std::to_string(r.first) + "X" + std::to_string(r.second) + " (" +
                            aspect_name(pages[kVideoPage][kWidescreenLine].value != 0, r.first, r.second) + ")";
            } else if (t == kTxDistance) {
                const float d = kViewSteps[std::clamp(e.value, 0, int(std::size(kViewSteps)) - 1)];
                if (d == 0) std::snprintf(buf, sizeof buf, "MAX");
                else std::snprintf(buf, sizeof buf, "%gX", double(d));
            } else if (t == kTxPad) {
                const size_t pi = size_t(std::clamp(e.value, 0, std::max(0, int(pad_names.size()) - 1)));
                std::string n = pi < pad_names.size() ? pad_names[pi] : "ANY";
                for (char& c : n) c = (c >= 'a' && c <= 'z') ? char(c - 'a' + 'A') : (c < 0x20 || c > 0x5f) ? ' ' : c;
                if (n.size() > 18) n.resize(18);
                return "PAD " + n;
            } else if (t == kTxFpsLimit) {
                const int n = kFpsSteps[std::clamp(e.value, 0, int(std::size(kFpsSteps)) - 1)];
                if (n == 0) std::snprintf(buf, sizeof buf, "OFF");
                else std::snprintf(buf, sizeof buf, "%d", n);
            }
            s += std::string(" ") + buf;
        }
        return s;
    }
    const int t = e.text + e.value;
    return size_t(t) < a_.texts.size() ? a_.texts[size_t(t)] : std::string();
}

std::array<int, 4> Menu::volumes() const {
    std::array<int, 4> v{};
    for (size_t i = 0; i < v.size(); ++i) v[i] = pages[kSoundPage][kVolumeLines[i]].value;
    return v;
}

bool Menu::music_midi() const { return pages[kSoundPage][kMusicSourceLine].value != 0; }
void Menu::set_music_midi(bool midi) { pages[kSoundPage][kMusicSourceLine].value = midi ? 1 : 0; }

void Menu::set_pad_choice(int index, std::vector<std::string> names) {
    if (names.empty()) names.push_back("ANY");
    pad_names = std::move(names);
    Entry& e = pages[kControlsPage][kPadLine];
    e.max = int(pad_names.size()) - 1;
    e.value = std::clamp(index, 0, e.max);
}

void Menu::set_volumes(const std::array<int, 4>& v) {
    for (size_t i = 0; i < v.size(); ++i) pages[kSoundPage][kVolumeLines[i]].value = std::clamp(v[i], 0, kVolumeMax);
}

int Menu::rain_volume() const { return pages[kSoundPage][kRainVolumeLine].value; }
void Menu::set_rain_volume(int v) { pages[kSoundPage][kRainVolumeLine].value = std::clamp(v, 0, kVolumeMax); }

VideoSettings Menu::video() const {
    const auto p = [&](int line) -> const Entry& { return const_cast<Menu*>(this)->video_line(line); };
    VideoSettings v;
    v.fullscreen = p(kFullscreenLine).value != 0;
    v.widescreen = p(kWidescreenLine).value != 0;
    const auto r = res_list_[size_t(std::clamp(p(kResolutionLine).value, 0, int(res_list_.size()) - 1))];
    v.width = r.first;
    v.height = r.second;
    v.view_distance = kViewSteps[std::clamp(p(kDistanceLine).value, 0, int(std::size(kViewSteps)) - 1)];
    v.vsync = p(kVsyncLine).value != 0;
    v.frame_limit = kFpsSteps[std::clamp(p(kFpsLine).value, 0, int(std::size(kFpsSteps)) - 1)];
    v.lod = p(kFarModelsLine).value != 0;
    v.mipmaps = p(kMipmapsLine).value != 0;
    v.opengl = p(kApiLine).value != 0;
    v.hardware = p(kRendererLine).value != 0;
    v.filter = p(kFilterLine).value;
    v.aniso = p(kAnisoLine).value;
    v.msaa = p(kAaLine).value;
    v.fog = p(kFadeLine).value != 0;
    v.scaling = p(kScaleLine).value;
    v.textures = p(kTexturesLine).value != 0;
    v.reflections = p(kReflLine).value;
    v.specular = p(kSpecLine).value != 0;
    v.pure_depth = p(kDepthLine).value != 0;
    v.shadows = p(kShadowsLine).value != 0;
    v.lighting = p(kLightingLine).value;
    v.bloom = p(kBloomLine).value != 0;
    v.rain = p(kRainLine).value != 0;
    v.headlight_shadows = p(kHeadShadowsLine).value;
    v.headlight_quality = p(kHeadQualityLine).value;
    return v;
}

void Menu::set_video(const VideoSettings& v) {
    const auto p = [&](int line) -> Entry& { return video_line(line); };
    p(kFullscreenLine).value = v.fullscreen ? 1 : 0;
    p(kWidescreenLine).value = v.widescreen ? 1 : 0;
    set_resolutions(v.widescreen, v.width, v.height);
    // the nearest step (0, no limit, is the last one)
    int d = int(std::size(kViewSteps)) - 1;
    if (v.view_distance > 0) {
        d = 0;
        for (int i = 1; i + 1 < int(std::size(kViewSteps)); ++i)
            if (std::fabs(kViewSteps[i] - v.view_distance) < std::fabs(kViewSteps[d] - v.view_distance)) d = i;
    }
    p(kDistanceLine).value = d;
    p(kVsyncLine).value = v.vsync ? 1 : 0;
    int f = 0;
    for (int i = 0; i < int(std::size(kFpsSteps)); ++i)
        if (std::abs(kFpsSteps[i] - v.frame_limit) < std::abs(kFpsSteps[f] - v.frame_limit)) f = i;
    p(kFpsLine).value = f;
    p(kFarModelsLine).value = v.lod ? 1 : 0;
    p(kMipmapsLine).value = v.mipmaps ? 1 : 0;
    p(kApiLine).value = v.opengl ? 1 : 0;
    p(kRendererLine).value = v.hardware ? 1 : 0;
    p(kFilterLine).value = std::clamp(v.filter, 0, 2);
    p(kAnisoLine).value = std::clamp(v.aniso, 0, 4);
    p(kAaLine).value = std::clamp(v.msaa, 0, 3);
    p(kFadeLine).value = v.fog ? 1 : 0;
    p(kScaleLine).value = std::clamp(v.scaling, 0, 2);
    p(kTexturesLine).value = v.textures ? 1 : 0;
    p(kReflLine).value = std::clamp(v.reflections, 0, 2);
    p(kSpecLine).value = v.specular ? 1 : 0;
    p(kDepthLine).value = v.pure_depth ? 1 : 0;
    p(kShadowsLine).value = v.shadows ? 1 : 0;
    p(kLightingLine).value = std::clamp(v.lighting, 0, 2);
    p(kBloomLine).value = v.bloom ? 1 : 0;
    p(kRainLine).value = v.rain ? 1 : 0;
    p(kHeadShadowsLine).value = std::clamp(v.headlight_shadows, 0, 4);
    p(kHeadQualityLine).value = std::clamp(v.headlight_quality, 0, 2);
}

void Menu::set_resolutions(bool widescreen, int w, int h) {
    // the RES line's sizes for this screen shape; a size of the command line that is in none
    // of them joins them
    res_list_ = video_resolutions(widescreen);
    auto find = [&](int fw, int fh) {
        for (size_t i = 0; i < res_list_.size(); ++i)
            if (res_list_[i].first == fw && res_list_[i].second == fh) return int(i);
        return -1;
    };
    int at = find(w, h);
    if (at < 0 && w > 0 && h > 0) {
        const bool wide_size = w * 3 > h * 4 + h / 8;  // more than a little wider than 4:3
        if (widescreen || !wide_size || (w == 320 && h == 200)) {
            res_list_.push_back({w, h});
            std::stable_sort(res_list_.begin() + 1, res_list_.end(), [](const auto& a, const auto& b) {
                const long long pa = 1LL * a.first * a.second, pb = 1LL * b.first * b.second;
                return pa != pb ? pa < pb : a.first < b.first;
            });
            at = find(w, h);
        } else {
            // widescreen went off on a wide size: the 4:3 size with the nearest height
            at = 0;
            for (size_t i = 1; i < res_list_.size(); ++i)
                if (at == 0 || std::abs(res_list_[i].second - h) < std::abs(res_list_[size_t(at)].second - h))
                    at = int(i);
        }
    }
    auto& e = video_line(kResolutionLine);
    e.max = int(res_list_.size()) - 1;
    e.value = std::max(at, 0);
}

void Menu::cycle(int sel, int step) {
    // our pages' cycled lines: like menu_cycle_option, both ways round
    if (flipping_ != 0) return;
    Entry& e = pages[size_t(page)][size_t(sel)];
    e.value += step;
    if (e.value > e.max) e.value = 0;
    if (e.value < 0) e.value = e.max;
    if (page == kVideoPage && sel == kWidescreenLine) {
        // the sizes to choose from change with the shape (the size stays when it can)
        const auto r = res_list_[size_t(std::clamp(video_line(kResolutionLine).value, 0, int(res_list_.size()) - 1))];
        set_resolutions(e.value != 0, r.first, r.second);
    }
    flipping_ = 1;
    sounds.push_back(2);
}

void Menu::draw_text(const std::string& s) {
    // menu_item_draw_text: letters 0x280 apart, centred on the page, rows 0x180 apart.
    int x;
    if (block_.centred == 0) {
        x = 0x1200 - block_.start * 0x280;
    } else {
        const int len = int(s.size());
        // (the original shifts this unsigned, which goes wrong past 15 letters: none of its lines
        // has more, but ours do; the same for 15 or fewer)
        const int span = (len - 1) * -0x280 + 0x2400;
        x = 0x1200 - (span >= 0 ? int(unsigned(span) >> 1) : -((-span + 1) / 2));
    }
    const int y = block_.ypos * -0x180 + 0x820;
    size_t slot = 0;
    for (unsigned char c : s) {
        if (c < 0x20 || c > 0x7f) return;
        while (slot < items.size() && items[slot].ch != -1) ++slot;
        if (slot >= items.size()) return;
        Item& it = items[slot++];
        it.ch = c - 0x20;
        it.cut = true;
        it.row = block_.row;
        it.x1 = x;
        it.x0 = block_.x0 ? block_.x0 : x;
        x -= 0x280;
        it.y1 = y;
        it.y0 = block_.y0 ? block_.y0 : y;
        it.z1 = 0;
        it.z0 = block_.z0;
        it.turned = block_.turned;
        it.angle = block_.turned ? kPi : 0.0f;
        it.ay = it.az = 0;
        it.sx = block_.sx;
        it.sy = block_.sy;
        it.k = 1;
        it.speed = 1;
        it.timer = block_.phase;
        block_.phase += 0.01f;
        // the next letter flies in from a start point turned by 0.09 rad
        const double c0 = std::cos(double(block_.spin)), s0 = std::sin(double(block_.spin));
        const int px = block_.x0, py = block_.y0;
        block_.x0 = int(double(py) * s0 + double(px) * c0);
        block_.y0 = int(double(py) * c0 - double(px) * s0);
    }
}

void Menu::arrow_item(int x, int y, bool down) {
    // (ours) a scrolling page's arrow, beside its first or last line: the font's V, turned over for up
    for (Item& it : items) {
        if (it.ch != -1) continue;
        it = Item{};
        it.ch = 'V' - 0x20;
        it.cut = true;
        it.row = -1;
        it.x0 = it.x1 = x;
        it.y0 = it.y1 = y;
        it.turned = 0;
        it.angle = 0;
        it.az = down ? 0.0f : kPi;
        it.k = 0;
        return;
    }
}

void Menu::update_item_static(Item& it) {
    // menu_item_update: straight to the place on the page
    if (it.ch == -1) return;
    it.ix = it.x1;
    it.iy = it.y1;
    it.iz = it.z1;
    if (it.row == selected[size_t(page)]) it.angle = kPi / 2;
    it.iax = it.angle;
    it.iay = it.ay;
    it.iaz = it.az;
    it.k = 0;
    it.timer = 0;
}

void Menu::update_item_zoom(Item& it, float dt) {
    // menu_item_update_zoom
    if (it.ch == -1) return;
    it.timer -= dt;
    if (it.timer <= 0) it.timer = 0;
    const double k = it.k;
    const double ease = 1.0 - std::cos(k * 1.570796371f);
    it.ix = int(std::cos(k * 6.283185482f) * double(float(it.sx) * it.k) + ease * double(it.x0 - it.x1) + double(it.x1));
    it.iy = int(std::sin(k * 6.283185482f) * double(float(it.sy) * it.k) + ease * double(it.y0 - it.y1) + double(it.y1));
    it.iz = int(ease * double(it.z0 - it.z1) + double(it.z1));
    float px = 0.5f;
    if (it.turned) px = (float(it.ix) + 4608.0f) * float(0.0001085069444444444);
    float py = (float(it.iy) + 2080.0f) * float(0.0002403846153846154);
    if (it.turned == 0) py = py * kPi + wave_ * 0.25f;
    else py = py * kPi + wave_;
    it.iz = int(std::sin(double(px * 6.283185482f + py)) * 150.0 + double(it.iz));
    it.iax = it.angle;
    it.iay = it.ay;
    it.iaz = it.az;
    if (it.k != 0) {
        it.k -= dt * it.speed;
        if (it.k < 0) it.k = 0;
    }
    if (it.turned == 0 && flipping_ == 0) {
        if (it.angle != 0) {
            it.angle -= dt * 12.566370964f;
            if (it.angle < 0.05f) it.angle = 0;
        }
    } else if (it.angle != kPi) {
        if (flipping_ && 1.570796371f < it.angle) built_page_ = -2;
        it.angle = dt * 12.566370964f + it.angle;
        if (kPi < it.angle) it.angle = kPi;
    }
}

void Menu::update_item_slide(Item& it, float dt) {
    // menu_item_update_slide: the name ring's letters drop in and bounce
    if (it.ch == -1) return;
    it.timer -= dt;
    if (0 < it.timer) return;
    it.timer = 0;
    it.ix = it.x1;
    it.iy = int(std::pow(double(it.k), 2.0) * double(it.y0 - it.y1) + double(it.y1));
    it.iz = it.z1;
    it.iax = it.angle;
    it.iay = it.ay;
    it.iaz = it.az;
    if (it.speed != -1.0f) {
        if (it.speed != 0) {
            it.k = float(double(dt) * 2.5 + double(it.k));
            if (1.0f <= it.k) {
                it.k = 1;
                it.speed = 0;
                it.y1 = int(double(it.y1) * 0.4);  // the next bounce is lower
                if (it.y1 - it.y0 < 0) {
                    it.speed = -1;
                    it.y1 = it.y0;
                }
            }
        } else {
            it.k -= dt * 2.0f;
            if (it.k < 0) {
                it.k = 0;
                it.speed = 1;
            }
        }
    }
    if (it.turned) {
        if (it.angle != 2.199114918708801f) {
            it.angle = dt * 12.566370964f + it.angle;
            if (2.199114918708801f < it.angle) it.angle = 2.199114918708801f;
        }
    } else if (it.angle != -0.6283185482025146f) {
        it.angle -= dt * 12.566370964f;
        if (it.angle < -0.6283185482025146f) it.angle = -0.6283185482025146f;
    }
}

void Menu::build_page_items(float dt) {
    // menu_build_page_items
    const auto& entries = pages[size_t(page)];
    if (built_page_ != page || rebuild_) {
        // Ours: a page with lines longer than 15 letters (the original's are 13 at most) is
        // seen from further back, so that they fit; the VIDEO page as for its longest size
        size_t longest = 0;
        for (const Entry& e : entries) longest = std::max(longest, entry_text(e).size());
        if (page == kVideoPage) {
            Entry res = pages[kVideoPage][kResolutionLine];
            for (res.value = 0; res.value < int(res_list_.size()); ++res.value) longest = std::max(longest, entry_text(res).size());
        }
        const float across = longest > 15 ? float(longest + 1) / 16.0f : 1.0f;
        const int z = across > 1.0f ? int(float(kCameraZ) * across) : kCameraZ;
        if (to_[2] != z) {
            from_[2] = int(cam_.z);
            to_[2] = z;
            cam_t_ = 1.0f;
        }
        // (ours) at most kVisibleLines lines, from scroll_ on, the selected one among them
        const int count = int(entries.size());
        const int shown = visible_lines(count);
        int& first = scroll_[size_t(page)];
        const int sel = selected[size_t(page)];
        first = std::clamp(std::clamp(first, sel - shown + 1, sel), 0, count - shown);
        for (Item& it : items) it.ch = -1;
        block_.row = first;
        block_.ypos = 8 - shown;
        block_.centred = 1;
        block_.phase = 0;
        const bool sliding = slide_ != 0 && built_page_ == page;
        rebuild_ = false;
        block_.x0 = sliding ? 0 : kVariants[variant_][0];
        block_.y0 = sliding ? 0 : kVariants[variant_][1];
        block_.z0 = sliding ? 0 : kVariants[variant_][2];
        block_.spin = 0.09f;
        block_.sx = sliding ? 0 : kVariants[variant_][3];
        block_.sy = sliding ? 0 : kVariants[variant_][4];
        for (int i = first; i < first + shown; ++i) {
            block_.turned = i != sel;
            draw_text(entry_text(entries[size_t(i)]));
            ++block_.row;
            block_.ypos += 2;
        }
        if (sliding) {
            // a scroll: every line slides a line's height (two rows) from where it was
            for (Item& it : items) {
                if (it.ch == -1) continue;
                it.x0 = it.x1;
                it.y0 = it.y1 - slide_ * 2 * 0x180;
                it.z0 = it.z1;
                it.timer = 0;
                it.speed = 6.0f;
            }
        } else if (++variant_ > 7) {
            variant_ = 0;
        }
        slide_ = 0;
        // (and the arrows: more lines above or below)
        // (in the rows above and below the lines, which a scrolling page leaves free)
        if (first > 0) arrow_item(0, (8 - shown - 1) * -0x180 + 0x820 + 0x60, false);
        if (first + shown < count) arrow_item(0, (8 + shown - 1) * -0x180 + 0x820 - 0xc0, true);
    }
    // menu_hide_page_items: the selected line faces front
    for (Item& it : items)
        if (it.row >= 0) it.turned = it.row == selected[size_t(page)] ? 0 : 1;  // (row -1: a scroll arrow)
    wave_ = dt * 9.42477798f + wave_;
    if (25.132741928f < wave_) wave_ = 0;
    if (built_page_ == -2) {
        // after an option changed: the new text straight in place, the line flips back
        for (Item& it : items) update_item_static(it);
        built_page_ = page;
        flipping_ = 0;
    } else {
        for (Item& it : items) update_item_zoom(it, dt);
        if (built_page_ != -2) built_page_ = page;
    }
}

bool Menu::type_letter(char c) {
    // The table at 0x102e00 (names from MENU.DTR, in this order): what each cheat sets.
    static const char* const kCheats[9] = {"TAZOR", "VTELO", "MONTY", "JOINT", "CLOCK", "ABURN", "INVER", "MIRRO", "UPDOW"};
    c = char(std::toupper(static_cast<unsigned char>(c)));
    if (c < 'A' || c > 'Z') return false;
    // the letter goes at the end (the fifth place takes every further letter)
    const int pos = std::clamp(cheat_len_, 0, 4);
    cheat_buf_[size_t(pos)] = c;
    if (cheat_len_ < 4) ++cheat_len_;
    const int len = pos + 1;
    int misses = 0;
    for (int k = 0; k < 9; ++k) {
        bool match = true;
        for (int i = 0; i < len && match; ++i) match = kCheats[k][i] == cheat_buf_[size_t(i)];
        if (!match) {
            ++misses;
            continue;
        }
        if (len == 5) {
            switch (k) {
            case 0: cars_unlocked = 1; break;           // TAZOR: the last car
            case 1: tracks_unlocked = 3; break;         // VTELO: tracks up to 5
            case 2: race_options = 1; break;            // MONTY: the second obstacles
            case 3: race_options = 2; break;            // JOINT: the third obstacles
            case 4: race_options ^= 4; break;           // CLOCK: the clock stands still
            case 5: break;                              // ABURN: points at nothing
            case 6: tracks_unlocked = 9; break;         // INVER: every track, reversed too
            case 7: race_options ^= 0x10; break;        // MIRRO: the mirror world
            case 8: race_options ^= 0x20; break;        // UPDOW: upside down
            }
            sounds.push_back(8);
            cheat_len_ = 0;
            return true;
        }
    }
    if (misses == 9) cheat_len_ = 0;
    return false;
}

void Menu::name_page_update(float dt) {
    // menu_letters_update: the selected letter tips towards the camera
    const int row = int(letter_) + 0x41;
    for (Item& it : items) it.turned = it.row == row ? 0 : 1;
    for (Item& it : items) update_item_slide(it, dt);
    if (letter_ == 0) {
        to_[0] = 0;
        cam_yaw_to_ = 0;
        to_[2] = 0x1194;
    } else {
        const double a = double(letter_ * -kRingStep);
        to_[0] = int(float(std::sin(a)) * 4500.0f);
        to_[2] = int(float(std::cos(a)) * 4500.0f);
        cam_yaw_to_ = letter_ * kRingStep;
    }
}

void Menu::setup_champ_page() {
    // frontend_show_champ_pcx
    cam_pow_ = true;
    fade_rate_ = 1.5f;
    cam_rate_ = 0.95f;
    fade_dir_ = 1;
    hide_objects();
    if (game_mode == -1) {
        champ_pos.fill(-1);
        champ_step = champ_prev = 0;
    }
    champ_step = std::clamp(champ_step, 0, kChampSteps - 1);
    backdrop_ = a_.backdrop(kChamp[champ_step].backdrop);
    if (backdrop_) darken_ = build_darken_table(backdrop_->vga_pal.data(), 0.75f);
    idle_ = 0;
}

void Menu::draw_champ(MenuUi& s) {
    // champ_draw_standings
    const ChampStep& st = kChamp[std::clamp(champ_step, 0, kChampSteps - 1)];
    const auto block = [&](int i) -> const std::vector<std::string>& {
        static const std::vector<std::string> none;
        return size_t(i) < a_.champ_text.size() ? a_.champ_text[size_t(i)] : none;
    };
    const auto line = [&](int i) { return block(i).empty() ? std::string() : block(i)[0]; };
    const auto centre = [&](const std::string& t, int y, int font, int m) {
        s.centre(a_.fonts, t, y, font, m);
    };
    champ_total_ = 0;
    if (st.kind == 3) {
        s.darken(0x10, 0x24, 0x120, 0x88, darken_);
        centre(line(kChampLeague + st.track), 2, 2, 2);
        s.text(a_.fonts, 0x1c, 0x30, line(kChampTrack), 0, 0xf);
        s.text(a_.fonts, 0x58, 0x30, line(kChampPos), 0, 0xf);
        s.text(a_.fonts, 0xaa, 0x30, line(kChampTime), 0, 0xf);
        s.text(a_.fonts, 0xf6, 0x30, line(kChampScore), 0, 0xf);
        int y = 0x3e;
        char buf[64];
        for (int i = 0; i < 6; ++i) {
            std::snprintf(buf, sizeof buf, "-%d-", i + 1);
            s.text(a_.fonts, 0x26, y, buf, 0, 0xf);
            std::string score;
            if (champ_pos[size_t(i)] == -1) {
                s.text(a_.fonts, 0x58, y, "\x01-", 0, 0xf);
                s.text(a_.fonts, 0x8c, y, "\x01--.--.--", 0, 0xf);
                score = "\x01-";
            } else if (champ_failed == 1 && st.race == i) {
                s.text(a_.fonts, 0x58, y, "\x01" "10", 0, 0xf);
                s.text(a_.fonts, 0x8c, y, "\x01" "00.00.00", 0, 0xf);
                score = "\x01" "0";
            } else {
                std::snprintf(buf, sizeof buf, "\x01%d", champ_pos[size_t(i)]);
                s.text(a_.fonts, 0x58, y, buf, 0, 0xf);
                const float t = champ_time[size_t(i)];
                const int secs = int(t);
                std::snprintf(buf, sizeof buf, "\x01%02d.%02d.%02d", secs / 60, secs % 60, int((t - float(secs)) * 100.0f));
                s.text(a_.fonts, 0x8c, y, buf, 0, 0xf);
                champ_total_ += champ_points[size_t(i)];
                std::snprintf(buf, sizeof buf, "\x01%d", champ_points[size_t(i)]);
                score = buf;
            }
            s.text(a_.fonts, 0x10a, y, score, 0, 0xf);
            y += 0xe;
        }
        y += 4;
        std::snprintf(buf, sizeof buf, "%s:\x01%02d", line(kChampTotal).c_str(), champ_total_);
        s.text(a_.fonts, 0x114 - s.measure(a_.fonts, buf, 0), y, buf, 0, 0xf);
        y += 0x18;
        std::snprintf(buf, sizeof buf, "%s:%d", line(kChampQualify).c_str(), st.value);
        s.centre(a_.fonts, buf, y, 0, 0xf);
    } else {
        // a text page, one line per font height
        const int h = size_t(st.font) < a_.fonts.fonts.size() ? a_.fonts.fonts[size_t(st.font)].height / s.scale() : 8;
        int y = 0x20;
        for (const std::string& l : block(st.text)) {
            centre(l, y, st.font, 2);
            y += h;
        }
    }
    if ((frame_ & 0x7f) < 0x48) {
        const std::string t = size_t(56) < a_.texts.size() ? a_.texts[56] : std::string();
        centre(t, 0xbe, 0, 2);
    }
}

void Menu::champ_advance() {
    // champ_advance: after the standings, the next race, the next league or the end
    const ChampStep& st = kChamp[champ_step];
    if (3 < champ_pos[size_t(st.race)] || champ_failed != 0) {
        champ_prev = champ_step - 1;
        champ_step = st.fail;
        return;
    }
    // (the step's third field, here the league: only the last one asks for a win every time)
    if (st.track < 3 || champ_pos[size_t(st.race)] == 1) {
        if (st.race != 5) {
            champ_prev = champ_step;
            champ_step = st.next;
            return;
        }
        if (st.value <= champ_total_) {
            champ_step = st.next;
            champ_prev = champ_step;
            champ_pos.fill(-1);
            return;
        }
    }
    champ_prev = champ_step - 1;
    champ_step = st.fail;
}

void Menu::after_race(bool finished, bool failed, int position, float total_time) {
    if (game_mode != 2) {
        show_title();
        return;
    }
    // champ_store_race_result
    const ChampStep& st = kChamp[champ_step];
    champ_failed = failed || !finished ? 1 : 0;
    const int r = std::clamp(st.race, 0, 5);
    champ_pos[size_t(r)] = position;
    champ_time[size_t(r)] = total_time;
    champ_points[size_t(r)] = kChampPoints[std::clamp(position, 0, 4)];
    int best = 0;
    for (int i = 0; i <= r; ++i) best += champ_points[size_t(i)];
    for (int i = r + 1; i < 6; ++i) best += 9;
    champ_step = std::min(champ_step + 1, kChampSteps - 1);
    champ_prev = champ_step;
    if (best < kChamp[champ_step].value) champ_failed = 2;
    // frontend_init_state(5) from the title backdrop
    show_title();
    hide_objects();
    mode = draw_mode_ = 5;
    setup_champ_page();
}

void Menu::start_race() {
    // frontend_load_attack_map / frontend_start_race for a normal game
    MenuRace r;
    r.game_mode = game_mode;
    r.map = track % kTracks + 1;
    if (6 < r.map) {
        r.map -= 6;
        r.mirrored = true;
    }
    // (ours) the mirrored tracks (13..24 on the track page): the MIRRO cheat's mirror world
    r.race_options = race_options | (track >= kTracks ? 0x10 : 0);
    r.weighty = weighty();
    r.car = car;
    r.laps = kLaps[std::clamp(option(2), 0, 3)];
    r.level = option(1) == 3 ? 4 : option(1);
    if (game_mode == 4 || game_mode == 0x20 || game_mode == 0x40) {
        // the special modes: alone, one lap (frontend_load_attack_map passes 0 laps - 1)
        r.laps = 1;
        r.ghost = ghost_;
    }
    if (game_mode == 2) {
        // a championship race: the step's track and league, three laps
        const ChampStep& st = kChamp[champ_step];
        r.map = st.track;
        r.mirrored = false;
        r.laps = 3;
        r.level = st.value;
    }
    // race_load_track: 'L' files only for LOW (DAT_0011d2b4 < 1)
    r.detail = std::clamp(option(0), 0, 2);
    r.high_detail = r.detail >= 1;
    r.speech = volumes()[0] > 0;  // ours: the announcer at 0 is the original's SPEECH OFF
    r.music = true;
    r.name = name;
    race = r;
}

void Menu::activate() {
    // frontend_activate_item
    if (mode != 0) {
        if (mode == 5) {
            // champ step: race, standings, next league or the end
            const ChampStep& st = kChamp[champ_step];
            switch (st.kind) {
            case 0:
                game_mode = 2;
                init_state(2);
                brightness = 0;
                break;
            case 1:
                if (st.text == 14 || st.text == 15 || st.text == 16) tracks_unlocked = std::max(tracks_unlocked, st.track);
                champ_prev = champ_step;
                champ_step = st.next;
                game_mode = 0;
                init_state(5);
                brightness = 0;
                break;
            case 2:
                if (st.text == 18) {
                    // the whole championship won: the last car, all tracks, AFTERBURNER
                    cars_unlocked = 1;
                    tracks_unlocked = 9;
                    option_entry(1).max = 3;
                }
                page = 0;
                built_page_ = -1;
                page_stack.clear();
                show_title();
                break;
            case 3:
                champ_advance();
                init_state(5);
                brightness = 0;
                break;
            default: break;
            }
        } else if (mode == 2) {
            start_race();
        } else if (mode == 3) {
            draw_mode_ = mode;
            tracks_seen_ = tracks_unlocked;
            fade_dir_ = -1;
            brightness = 0;
            fade_rate_ = 1.5f;
            mode = 1;
            next_mode_ = 2;
        } else if (mode == 6) {
            // frontend_activate_item on the records: the selected total's replay, if its file is there
            const size_t at = kTotalRecords + size_t(records_track_) * kRecordStride + size_t(records_row_) * 4;
            const int n = choice_.get(at + 0x28);
            const std::string file = "REPLAY" + std::to_string(records_track_) + std::to_string(n) + ".RPL";
            std::string path;
            std::error_code ec;
            for (const std::string& d : replay_dirs)
                if (path.empty() && std::filesystem::exists(d + file, ec)) path = d + file;
            if (n == 0 || path.empty()) return;
            MenuRace r;
            r.game_mode = choice_.get(at + 0x3c) | 0x80;
            r.map = records_track_ + 1;
            r.detail = std::clamp(option(0), 0, 2);
            r.high_detail = r.detail >= 1;
            r.speech = volumes()[0] > 0;
            r.music = true;
            r.name = name;
            r.replay = path;
            race = r;
        } else if (mode == 4) {
            draw_mode_ = mode;
            brightness = 0;
            fade_rate_ = 1.5f;
            next_mode_ = after_name_;
            fade_dir_ = -1;
            mode = 1;
        }
        return;
    }
    const auto& entries = pages[size_t(page)];
    const int sel = selected[size_t(page)];
    if (sel < 0 || size_t(sel) >= entries.size()) return;
    const int action = entries[size_t(sel)].action;
    auto push = [&](int to) {
        page_stack.push_back(page);
        page = to;
        sounds.push_back(0);
    };
    switch (action) {
    case 0:  // NORMAL GAME: name, track, car
        game_mode = 1;
        after_name_ = 3;
        init_state(4);
        sounds.push_back(3);
        break;
    case 1: push(5); break;   // championship: NEW / RESUME
    case 28:                  // TIME ATTACK: NEW (no ghost) / RESUME (the saved ghost)
        game_mode = 4;
        push(3);
        break;
    case 24:
    case 25:
        ghost_ = action == 25;
        after_name_ = 3;
        init_state(4);
        sounds.push_back(3);
        break;
    case 29:                  // CONE CARNAGE
    case 30:                  // SLALOM
        game_mode = action == 29 ? 0x20 : 0x40;
        after_name_ = 3;
        init_state(4);
        sounds.push_back(3);
        break;
    case 26:                  // a new championship
        game_mode = -1;
        after_name_ = 5;
        init_state(4);
        sounds.push_back(3);
        break;
    case 27:                  // resume where it was left
        game_mode = 0;
        champ_step = champ_prev;
        after_name_ = 5;
        init_state(4);
        sounds.push_back(3);
        break;
    case 2: push(4); break;   // special modes
    case 3:                   // NETWORK GAME (ours: there is no network play; a notice says so)
        notice_ = kNoticeTime;
        if (backdrop_) darken_ = build_darken_table(backdrop_->vga_pal.data(), 0.3f);
        sounds.push_back(0);
        break;
    case 4: push(1); break;   // options
    case 21: push(6); break;  // view records
    case kActionSound: push(kSoundPage); break;  // ours: the volumes
    case kActionVideo: push(kVideoPage); break;  // ours: the picture
    case kActionAdvanced: push(kVideoPage + 1); break;
    case kActionControls: push(kControlsPage); break;  // ours: the controls
    case kActionKeyboard: push(kKeyboardPage); break;
    case kActionController: push(kControllerPage); break;
    case kActionBind:
        // ours: main waits for the key, button or axis (and sets the line's text meanwhile)
        bind_request = BindRequest{page == kControllerPage, entries[size_t(sel)].value};
        sounds.push_back(2);
        break;
    case kActionDefaults:
        controls_reset = true;
        sounds.push_back(2);
        break;
    case kActionVolume:
        change_volume(sel, 1);
        break;
    case kActionChoice:
        cycle(sel, 1);
        break;
    case 31:                  // a track's records
        init_state(6);
        sounds.push_back(3);
        break;
    case 1234:
        // menu_cycle_option
        if (page >= kSoundPage) {
            cycle(sel, 1);  // ours (the same, and the VIDEO page's widescreen line changes the sizes)
            break;
        }
        if (flipping_ == 0) {
            Entry& e = pages[size_t(page)][size_t(sel)];
            if (e.max < ++e.value) e.value = 0;
            flipping_ = 1;
        }
        sounds.push_back(2);
        break;
    default: break;
    }
}

void Menu::change_volume(int sel, int step) {
    // like menu_cycle_option: the line flips over to its new text (up past the top wraps to 0)
    if (flipping_ != 0) return;
    Entry& e = pages[size_t(page)][size_t(sel)];
    e.value += step;
    if (e.value > e.max) e.value = 0;
    if (e.value < 0) e.value = 0;
    flipping_ = 1;
    sounds.push_back(2);
}

void Menu::handle_keys(const MenuKeys& k) {
    // frontend_handle_keys: one action per key press (the last key is remembered)
    const int key = k.esc ? 0x20 : k.enter ? 0x10 : k.down ? 2 : k.up ? 1 : k.left ? 4 : k.right ? 8 : 0;
    if (key != 0) idle_ = 0;
    if (key == 0 || key == last_key_) {
        last_key_ = key;
        return;
    }
    if (notice_ > 0 && mode == 0) {
        // the notice goes away with any key (and does nothing else)
        last_key_ = key;
        notice_ = 0;
        return;
    }
    if (mode == 2 && paint_enabled && (paint_open_ || key == 1) && !paint_lines().empty()) {
        // ours: the car's paint (see Menu::paint)
        last_key_ = key;
        const int n = int(tint_presets().size());
        const size_t base = TintTable::at(car / 2 % kTintCars, car & 1, 1);
        const std::vector<int> lines = paint_lines();
        paint_line_ = std::clamp(paint_line_, 0, int(lines.size()) - 1);
        if (!paint_open_) {
            paint_open_ = true;
            paint_line_ = 0;
            sounds.push_back(2);
        } else if (key == 0x20 || key == 0x10) {
            paint_open_ = false;
            paint_changed = true;
            sounds.push_back(0);
        } else if (key == 1 || key == 2) {
            const int to = std::clamp(paint_line_ + (key == 1 ? -1 : 1), 0, int(lines.size()) - 1);
            if (to != paint_line_) sounds.push_back(1);
            paint_line_ = to;
        } else if (key == 4 || key == 8) {
            const int g = lines[size_t(paint_line_)];
            int32_t& v = paint[base + size_t(g - 1)];
            v = ((v + (key == 4 ? -1 : 1)) % n + n) % n;
            sounds.push_back(6);
        }
        return;
    }
    if (key == 0x20) {
        last_key_ = key;
        switch (mode) {
        case 0:
            if (page_stack.empty()) {
                quit = true;
                return;
            }
            if (page == kVideoPage) video_apply = true;
            page = page_stack.back();
            page_stack.pop_back();
            sounds.push_back(0);
            break;
        case 2:  // back to the track page (the championship page in a championship)
            if (game_mode == 2) {
                init_state(5);
                brightness = 0;
                break;
            }
            fade_dir_ = -1;
            brightness = 0;
            fade_rate_ = 1.5f;
            next_mode_ = 3;
            draw_mode_ = mode;
            mode = 1;
            break;
        case 3:  // back to the name page
            fade_dir_ = -1;
            brightness = 0;
            fade_rate_ = 1.5f;
            next_mode_ = 4;
            draw_mode_ = mode;
            mode = 1;
            tracks_seen_ = tracks_unlocked;
            break;
        default: {
            // frontend_return_to_title (the page stays where it was)
            const auto stack = page_stack;
            built_page_ = -1;
            brightness = 0;
            show_title();
            page_stack = stack;
            break;
        }
        }
        return;
    }
    if (key == 0x10) {
        last_key_ = key;
        activate();
        return;
    }
    if (key == 1 || key == 2) {
        last_key_ = key;
        if (mode == 0) {
            int& sel = selected[size_t(page)];
            if (key == 1 && sel != 0) {
                --sel;
                sounds.push_back(1);
            } else if (key == 2 && sel < int(pages[size_t(page)].size()) - 1) {
                ++sel;
                sounds.push_back(1);
            }
            // (ours) past the lines shown: the page scrolls a line, the lines sliding
            const int shown = visible_lines(int(pages[size_t(page)].size()));
            int& first = scroll_[size_t(page)];
            if (sel < first || sel >= first + shown) {
                slide_ = sel < first ? -1 : 1;
                first = sel < first ? sel : sel - shown + 1;
                rebuild_ = true;  // (in place: build_page_items)
            }
        } else if (mode == 6) {
            // the records page: which total's replay Enter plays
            if (key == 1 && records_row_ != 0) {
                --records_row_;
                sounds.push_back(4);
            } else if (key == 2 && records_row_ < 4) {
                ++records_row_;
                sounds.push_back(4);
            }
        } else if (mode == 4) {
            if (key == 1 && name_cursor_ != 0) {
                --name_cursor_;
                sounds.push_back(5);
            } else if (key == 2 && name_cursor_ < 2) {
                ++name_cursor_;
                sounds.push_back(5);
            }
        }
        return;
    }
    // left / right
    if (mode == 0) {
        // ours: a volume of the SOUND page goes down / up (no wrapping)
        const int sel = selected[size_t(page)];
        const auto& entries = pages[size_t(page)];
        if (sel >= 0 && size_t(sel) < entries.size() && entries[size_t(sel)].action == kActionVolume) {
            last_key_ = key;
            const Entry& e = entries[size_t(sel)];
            if (key == 4 ? e.value > 0 : e.value < e.max) change_volume(sel, key == 4 ? -1 : 1);
        } else if (page == kControllerPage && sel >= 0 && size_t(sel) < entries.size()) {
            // ours: an axis between analog and digital (read as a key)
            last_key_ = key;
            bind_toggle = entries[size_t(sel)].value;
            sounds.push_back(2);
        } else if (sel >= 0 && size_t(sel) < entries.size() && (page >= kSoundPage || entries[size_t(sel)].text >= kOwnText) &&
                   (entries[size_t(sel)].action == 1234 || entries[size_t(sel)].action == kActionChoice)) {
            // ours: our pages' other lines (and ours on the original's pages: COLLISIONS) step either way
            last_key_ = key;
            cycle(sel, key == 4 ? -1 : 1);
        }
    } else if (mode == 2 || mode == 3) {
        const bool left = key == 4;
        const int step = mode == 2 ? 4000 : 40000;
        int& sel = mode == 2 ? car : track;
        const int last = mode == 2 ? 0xb + cars_unlocked : last_track();
        if (cam_t_ < 0.8f && (left ? sel != 0 : sel < last)) {
            sounds.push_back(6);
            cam_t_ = 1.0f;
            last_key_ = key;
            from_[0] = int(cam_.x);
            // (ours) the mirrored tracks follow the unlocked ones: past the last of those the
            // camera goes on to the first mirrored track (over any locked ones), and back
            int to = sel + (left ? -1 : 1);
            if (mode == 3 && !left && to < kTracks && to > tracks_unlocked + 2) to = kTracks;
            if (mode == 3 && left && to == kTracks - 1) to = tracks_unlocked + 2;
            to_[0] -= (to - sel) * step;
            sel = to;
        }
    } else if (mode == 4 && cam_t_ < 0.1f) {
        last_key_ = key;
        cam_yaw_from_ = cam_yaw_to_;
        std::memcpy(from_, to_, sizeof from_);
        letter_ += key == 8 ? 1.0f : -1.0f;
        if (25 < letter_) letter_ = 0;
        if (letter_ < 0) letter_ = 25;
        cam_t_ = 1.0f;
        if (name.size() < 3) name.resize(3, 'A');
        name[size_t(name_cursor_)] = char(int(letter_) + 'A');
    }
}

void Menu::update_camera(float dt) {
    // frontend_update_camera: yaw by the shortest way, everything blended by f (t^4 or t)
    int yf = int(cam_yaw_from_ * kToUnits) & 0x7ff, yt = int(cam_yaw_to_ * kToUnits) & 0x7ff;
    if (yf < yt && 0x400 <= yt - yf) yf += 0x800;
    if (yt < yf && 0x400 <= yf - yt) yt += 0x800;
    const float f = cam_pow_ ? float(std::pow(double(cam_t_), 4.0)) : cam_t_;
    cam_.pitch = float(int(cam_pitch_ * kToUnits) & 0x7ff);
    cam_.roll = float(int(cam_roll_ * kToUnits) & 0x7ff);
    cam_.yaw = float(int(float(yf - yt) * f + float(yt)));
    cam_.x = float(int(float(from_[0] - to_[0]) * f + float(to_[0])));
    cam_.y = float(int(float(from_[1] - to_[1]) * f + float(to_[1])));
    cam_.z = float(int(float(from_[2] - to_[2]) * f + float(to_[2])));
    if (cam_t_ != 0) {
        cam_t_ -= dt * cam_rate_;
        if (cam_t_ < 0) {
            std::memcpy(from_, to_, sizeof from_);
            cam_yaw_from_ = cam_yaw_to_;
            cam_t_ = 0;
        }
    }
}

void Menu::fade(float dt) {
    // frontend_fade_update
    if (fade_dir_ == 1) {
        brightness += dt * fade_rate_;
        if (1.0f <= brightness) {
            brightness = 1;
            fade_dir_ = 0;
        }
    } else if (fade_dir_ == -1) {
        brightness -= dt * fade_rate_;
        if (brightness < 0) {
            brightness = 0;
            fade_dir_ = 0;
        }
    }
}

void Menu::update(const MenuKeys& keys, float dt) {
    prev_ = {cam_, items, car_models, map_models, logo1_x_, logo2_x_, brightness, backdrop_, draw_mode_};
    cut_ = false;
    for (Item& it : items) it.cut = false;
    sounds.clear();
    ++frame_;
    handle_keys(keys);
    update_camera(dt);
    // frontend_handle_keys / frontend_draw_frame: 30 seconds without a key on a menu page and
    // frontend_run ends: the intro demo again
    if (notice_ > 0) notice_ = std::max(0.0f, notice_ - dt);
    if (mode == 0) {
        idle_ += dt;
        if (30.0f < idle_) {
            want_demo = true;
            idle_ = 0;  // (the menu is kept while the demo runs: the next wait starts afresh)
        }
    }
    // frontend_update_page
    switch (mode) {
    case 0: build_page_items(dt); break;
    case 1:
        if (from_[2] != to_[2]) cam_roll_ = dt * kPi + cam_roll_;
        if (fade_dir_ == 0) {
            mode = draw_mode_ = next_mode_;
            show_page_background();
        }
        break;
    case 2:
        for (Shown& s : car_models) {
            s.ay = dt * 1.570796371f + s.ay;
            if (6.283185482f <= s.ay) s.ay = 0;
        }
        break;
    case 3:
        for (Shown& s : map_models) {
            s.ay = dt * 0.785398185f + s.ay;
            if (6.283185482f <= s.ay) s.ay = 0;
        }
        break;
    case 4: name_page_update(dt); break;
    case 5:
        // a text page moves on by itself after 10 seconds
        idle_ += dt;
        if (kChamp[champ_step].kind != 3 && 10.0f < idle_) {
            idle_ = 0;
            activate();
        }
        break;
    default: break;
    }
    if (draw_mode_ == 0) {
        // menu_draw_title_scroll: the logos slide in
        const auto width = [&](int i) { return size_t(i) < a_.sprites.sprites.size() ? a_.sprites.sprites[size_t(i)].w / a_.scale() : 0; };
        const float l1 = float((320 - width(15)) >> 1), l2 = float((320 - width(14)) >> 1);
        if (logo1_x_ < l1) logo1_x_ = dt * 350.0f + logo1_x_;
        if (l1 < logo1_x_) logo1_x_ = l1;
        if (logo2_x_ < l2) logo2_x_ = dt * 700.0f + logo2_x_;
        if (l2 < logo2_x_) logo2_x_ = l2;
    }
    fade(dt);
}

void Menu::draw_title_scroll(MenuUi& s, float logo1, float logo2) {
    s.sprite(a_.sprites, 15, int(logo1 + 4.0f), 0);
    s.sprite(a_.sprites, 14, int(logo2), 0x10);
}

void Menu::draw_car_select(MenuUi& s) {
    // menu_draw_car_select
    const auto text = [&](int i) { return size_t(i) < a_.texts.size() ? a_.texts[size_t(i)] : std::string(); };
    const auto centre = [&](const std::string& t, int y, int font, int m) {
        s.centre(a_.fonts, t, y, font, m);
    };
    const int h0 = a_.fonts.fonts.empty() ? 8 : a_.fonts.fonts[0].height / s.scale();
    const int h1 = a_.fonts.fonts.size() > 1 ? a_.fonts.fonts[1].height / s.scale() : 8;
    centre(text(kCarSelection), 2, 3, 2);
    if (size_t(car) >= a_.car_info.size()) return;
    const MenuCar& c = a_.car_info[size_t(car)];
    centre(c.name, h0 * 3, 0, 2);
    const std::vector<int> lines = paint_enabled ? paint_lines() : std::vector<int>{};
    // (more than three paint lines take the transmission's line too, to fit above the bottom)
    const bool tall = paint_open_ && lines.size() > 3;
    if (!tall) centre(text(kAutomatic + c.transmission), h0 * -5 + 200, 0, 2);
    if (paint_open_ && !lines.empty()) {
        // ours: the car's paint, in place of its figures (its tint groups only)
        const size_t base = TintTable::at(car / 2 % kTintCars, car & 1, 1);
        const auto& presets = tint_presets();
        int y = tall ? 198 - int(lines.size()) * h1 : h1 * -5 + 0xd2;
        for (size_t li = 0; li < lines.size(); ++li) {
            const int g = lines[li];
            const int v = std::clamp(int(paint[base + size_t(g - 1)]), 0, int(presets.size()) - 1);
            std::string line = (g == kTintWheels ? std::string("WHEELS") : "TINT " + std::to_string(g)) + " " + presets[size_t(v)].name;  // (the group, as the files name it)
            if (int(li) == paint_line_) line = "< " + line + " >";
            centre(line, y, 1, 2);
            y += h1;
        }
        return;
    }
    if (!lines.empty()) centre("UP: PAINT", h0 * 4 + 2, 1, 2);
    const int w = s.measure(a_.fonts, std::string(size_t(std::max({text(kMaxSpeed).size(), text(kGrip).size(), text(kAcceleration).size()})), 'A'), 1);
    const int x = (320 - (w + 0x40)) >> 1;
    int y = h1 * -5 + 0xd2;
    s.text(a_.fonts, x, y, text(kMaxSpeed), 1, 2);
    char kmh[32];
    std::snprintf(kmh, sizeof kmh, "%d KMH", c.max_speed);
    s.text(a_.fonts, x + w, y, kmh, 1, 2);
    y += h1;
    s.text(a_.fonts, x, y, text(kGrip), 1, 2);
    s.sprite(a_.sprites, c.grip + 4, x + w, y + 1);
    y += h1;
    s.text(a_.fonts, x, y, text(kAcceleration), 1, 2);
    s.sprite(a_.sprites, c.acceleration + 9, x + w, y + 1);
    // the arrows, lit while the camera moves that way
    if (car != 0) s.sprite(a_.sprites, (to_[0] <= from_[0] || cam_t_ <= 0.5f) ? 0 : 2, 8, 100);
    if (0xb + cars_unlocked != car) s.sprite(a_.sprites, (from_[0] <= to_[0] || cam_t_ <= 0.5f) ? 1 : 3, 0xee, 100);
}

std::vector<int> Menu::paint_lines() const {
    std::vector<int> out;
    const size_t i = size_t((car / 2 % kTintCars) * kTintSchemes + (car & 1));
    for (int g = 1; g <= kTintGroups; ++g)
        if (i < paint_groups.size() && (paint_groups[i] >> (g - 1) & 1)) out.push_back(g);
    return out;
}

void Menu::draw_track_select(MenuUi& s) {
    // menu_draw_track_select
    const auto text = [&](int i) { return size_t(i) < a_.texts.size() ? a_.texts[size_t(i)] : std::string(); };
    const auto centre = [&](const std::string& t, int y, int font, int m) {
        s.centre(a_.fonts, t, y, font, m);
    };
    const int h2 = a_.fonts.fonts.size() > 2 ? a_.fonts.fonts[2].height / s.scale() : 8;
    centre(text(kTrackSelection), 2, 3, 2);
    // (ours) a mirrored track's name in the mirror too
    s.set_mirror_text(track >= kTracks);
    if (size_t(track % kTracks) < a_.track_names.size()) centre(a_.track_names[size_t(track % kTracks)], h2 * -2 + 200, 2, 2);
    s.set_mirror_text(false);
    if (tracks_seen_ < tracks_unlocked && (frame_ & 0x3f) < 0x20) centre(text(kNewTrack), 0x20, 1, 2);
    if (track != 0) s.sprite(a_.sprites, (to_[0] <= from_[0] || cam_t_ <= 0.5f) ? 0 : 2, 8, 100);
    if (last_track() != track) s.sprite(a_.sprites, (from_[0] <= to_[0] || cam_t_ <= 0.5f) ? 1 : 3, 0xee, 100);
}

void Menu::draw_name_entry(MenuUi& s) {
    // menu_draw_name_entry
    const auto text = [&](int i) { return size_t(i) < a_.texts.size() ? a_.texts[size_t(i)] : std::string(); };
    s.centre(a_.fonts, text(kEnterName), 2, 3, 2);
    const std::string shown = "\x01" + name;
    const int x = (320 - s.measure(a_.fonts, shown, 2)) >> 1;
    s.text(a_.fonts, x, 0x4c, shown, 2, 2);
    s.text(a_.fonts, x + name_cursor_ * 0x15, 0x58, "\x01-", 2, 2);
}

void Menu::draw(Framebuffer& fb, Renderer& renderer, float alpha) {
    cam_.center_y = 100.0f;
    const bool blend = alpha < 1.0f && !cut_ && prev_.backdrop == backdrop_ && prev_.draw_mode == draw_mode_;
    const auto mix = [&](float from, float to) { return from + (to - from) * alpha; };
    // (angles: the shortest way round)
    const auto turn = [&](float from, float to, float full) { return to - std::remainder(to - from, full) * (1.0f - alpha); };
    Camera cam = cam_;
    shown_brightness_ = brightness;
    float logo1 = logo1_x_, logo2 = logo2_x_;
    if (blend) {
        cam.x = mix(prev_.cam.x, cam_.x);
        cam.y = mix(prev_.cam.y, cam_.y);
        cam.z = mix(prev_.cam.z, cam_.z);
        cam.pitch = turn(prev_.cam.pitch, cam_.pitch, 2048.0f);
        cam.yaw = turn(prev_.cam.yaw, cam_.yaw, 2048.0f);
        cam.roll = turn(prev_.cam.roll, cam_.roll, 2048.0f);
        shown_brightness_ = mix(prev_.brightness, brightness);
        logo1 = mix(prev_.logo1_x, logo1_x_);
        logo2 = mix(prev_.logo2_x, logo2_x_);
    }
    // an object between its last two places (whole angles at a step, as the original)
    const auto place = [&](Pose& p, bool between, float x0, float y0, float z0, float x, float y, float z, float ax0, float ay0, float az0, float ax, float ay, float az) {
        const auto angle = [&](float from, float to) {
            const float at = float(int(to * kToUnits) & 0x7ff);
            return between ? turn(float(int(from * kToUnits) & 0x7ff), at, 2048.0f) : at;
        };
        p.x = between ? mix(x0, x) : x;
        p.y = between ? mix(y0, y) : y;
        p.z = between ? mix(z0, z) : z;
        p.ax = angle(ax0, ax);
        p.ay = angle(ay0, ay);
        p.az = angle(az0, az);
    };
    renderer.begin(a_.scene, cam, fb, 0);
    if (backdrop_ && renderer.sink()) {
        // (ours) the hardware renderer: the backdrop behind the 3D view it draws (the picture
        // here is only what lies over it)
        renderer.set_backdrop(&*backdrop_);
        fb.palette() = backdrop_->palette();
        fb.scene_brightness = shown_brightness_;
    } else if (backdrop_) {
        // the backdrop (nearest-scaled when the framebuffer is not its size)
        // (each source column worked out once; each row that repeats the one above it copied)
        const PcxImage& bg = *backdrop_;
        thread_local std::vector<int> column;
        column.resize(size_t(fb.width()));
        for (int x = 0; x < fb.width(); ++x) column[size_t(x)] = int(int64_t(x) * bg.width / fb.width());
        int last_src = -1;
        for (int y = 0; y < fb.height(); ++y) {
            const int sy = int(int64_t(y) * bg.height / fb.height());
            uint8_t* out = &fb.at(0, y);
            if (sy == last_src) {
                std::memcpy(out, &fb.at(0, y - 1), size_t(fb.width()));
                continue;
            }
            last_src = sy;
            const uint8_t* row = bg.pixels.data() + size_t(sy) * size_t(bg.width);
            for (int x = 0; x < fb.width(); ++x) out[x] = row[column[size_t(x)]];
        }
        // frontend_draw_frame: the MIRRO / UPDOW cheats flip the backdrop too
        if (race_options & 0x10)
            for (int y = 0; y < fb.height(); ++y) std::reverse(&fb.at(0, y), &fb.at(0, y) + fb.width());
        if (race_options & 0x20)
            for (int y = 0; y < fb.height() / 2; ++y)
                std::swap_ranges(&fb.at(0, y), &fb.at(0, y) + fb.width(), &fb.at(0, fb.height() - 1 - y));
        fb.palette() = bg.palette();
    }
    for (size_t i = 0; i < items.size(); ++i) {
        const Item& it = items[i];
        if (it.ch == -1) continue;
        const Item& was = prev_.items[i];
        Pose p;
        place(p, blend && !it.cut && was.ch == it.ch, float(was.ix), float(was.iy), float(was.iz), float(it.ix), float(it.iy), float(it.iz), was.iax, was.iay, was.iaz, it.iax, it.iay,
              it.iaz);
        p.animation = 0x35e * it.ch + 0x226;
        renderer.draw_model(a_.letter, p);
    }
    auto shown = [&](const Shown& s, const Shown& was, const Model& m, int32_t animation) {
        if (!s.visible) return;
        Pose p;
        place(p, blend && was.visible, float(was.x), float(was.y), float(was.z), float(s.x), float(s.y), float(s.z), was.ax, was.ay, was.az, s.ax, s.ay, s.az);
        p.animation = animation;
        p.paint = paint_car_;
        renderer.draw_model(m, p);
    };
    for (size_t i = 0; i < car_models.size(); ++i)
        if (i / 2 < a_.cars.size()) {
            paint_car_ = int(i) == car;  // (ours) the player's car in its paint (Pose::paint)
            shown(car_models[i], prev_.car_models[i], a_.cars[i / 2], (i & 1) ? 0xe000 : 0x6000);
        }
    paint_car_ = false;
    for (size_t i = 0; i < map_models.size(); ++i) {
        const auto& maps = i < size_t(kTracks) ? a_.maps : a_.maps_mirrored;  // (ours: 12 on mirrored)
        if (i % 6 < maps.size()) shown(map_models[i], prev_.map_models[i], maps[i % 6], 0x6000);
    }
    renderer.finish();
    HudSurface hs(fb, a_.scale());
    MenuUi s(hs, a_.scale());
    switch (draw_mode_) {
    case 0: draw_title_scroll(s, logo1, logo2); break;
    case 2: draw_car_select(s); break;
    case 3: draw_track_select(s); break;
    case 4: draw_name_entry(s); break;
    case 5: draw_champ(s); break;
    case 6: draw_records(s); break;
    default: break;
    }
    if (notice_ > 0 && draw_mode_ == 0) {
        // ours: NETWORK GAME is not there (in a box like the records')
        s.darken(0x30, 0x58, 0xe0, 0x30, darken_);
        s.centre(a_.fonts, "NETWORK GAME", 0x5e, 0, 2);
        s.centre(a_.fonts, "IS NOT SUPPORTED YET", 0x72, 0, 2);
    }
    for (auto& c : fb.palette()) {
        c.r = uint8_t(float(c.r) * shown_brightness_);
        c.g = uint8_t(float(c.g) * shown_brightness_);
        c.b = uint8_t(float(c.b) * shown_brightness_);
    }
    fb.plane_brightness = shown_brightness_;
}

} // namespace scr
