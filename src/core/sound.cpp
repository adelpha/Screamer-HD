#include "core/sound.h"

#include "core/archive.h"
#include "core/dtr.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace scr {

std::vector<SoundFx> parse_sound_fx(const std::string& dtr_text) {
    std::vector<SoundFx> out;
    auto values = DtrFile(dtr_text).section("SOUND_FX");
    if (!values) return out;
    // Records of 7 values: name, volume, loop, loop_start, loop_leng, pitch, pan.
    for (size_t i = 0; i + 7 <= values->size(); i += 7) {
        const auto& v = *values;
        SoundFx fx;
        fx.name = v[i].text;
        fx.volume = uint32_t(v[i + 1].i);
        fx.loop = v[i + 2].i;
        fx.loop_start = v[i + 3].i;
        fx.loop_leng = v[i + 4].i;
        fx.pitch = uint32_t(v[i + 5].i);
        fx.pan = uint32_t(v[i + 6].i);
        out.push_back(std::move(fx));
    }
    return out;
}

namespace {

std::string text_of(const Archive& a, const std::string& name) {
    auto d = a.read(name);
    return d ? std::string(d->begin(), d->end()) : std::string();
}

} // namespace

bool SoundBank::load(const std::string& gen_dat, const std::string& sound_dat, const std::string& map_dat,
                     const std::string& track_name, bool speech, bool full_speech) {
    fx.clear();
    num_base = 0;
    speech_first = -1;
    num_speech = 0;
    speech_full = false;
    auto gen = Archive::open(gen_dat);
    auto snd = Archive::open(sound_dat);
    if (!gen || !snd) return false;
    // sfx_load_tables: SFXSBASE, the track's SOUND_FX, then the announcer (sfx_load_special).
    fx = parse_sound_fx(text_of(*gen, "SFXSBASE.DTR"));
    num_base = int(fx.size());
    if (!map_dat.empty() && !track_name.empty()) {
        if (auto map = Archive::open(map_dat)) {
            auto track = parse_sound_fx(text_of(*map, track_name + "DAT.DTR"));
            fx.insert(fx.end(), track.begin(), track.end());
        }
    }
    if (speech) {
        speech_first = int(fx.size());
        auto base = parse_sound_fx(text_of(*gen, "SPFXBASE.DTR"));
        fx.insert(fx.end(), base.begin(), base.end());
        if (full_speech) {
            auto full = parse_sound_fx(text_of(*gen, "SPFXFULL.DTR"));
            speech_full = !full.empty();
            fx.insert(fx.end(), full.begin(), full.end());
        }
        num_speech = int(fx.size()) - speech_first;
    }
    // sfx_load_samples: <name>.RAW from SOUND.DAT.
    for (SoundFx& f : fx) {
        auto data = snd->read(f.name + ".RAW");
        if (data) f.data = std::move(*data);
    }
    return num_base > 0;
}

void Mixer::set_bank(const SoundBank* bank) {
    std::lock_guard lock(mutex_);
    bank_ = bank;
    for (Voice& v : voices_) v.sample = -1;
}

void Mixer::set_music(std::shared_ptr<AudioSource> music) {
    std::lock_guard lock(mutex_);
    music_ = std::move(music);
}

void Mixer::set_ambience(std::shared_ptr<AudioSource> sound) {
    std::lock_guard lock(mutex_);
    ambience_ = std::move(sound);
}

float RainSound::white() {
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return float(int32_t(seed_)) / 2147483648.0f;
}

