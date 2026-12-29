#pragma once
// Sound effects as the original plays them through the HMI SOS DIGI library (sfx_* in STARTL.EXE).
//
// Samples are DATA/SOUND.DAT entries <name>.RAW: unsigned 8-bit mono at 11025 Hz (the rate
// sound_init asks the driver for). Each comes with a SOUND_FX record (SoundFxDef, 0x24 bytes)
// from a .DTR section:
//
//   name[12]  volume  loop  loop_start  loop_leng  pitch  pan
//
// volume, pitch and pan carry flags in the top byte (0x10000000: the game changes it while
// playing); the low bits are the start value (volume 0..0x7fff, pitch 16.16, pan 0..0xffff with
// 0x8000 the centre). loop is a loop count (-1 forever); with loop_leng the sample plays once
// and then repeats [loop_start, loop_start + loop_leng).
//
// The tables are loaded in this order (sfx_load_tables), and the game plays samples by index:
//   GEN.DAT SFXSBASE.DTR  0 skidfx 1 crash 2 oppmotor 3 automoto 4 wallh1 5 hit_0 6 click
//                         7 autogall 8 dentone 9 door 10 taz3 11 taz4
//   MAPn.DAT MAPnDAT.DTR  the track's own (animated trucks, planes, ...)
//   GEN.DAT SPFXBASE.DTR + SPFXFULL.DTR  the announcer (g_speech_first_sfx)
//
// Mixer stands in for the SOS driver: voices with a sample, pitch, volume, pan and loop, mixed
// in software. It has no SDL dependency; the frontend pulls stereo float frames from it.

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace scr {

constexpr int kSampleRate = 11025;  // the driver rate the original asks for (0x2b11)

struct SoundFx {
    std::string name;
    uint32_t volume = 0x7fff, pitch = 0x10000, pan = 0x01000000;
    int loop = 0, loop_start = 0, loop_leng = 0;
    std::vector<uint8_t> data;  // unsigned 8-bit, 11025 Hz
};

// Reads SOUND_FX records from a .DTR text.
std::vector<SoundFx> parse_sound_fx(const std::string& dtr_text);

class SoundBank {
public:
    // gen_dat: DATA/GEN.DAT, sound_dat: DATA/SOUND.DAT, map_dat: DATA/MAPn.DAT (may be empty),
    // track_name "MAP1". speech: load the announcer (SPFXBASE, and SPFXFULL when full_speech).
    bool load(const std::string& gen_dat, const std::string& sound_dat, const std::string& map_dat,
              const std::string& track_name, bool speech = true, bool full_speech = true);
    std::vector<SoundFx> fx;
    int num_base = 0;          // g_num_base_sound_fx
    int speech_first = -1;     // g_speech_first_sfx
    int num_speech = 0;        // g_num_speech_sfx
    bool speech_full = false;  // g_speech_full_set
};

// Something that adds itself to the mix (CD audio).
class AudioSource {
public:
    virtual ~AudioSource() = default;
    // Adds `frames` stereo frames at `rate` Hz to out (interleaved L, R), scaled by gain.
    virtual void mix(float* out, int frames, int rate, float gain) = 0;
};

// (ours) The rain's sound, made here: a soft hiss, duller under a roof, and the patter of single drops.
// In the car the hiss is far off, and the drops patter on the roof and, brighter, on the windscreen, more
// of them on the glass the faster it goes.
class RainSound final : public AudioSource {
public:
    std::atomic<float> level{0.0f};      // 0 .. 1: how loud it should be (it gets there in a moment)
    std::atomic<bool> sheltered{false};  // in a tunnel: quieter and duller
    std::atomic<bool> inside{false};     // heard from the driver's seat
    std::atomic<float> speed{0.0f};      // the car's, 0 standing .. 1
    void mix(float* out, int frames, int rate, float gain) override;

private:
    float white();
    void taps(float* out, int frames, int rate, float gain);
    float in_ = 0, far_[4]{};
    static constexpr size_t kNotes = 20;
    // (inside, left and right) the drops landing, the roof and the glass ringing from them, the patter behind
    float hit_[2]{}, panel_[2][kNotes][2]{}, bed_[2][6]{};
    uint32_t seed_ = 0x2545f491u;
    float now_ = 0, dull_ = 0;
    float low_[2]{}, soft_[2]{}, tick_[2]{}, ring_[2]{};
    // (outside, left and right) the rain all round, the drops landing near by: the big ones, the small ones
    float fall_[2][4]{}, big_[2]{}, small_[2]{}, thud_[2]{}, crisp_[2]{}, wall_[2]{};
};

// The volume groups of the options menu (ours): every voice belongs to one, the music to the last.
enum class SoundGroup : uint8_t {
    Announcer,  // the SPFX lines
    Engine,     // the player's engine
    Effects,    // everything else: CPU engines, skids, crashes, scenery, the menu's sounds
    Music,      // CD audio or the MIDI tunes
};
constexpr int kSoundGroups = 4;

class Mixer {
public:
    static constexpr int kVoices = 16;

    void set_bank(const SoundBank* bank);

    // sfx_play: starts a sample with its SOUND_FX settings; returns a handle, -1 if none free.
    // The group only picks the volume setting it is mixed at (sfx_play_continue keeps it).
    // on_body (ours): something hits the player's own car, which carries it to who sits in it (inside).
    int play(int sample, SoundGroup group = SoundGroup::Effects, bool on_body = false);
    // sfx_stop: returns -1 (what the game stores back into its handle).
    int stop(int handle);
    void stop_all();
    // sfx_play_continue: the voice switches to another sample when the current one wraps.
    void continue_with(int handle, int sample);
    void set_pitch(int handle, int pitch);    // 16.16 (sosDIGISetPitch); 0 becomes 1
    void set_volume(int handle, int volume);  // 0..0x7fff (sosDIGISetSampleVolume)
    void set_pan(int handle, int pan);        // 0 left .. 0x8000 centre .. 0xffff right
    bool playing(int handle) const;           // the handle still plays its sample
    int sample_of(int handle) const;          // -1 when the voice has ended
    int active_voices() const;

    // Options: master volumes 0..1, linear interpolation instead of the driver's nearest sample.
    // sfx_volume and music_volume are the race's car-stereo panel (and photo mode's silence);
    // group_volume the options menu's settings, on top of them. A voice at volume 0 still
    // plays on (and ends when it would), it is only not heard.
    std::atomic<float> sfx_volume{1.0f}, music_volume{0.7f};
    std::array<std::atomic<float>, kSoundGroups> group_volume{1.0f, 1.0f, 1.0f, 1.0f};
    void set_group_volume(SoundGroup g, float v) { group_volume[size_t(g)] = std::clamp(v, 0.0f, 1.0f); }
    std::atomic<bool> smooth{true};
    // (ours) Heard from inside the car (the driver's view): the engine and the effects through its
    // body, duller, and quieter but for what hits the car itself; the other effects the most. The announcer and the music, which are in the
    // car, stay as they are. Changes over in a moment; false: the mix exactly as without it.
    std::atomic<bool> inside{false};
    void set_music(std::shared_ptr<AudioSource> music);
    // (ours) A sound that goes on by itself (the rain), at sfx_volume and a volume of its own; null: none.
    std::atomic<float> ambience_volume{1.0f};
    void set_ambience(std::shared_ptr<AudioSource> sound);
    // Called on every play (sample index), for logging.
    std::function<void(int)> on_play;

    // Mixes `frames` stereo float frames at `rate` Hz (called from the audio thread).
    void mix(float* out, int frames, int rate);

private:
    struct Voice {
        int sample = -1, next = -1;
        uint32_t generation = 0;
        uint64_t pos = 0;      // 32.32 fixed point position in the sample
        uint32_t pitch = 0x10000;
        int volume = 0x7fff, pan = 0x8000;
        bool use_pan = false;
        int loops_left = 0;    // -1 forever
        bool segment = false;  // loops the loop_start..loop_leng segment
        SoundGroup group = SoundGroup::Effects;
        bool on_body = false;
    };
    Voice* voice(int handle);
    const Voice* voice(int handle) const;
    void start(Voice& v, int sample);

    mutable std::mutex mutex_;
    const SoundBank* bank_ = nullptr;
    std::array<Voice, kVoices> voices_{};
    uint32_t generation_ = 0;
    std::shared_ptr<AudioSource> music_, ambience_;
    // (inside) the engine, the effects and the knocks on the car each on their own, and their filters
    std::array<std::vector<float>, 3> outside_;
    float inside_now_ = 0;
    float muffle_[3][4]{}, boom_[2]{};
    void through_body(float* out, int frames, int rate);
};

} // namespace scr