// Outside, after a recording of rain: a soft bed with as much in each octave (not white noise, which is
// all hiss), and single drops landing near by, most of them small and crisp, a few big and close.
void RainSound::mix(float* out, int frames, int rate, float gain) {
    const float to = std::clamp(level.load(), 0.0f, 1.0f) * (sheltered.load() ? 0.3f : 1.0f), to_dull = sheltered.load() ? 1.0f : 0.0f;
    if (to <= 0.0f && now_ < 1e-4f) return;
    const float to_in = inside.load() ? 1.0f : 0.0f, far_off = 1.0f - std::exp(-6.2831853f * 700.0f / float(rate)), turn = 1.0f - std::exp(-1.0f / (0.06f * float(rate)));
    const auto pole = [&](float hz) { return 1.0f - std::exp(-6.2831853f * hz / float(rate)); };
    const float ease = pole(0.6f), low = pole(350.0f), tick_off = std::exp(-1.0f / (0.004f * float(rate))), chance = 90.0f / float(rate);
    const float f0 = pole(90.0f), f1 = pole(420.0f), f2 = pole(2100.0f), f3 = pole(9500.0f), thud = pole(1500.0f), crisp = pole(2600.0f), air = pole(8000.0f);
    const float big_off = std::exp(-1.0f / (0.0018f * float(rate))), small_off = std::exp(-1.0f / (0.0006f * float(rate)));
    const float bigs = 45.0f / float(rate), smalls = 120.0f / float(rate);
    const auto dice = [&] { return (white() + 1.0f) * 0.5f; };
    for (int i = 0; i < frames; ++i) {
        now_ += (to - now_) * ease;
        dull_ += (to_dull - dull_) * ease;
        const float soft = 0.55f - 0.42f * dull_;
        if (const float d = dice(); d < bigs + smalls) {
            const float x = dice(), side = 0.15f + 0.7f * dice(), loud = 0.10f + 2.4f * std::pow(x, 9.0f);
            float* const drop = d < bigs ? big_ : small_;
            drop[0] += loud * (1.0f - side);
            drop[1] += loud * side;
        }
        const float all = white(), open_air = air + (0.13f - air) * dull_;
        for (int c = 0; c < 2; ++c) {
            // the rain outside
            const float w = 0.53f * all + 0.85f * white();
            float* const f = fall_[c];
            f[0] += (w - f[0]) * f0;
            f[1] += (w - f[1]) * f1;
            f[2] += (w - f[2]) * f2;
            f[3] += (w - f[3]) * f3;
            const float bed = (f[1] - f[0]) * 0.27f + f[2] * 0.085f + f[3] * 0.031f;
            const float v = white();
            thud_[c] += (v * big_[c] - thud_[c]) * thud;
            const float tick = v * small_[c];
            crisp_[c] += (tick - crisp_[c]) * crisp;
            big_[c] *= big_off;
            small_[c] *= small_off;
            const float near_by = (thud_[c] * 0.75f + (tick - crisp_[c]) * 0.40f) * (1.0f - dull_);
            wall_[c] += (bed + near_by - wall_[c]) * open_air;  // (a tunnel's mouth takes the top off)
            // what is heard of it in the car
            const float n = white();
            low_[c] += (n - low_[c]) * low;
            soft_[c] += (n - low_[c] - soft_[c]) * soft;
            if ((white() + 1.0f) * 0.5f < chance) tick_[c] = 0.3f + 0.3f * white();
            tick_[c] *= tick_off;
            ring_[c] += (tick_[c] * white() - ring_[c]) * 0.35f;
            const float open = soft_[c] * 0.16f + low_[c] * 0.25f + ring_[c] * 0.35f * (1.0f - dull_);
            float heard = wall_[c];
            if (to_in > 0.0f || in_ > 1e-4f) {
                // (through the car's body: two poles)
                far_[c] += (open - far_[c]) * far_off;
                far_[c + 2] += (far_[c] - far_[c + 2]) * far_off;
                heard += (far_[c + 2] * 0.7f - heard) * in_;
            }
            out[i * 2 + c] += heard * now_ * gain;
        }
        in_ += (to_in - in_) * turn;
    }
    if (in_ > 1e-3f) taps(out, frames, rate, gain * in_ * now_ * (1.0f - dull_));
}

// The drops on the car, after a recording in a real one: no note in it anywhere, only noise. A
// thick bed of drops too many to tell apart, and over it single ones, each a burst of noise gone in a
// thousandth of a second. Even up to about 2 kHz (as much in each octave), falling off above.
// The panels the drops land on: the roof's steel (damped by its lining, a short drum) and, higher and
// shorter still, the windscreen. Always the same notes, so close and so short that they make a knock and
// no pitch; a drop sets some going more than others, by where it lands.
struct PanelNote {
    float hz, ms, loud;
};
constexpr PanelNote kPanels[] = {
    {262, 12.0f, 0.42f}, {347, 11.0f, 0.50f}, {451, 10.0f, 0.56f}, {548, 9.0f, 0.60f},  {662, 7.0f, 0.66f},  {771, 7.0f, 0.85f},
    {884, 6.5f, 1.00f},  {1013, 6.5f, 1.00f}, {1129, 6.0f, 1.00f}, {1277, 6.0f, 0.95f}, {1431, 5.5f, 0.85f}, {1618, 5.0f, 0.70f},
    {1853, 4.5f, 0.50f}, {2140, 4.0f, 0.34f},
    // the glass
    {1370, 4.0f, 0.45f}, {1745, 3.6f, 0.60f}, {2210, 3.2f, 0.60f}, {2790, 2.8f, 0.50f}, {3480, 2.4f, 0.38f}, {4390, 2.0f, 0.28f},
};
constexpr size_t kRoofNotes = 14;
constexpr float kBed = 0.3f, kBody = 0.062f, kTick = 0.075f;

void RainSound::taps(float* out, int frames, int rate, float gain) {
    const float fast = std::clamp(speed.load(), 0.0f, 1.0f), r = float(rate);
    const auto pole = [&](float hz) { return 1.0f - std::exp(-6.2831853f * hz / r); };
    static_assert(std::size(kPanels) == kNotes);
    float turn_re[kNotes], turn_im[kNotes];
    for (size_t n = 0; n < kNotes; ++n) {
        const float off = std::exp(-1000.0f / (kPanels[n].ms * r)), step = 6.2831853f * kPanels[n].hz / r;
        turn_re[n] = off * std::cos(step);
        turn_im[n] = off * std::sin(step);
    }
    const float p0 = pole(35.0f), p1 = pole(260.0f), p2 = pole(1900.0f), top = pole(1900.0f + 900.0f * fast), floor = pole(110.0f), air = pole(5000.0f);
    const float hit_off = std::exp(-1.0f / (0.0005f * r));
    const float on_roof = 260.0f / r, on_glass = (180.0f + 260.0f * fast) / r;
    const auto chance = [&] { return (white() + 1.0f) * 0.5f; };
    for (int i = 0; i < frames; ++i) {
        const float c = chance();
        if (c < on_roof + on_glass) {
            // (most of them small, a few large; each somewhere between left and right)
            const bool roof = c < on_roof;
            const float big = chance(), loud = 0.25f + 2.6f * big * big * big * big * big * big, side = chance();
            const float to[2] = {loud * (1.0f - side), loud * side};
            hit_[0] += to[0];
            hit_[1] += to[1];
            for (size_t n = roof ? 0 : kRoofNotes; n < (roof ? kRoofNotes : kNotes); ++n) {
                const float w = kPanels[n].loud * white();
                panel_[0][n][1] += w * to[0];
                panel_[1][n][1] += w * to[1];
            }
        }
        const float both = white();
        for (size_t k = 0; k < 2; ++k) {
            float body = 0.0f;
            for (size_t n = 0; n < kNotes; ++n) {
                float* const z = panel_[k][n];
                const float re = z[0] * turn_re[n] - z[1] * turn_im[n];
                z[1] = z[0] * turn_im[n] + z[1] * turn_re[n];
                z[0] = re;
                body += re;
            }
            const float x = 0.6f * both + 0.8f * white(), y = x * hit_[k];
            hit_[k] *= hit_off;
            // the many too small to tell apart (pink: as much in each octave)
            float* const f = bed_[k];
            f[0] += (x - f[0]) * p0;
            f[1] += (x - f[1]) * p1;
            f[2] += (x - f[2]) * p2;
            const float pink = f[0] * 2.2f + f[1] * 0.9f + f[2] * 0.42f;
            f[3] += (pink - f[3]) * top;
            f[4] += (f[3] - f[4]) * floor;  // (the rumble under it is the road's and the engine's)
            // the tick of each as it lands
            f[5] += (y - f[5]) * air;
            out[size_t(i) * 2 + k] += ((f[3] - f[4]) * kBed + body * kBody + f[5] * kTick) * gain;
        }
    }
}

Mixer::Voice* Mixer::voice(int handle) {
    if (handle < 0) return nullptr;
    Voice& v = voices_[size_t(handle & (kVoices - 1))];
    if (v.sample < 0 || v.generation != uint32_t(handle) >> 4) return nullptr;
    return &v;
}

const Mixer::Voice* Mixer::voice(int handle) const {
    return const_cast<Mixer*>(this)->voice(handle);
}

void Mixer::start(Voice& v, int sample) {
    const SoundFx& f = bank_->fx[size_t(sample)];
    v.sample = sample;
    v.next = -1;
    v.pos = 0;
    v.pitch = f.pitch & 0x0fffffff;
    if (v.pitch == 0) v.pitch = 0x10000;
    v.volume = int(std::min<uint32_t>(f.volume & 0xffff, 0x7fff));
    v.use_pan = ((f.pan >> 24) & 0xf) != 0 && (f.pan & 0x10000000) != 0;
    v.pan = 0x8000;
    v.loops_left = f.loop;
    v.segment = f.loop_leng != 0;
}

int Mixer::play(int sample, SoundGroup group, bool on_body) {
    std::lock_guard lock(mutex_);
    if (!bank_ || sample < 0 || size_t(sample) >= bank_->fx.size() || bank_->fx[size_t(sample)].data.empty()) return -1;
    for (size_t i = 0; i < voices_.size(); ++i) {
        Voice& v = voices_[i];
        if (v.sample >= 0) continue;
        start(v, sample);
        v.group = group;
        v.on_body = on_body;
        generation_ = (generation_ + 1) & 0x07ffffff;
        v.generation = generation_;
        if (on_play) on_play(sample);
        return int(v.generation << 4 | uint32_t(i));
    }
    return -1;
}

int Mixer::stop(int handle) {
    std::lock_guard lock(mutex_);
    if (Voice* v = voice(handle)) v->sample = -1;
    return -1;
}

void Mixer::stop_all() {
    std::lock_guard lock(mutex_);
    for (Voice& v : voices_) v.sample = -1;
}

void Mixer::continue_with(int handle, int sample) {
    std::lock_guard lock(mutex_);
    if (!bank_ || sample < 0 || size_t(sample) >= bank_->fx.size()) return;
    if (Voice* v = voice(handle)) v->next = sample;
}

void Mixer::set_pitch(int handle, int pitch) {
    std::lock_guard lock(mutex_);
    if (Voice* v = voice(handle)) v->pitch = uint32_t(std::max(pitch, 1));
}

void Mixer::set_volume(int handle, int volume) {
    std::lock_guard lock(mutex_);
    if (Voice* v = voice(handle)) v->volume = std::clamp(volume, 0, 0x7fff);
}

void Mixer::set_pan(int handle, int pan) {
    std::lock_guard lock(mutex_);
    if (Voice* v = voice(handle)) {
        v->pan = std::clamp(pan, 0, 0xffff);
        v->use_pan = true;
    }
}

bool Mixer::playing(int handle) const {
    std::lock_guard lock(mutex_);
    return voice(handle) != nullptr;
}

int Mixer::sample_of(int handle) const {
    std::lock_guard lock(mutex_);
    const Voice* v = voice(handle);
    return v ? v->sample : -1;
}

int Mixer::active_voices() const {
    std::lock_guard lock(mutex_);
    return int(std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.sample >= 0; }));
}

// The engine and the effects (outside_) into the mix, as they come through the car's body.
void Mixer::through_body(float* out, int frames, int rate) {
    const float to = inside.load() ? 1.0f : 0.0f, turn = 1.0f - std::exp(-1.0f / (0.06f * float(rate)));
    const float deep = 1.0f - std::exp(-6.2831853f * 140.0f / float(rate));
    constexpr float kHz[3] = {1500.0f, 800.0f, 1500.0f}, kGain[3] = {1.2f, 0.6f, 1.15f};  // (the engine, the effects, the knocks)
    float pole[3];
    for (size_t b = 0; b < 3; ++b) pole[b] = 1.0f - std::exp(-6.2831853f * kHz[b] / float(rate));
    for (int i = 0; i < frames; ++i) {
        inside_now_ += (to - inside_now_) * turn;
        for (size_t b = 0; b < 3; ++b)
            for (size_t c = 0; c < 2; ++c) {
                const float x = outside_[b][size_t(i) * 2 + c];
                float* m = muffle_[b] + c;
                m[0] += (x - m[0]) * pole[b];
                m[2] += (m[0] - m[2]) * pole[b];
                float heard = m[2] * kGain[b];
                if (b == 0) boom_[c] += (x - boom_[c]) * deep, heard += boom_[c] * 0.5f;  // (the cabin hums along with the engine)
                out[size_t(i) * 2 + c] += x + (heard - x) * inside_now_;
            }
    }
    if (to <= 0.0f && inside_now_ < 1e-4f) {
        inside_now_ = 0.0f;
        for (auto& bus : muffle_) std::fill(std::begin(bus), std::end(bus), 0.0f);
        boom_[0] = boom_[1] = 0.0f;
    }
}

void Mixer::mix(float* const master, int frames, int rate) {
    float* out = master;
    std::fill(out, out + size_t(frames) * 2, 0.0f);
    std::lock_guard lock(mutex_);
    if (rate <= 0) return;
    const float sfx_gain = sfx_volume.load() * 0.5f;
    const bool lerp = smooth.load();
    const bool body = inside.load() || inside_now_ > 0.0f;  // (heard through the car's body)
    if (body)
        for (auto& bus : outside_) bus.assign(size_t(frames) * 2, 0.0f);
    if (bank_ && sfx_gain > 0.0f) {
        for (Voice& v : voices_) {
            if (v.sample < 0) continue;
            out = body && v.group == SoundGroup::Engine ? outside_[0].data() : body && v.group == SoundGroup::Effects ? outside_[v.on_body ? 2 : 1].data() : master;
            const float gain = float(v.volume) / 32767.0f * sfx_gain * group_volume[size_t(v.group)].load();
            float gl = gain, gr = gain;
            if (v.use_pan) {
                gl *= std::min(1.0f, float(0x10000 - v.pan) / 32768.0f);
                gr *= std::min(1.0f, float(v.pan) / 32768.0f);
            }
            // 32.32 step: pitch is 16.16 at the driver's 11025 Hz.
            const uint64_t step = (uint64_t(v.pitch) << 16) * uint64_t(kSampleRate) / uint64_t(rate);
            for (int i = 0; i < frames && v.sample >= 0; ++i) {
                const SoundFx& f = bank_->fx[size_t(v.sample)];
                const uint64_t size = f.data.size();
                uint64_t end = size;
                uint64_t loop_from = 0;
                if (v.segment && v.loops_left != 0) {
                    loop_from = uint64_t(std::clamp<int64_t>(f.loop_start, 0, int64_t(size)));
                    end = std::min<uint64_t>(size, loop_from + uint64_t(std::max(f.loop_leng, 0)));
                }
                uint64_t idx = v.pos >> 32;
                if (idx >= end) {
                    // The end of the sample (or of the loop segment).
                    if (v.next >= 0) {
                        const int volume = v.volume, pan = v.pan;
                        const uint32_t pitch = v.pitch;
                        const bool use_pan = v.use_pan;
                        start(v, v.next);
                        v.volume = volume;
                        v.pan = pan;
                        v.pitch = pitch;
                        v.use_pan = use_pan;
                        --i;
                        continue;
                    }
                    if (v.loops_left != 0 && end > loop_from) {
                        if (v.loops_left > 0) --v.loops_left;
                        v.pos -= (end - loop_from) << 32;
                        idx = v.pos >> 32;
                    } else {
                        v.sample = -1;
                        break;
                    }
                }
                float s = (float(f.data[size_t(idx)]) - 128.0f) / 128.0f;
                if (lerp && idx + 1 < size) {
                    const float t = float(uint32_t(v.pos)) / 4294967296.0f;
                    const float s1 = (float(f.data[size_t(idx + 1)]) - 128.0f) / 128.0f;
                    s += (s1 - s) * t;
                }
                out[i * 2] += s * gl;
                out[i * 2 + 1] += s * gr;
                v.pos += step;
                // A sample that will not loop or continue ends with its last byte.
                if ((v.pos >> 32) >= size && v.loops_left == 0 && v.next < 0) v.sample = -1;
            }
        }
    }
    out = master;
    if (body) through_body(out, frames, rate);
    if (music_) {
        const float mg = music_volume.load() * group_volume[size_t(SoundGroup::Music)].load();
        if (mg > 0.0f) music_->mix(out, frames, rate, mg);
    }
    if (ambience_) {
        const float g = sfx_gain * std::clamp(ambience_volume.load(), 0.0f, 1.0f);
        if (g > 0.0f) ambience_->mix(out, frames, rate, g);
    }
    // A soft knee instead of hard clipping when many voices and the music add up.
    for (int i = 0; i < frames * 2; ++i) {
        const float a = std::fabs(out[i]);
        if (a > 0.75f) out[i] = std::copysign(0.75f + 0.25f * std::tanh((a - 0.75f) / 0.25f), out[i]);
    }
}

} // namespace scr
