#include "testing.h"

#include "core/animations.h"
#include "core/obstacles.h"
#include "core/archive.h"
#include "core/cd_audio.h"
#include "core/dtr.h"
#include "core/gamedata.h"
#include "core/opponent.h"
#include "core/race_audio.h"
#include "core/sim_clock.h"
#include "core/sound.h"
#include "core/track.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace {

// A bank of synthetic samples: 0 a 100-byte ramp, 1 a looping 10-byte square wave,
// 2 the ramp with a loop segment over bytes 50..59.
scr::SoundBank test_bank() {
    scr::SoundBank b;
    scr::SoundFx ramp;
    ramp.name = "RAMP";
    for (int i = 0; i < 100; ++i) ramp.data.push_back(uint8_t(128 + i));
    scr::SoundFx loop;
    loop.name = "LOOP";
    loop.loop = -1;
    for (int i = 0; i < 10; ++i) loop.data.push_back(i < 5 ? 255 : 0);
    scr::SoundFx seg = ramp;
    seg.name = "SEG";
    seg.loop = 2;
    seg.loop_start = 50;
    seg.loop_leng = 10;
    b.fx = {ramp, loop, seg};
    b.num_base = 3;
    return b;
}

// Frames until the voice ends, mixing at the driver's own rate.
int frames_until_done(scr::Mixer& m, int handle, int limit = 10000) {
    std::vector<float> buf(2);
    for (int i = 0; i < limit; ++i) {
        if (!m.playing(handle)) return i;
        m.mix(buf.data(), 1, scr::kSampleRate);
    }
    return -1;
}

} // namespace

TEST_CASE("sound: SOUND_FX records") {
    const auto fx = scr::parse_sound_fx(
        "SOUND_FX\n*\tname\tvolume\tloop\tloop_start\tloop_leng\tpitch\tpan\n\n"
        "\tsskidfx\tx10004800\td200\td2943\td2970\tx00010000\tx01000000\n"
        "\tsoppmotor\tx10005000\td-1\td0\td0\tx10010000\tx11000000\nEND_LIST\n");
    REQUIRE(fx.size() == 2);
    CHECK(fx[0].name == "skidfx");
    CHECK(fx[0].volume == 0x10004800u);
    CHECK(fx[0].loop == 200);
    CHECK(fx[0].loop_start == 2943);
    CHECK(fx[0].loop_leng == 2970);
    CHECK(fx[1].name == "oppmotor");
    CHECK(fx[1].loop == -1);
    CHECK(fx[1].pitch == 0x10010000u);
    CHECK(fx[1].pan == 0x11000000u);
}

TEST_CASE("sound: the mixer plays samples at their pitch and loops them") {
    const scr::SoundBank bank = test_bank();
    scr::Mixer m;
    m.smooth = false;
    m.set_bank(&bank);
    // One sample per output frame at 11025 Hz, twice as fast at pitch 2.0.
    int h = m.play(0);
    REQUIRE(h >= 0);
    CHECK(m.sample_of(h) == 0);
    CHECK(frames_until_done(m, h) == 100);
    h = m.play(0);
    m.set_pitch(h, 0x20000);
    CHECK(frames_until_done(m, h) == 50);
    // The segment loop: 100 bytes, then bytes 50..59 twice more.
    h = m.play(2);
    CHECK(frames_until_done(m, h) == 120);
    // Forever: still going; a stale handle does nothing once stopped.
    h = m.play(1);
    CHECK(frames_until_done(m, h, 500) == -1);
    CHECK(m.stop(h) == -1);
    CHECK(!m.playing(h));
    const int h2 = m.play(1);
    m.set_volume(h, 0);  // the old handle must not touch the new voice in the same slot
    std::vector<float> buf(2);
    m.mix(buf.data(), 1, scr::kSampleRate);
    CHECK(buf[0] > 0.1f);
    // Pan: hard left silences the right channel.
    m.set_pan(h2, 0);
    m.mix(buf.data(), 1, scr::kSampleRate);
    CHECK(buf[1] == 0.0f);
    CHECK(buf[0] != 0.0f);
    m.stop_all();
    CHECK(m.active_voices() == 0);
    // sfx_play_continue: the loop hands over to the ramp when it wraps.
    h = m.play(1);
    m.continue_with(h, 0);
    for (int i = 0; i < 12; ++i) m.mix(buf.data(), 1, scr::kSampleRate);
    CHECK(m.sample_of(h) == 0);
    // Out of voices.
    m.stop_all();
    for (int i = 0; i < scr::Mixer::kVoices; ++i) CHECK(m.play(1) >= 0);
    CHECK(m.play(1) == -1);
}

TEST_CASE("sound: volume groups scale their voices and leave the others alone") {
    const scr::SoundBank bank = test_bank();
    scr::Mixer m;
    m.smooth = false;
    m.set_bank(&bank);
    std::vector<float> buf(2);
    auto level = [&](scr::SoundGroup g) {
        m.stop_all();
        const int h = m.play(1, g);  // the square wave's first byte: 255
        m.mix(buf.data(), 1, scr::kSampleRate);
        m.stop(h);
        return buf[0];
    };
    const float full = level(scr::SoundGroup::Effects);
    REQUIRE(full > 0.1f);
    m.set_group_volume(scr::SoundGroup::Engine, 0.5f);
    CHECK(std::fabs(level(scr::SoundGroup::Engine) - full * 0.5f) < 1e-6f);
    CHECK(level(scr::SoundGroup::Effects) == full);
    CHECK(level(scr::SoundGroup::Announcer) == full);
    // silent, but it still plays on and ends when it would (the announcer waits for its lines)
    m.set_group_volume(scr::SoundGroup::Announcer, 0.0f);
    CHECK(level(scr::SoundGroup::Announcer) == 0.0f);
    const int h = m.play(0, scr::SoundGroup::Announcer);
    CHECK(frames_until_done(m, h) == 100);
    // sfx_play_continue keeps the group
    m.stop_all();
    const int e = m.play(1, scr::SoundGroup::Announcer);
    m.continue_with(e, 0);
    for (int i = 0; i < 12; ++i) m.mix(buf.data(), 1, scr::kSampleRate);
    CHECK(m.sample_of(e) == 0);
    CHECK(buf[0] == 0.0f);
    m.set_group_volume(scr::SoundGroup::Music, 2.0f);  // clamped to 0..1
    CHECK(m.group_volume[size_t(scr::SoundGroup::Music)].load() == 1.0f);
}

TEST_CASE("sound: from inside the car the engine and the effects are duller, the announcer is not") {
    const scr::SoundBank bank = test_bank();
    const auto loud = [&](scr::SoundGroup group, bool inside, bool on_body = false) {
        scr::Mixer m;
        m.set_bank(&bank);
        m.inside = inside;
        m.play(1, group, on_body);  // (a 1.1 kHz square wave)
        std::vector<float> out(44100 * 2);
        m.mix(out.data(), 44100, 44100);
        double sum = 0;
        for (size_t i = out.size() / 2; i < out.size(); ++i) sum += double(out[i]) * double(out[i]);
        return std::sqrt(sum / double(out.size() / 2));
    };
    const double open = loud(scr::SoundGroup::Effects, false);
    CHECK(open > 0.1);
    CHECK(loud(scr::SoundGroup::Announcer, true) == loud(scr::SoundGroup::Announcer, false));
    CHECK(loud(scr::SoundGroup::Engine, true) < open * 0.9);
    // (what hits the car is carried in by its body: louder than what goes on around it)
    CHECK(loud(scr::SoundGroup::Effects, false, true) == open);
    CHECK(loud(scr::SoundGroup::Effects, true, true) > loud(scr::SoundGroup::Effects, true) * 1.4);
    CHECK(loud(scr::SoundGroup::Effects, true, true) < open * 0.9);
    CHECK(loud(scr::SoundGroup::Effects, true) < loud(scr::SoundGroup::Engine, true));
    // and out of the car again it is the same mix as before
    scr::Mixer a, b;
    for (scr::Mixer* m : {&a, &b}) m->set_bank(&bank), m->play(1);
    std::vector<float> x(44100 * 2), y(44100 * 2);
    a.inside = true;
    a.mix(x.data(), 44100, 44100), b.mix(y.data(), 44100, 44100);
    CHECK(x != y);
    a.inside = false;
    for (int i = 0; i < 2; ++i) a.mix(x.data(), 44100, 44100), b.mix(y.data(), 44100, 44100);
    CHECK(x == y);
    // no click as the view changes: no step from one sample to the next bigger than the sound's own
    const auto steepest = [&](bool switching) {
        scr::Mixer m;
        m.set_bank(&bank);
        m.play(1);
        std::vector<float> all;
        for (int i = 0; i < 100; ++i) {  // (a second, the view changed every tenth of it)
            m.inside = switching && (i / 10) % 2 != 0;
            std::vector<float> part(441 * 2);
            m.mix(part.data(), 441, 44100);
            all.insert(all.end(), part.begin(), part.end());
        }
        float most = 0;
        for (size_t i = 2; i < all.size(); ++i) most = std::max(most, std::fabs(all[i] - all[i - 2]));
        return most;
    };
    CHECK(steepest(true) <= steepest(false) * 1.01f);
}

TEST_CASE("sound: cue sheets of the CD image") {
    const auto dir = std::filesystem::temp_directory_path() / "scr_cd_test";
    std::filesystem::create_directories(dir);
    {
        std::ofstream cue(dir / "T.cue");
        cue << "FILE \"T.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n"
               "  TRACK 02 AUDIO\n    INDEX 01 00:00:10\n";
        std::ofstream bin(dir / "T.bin", std::ios::binary);
        std::vector<char> data(2352 * 20, 0);
        // A full-scale left channel in track 2.
        for (size_t i = 2352 * 10; i + 4 <= data.size(); i += 4) {
            data[i] = static_cast<char>(-1);
            data[i + 1] = 0x7f;
        }
        bin.write(data.data(), std::streamsize(data.size()));
    }
    scr::CdImage cd;
    REQUIRE(cd.open((dir / "T.cue").string()));
    REQUIRE(cd.tracks.size() == 2);
    CHECK(!cd.tracks[0].audio);
    CHECK(cd.tracks[1].audio);
    CHECK(cd.tracks[1].offset == 2352u * 10);
    CHECK(cd.tracks[1].length == 2352u * 10);
    {
        scr::CdAudioPlayer p(cd, 2);
        REQUIRE(p.ok());
        std::vector<float> buf(200, 0.0f);
        p.mix(buf.data(), 100, 44100, 1.0f);
        CHECK(buf[10] > 0.99f);
        CHECK(buf[11] == 0.0f);
    }
    // The Steam/GOG names: SCREAM.DAT is the cue sheet and SCREAM.gog the image, which the cue
    // may still call by another name.
    {
        std::ofstream cue(dir / "SCREAM.DAT");
        cue << "FILE \"SCREAM.BIN\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n"
               "  TRACK 02 AUDIO\n    INDEX 01 00:00:10\n";
    }
    std::filesystem::rename(dir / "T.bin", dir / "SCREAM.gog");
    std::filesystem::remove(dir / "T.cue");
    const auto found = scr::find_cd_cue(dir.string());
    REQUIRE(found.has_value());
    scr::CdImage gog;
    REQUIRE(gog.open(*found));
    CHECK(gog.tracks.size() == 2);
    CHECK(std::filesystem::path(gog.bin_path).filename() == "SCREAM.gog");
    CHECK(scr::cd_track_for_race(0) == 3);
    CHECK(scr::cd_track_for_race(1) == 5);
    CHECK(scr::cd_track_for_race(5) == 6);
    std::filesystem::remove_all(dir);
}

namespace {

// A 16-bit PCM WAV of `frames` frames, every sample `value`.
void write_wav(const std::filesystem::path& p, int rate, int channels, int frames, int16_t value) {
    std::ofstream f(p, std::ios::binary);
    const auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t bytes = uint32_t(frames * channels * 2);
    f.write("RIFF", 4);
    u32(36 + bytes);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(uint16_t(channels));
    u32(uint32_t(rate));
    u32(uint32_t(rate * channels * 2));
    u16(uint16_t(channels * 2));
    u16(16);
    f.write("data", 4);
    u32(bytes);
    for (int i = 0; i < frames * channels; ++i) u16(uint16_t(value));
}

} // namespace

TEST_CASE("sound: ripped CD tracks in a MUSIC folder") {
    // the naming scheme
    CHECK(scr::music_file_track("02 - Title.flac") == 2);
    CHECK(scr::music_file_track("02. Title.mp3") == 2);
    CHECK(scr::music_file_track("2.ogg") == 2);
    CHECK(scr::music_file_track("Track02.mp3") == 2);
    CHECK(scr::music_file_track("track08.cdda.wav") == 8);
    CHECK(scr::music_file_track("Screamer - Track 3.flac") == 3);
    CHECK(scr::music_file_track("Screamer - 05 - Title.mp3") == 5);
    CHECK(scr::music_file_track("Screamer (1995) - 06 - Title.mp3") == 6);
    CHECK(scr::music_file_track("04 Level 3.mp3") == 4);
    CHECK(scr::music_file_track("Title.mp3") == 0);
    CHECK(scr::music_file_track("1995.mp3") == 0);
    CHECK(scr::music_file_track("mp3player.mp3") == 0);

    const auto dir = std::filesystem::temp_directory_path() / "scr_music_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "Music");
    CHECK(scr::find_music_files((dir / "none").string()).empty());
    // Files numbered by CD track (from 2); FLAC beats MP3 for the same track; other files and
    // unnumbered ones are left out.
    write_wav(dir / "Music" / "Track02.wav", 22050, 1, 2000, 16384);
    write_wav(dir / "Music" / "03 - B.flac", 44100, 2, 10, 0);
    write_wav(dir / "Music" / "03 - B.mp3", 44100, 2, 10, 0);
    write_wav(dir / "Music" / "04.txt", 44100, 2, 10, 0);
    write_wav(dir / "Music" / "cover.wav", 44100, 2, 10, 0);
    auto files = scr::find_music_files(dir.string());
    REQUIRE(files.size() == 2);
    CHECK(files[2].filename() == "Track02.wav");
    CHECK(files[3].filename() == "03 - B.flac");
    // Numbered from 1 (the data track left out): moved up to the CD's numbers.
    std::filesystem::rename(dir / "Music" / "Track02.wav", dir / "Music" / "Track01.wav");
    std::filesystem::rename(dir / "Music" / "03 - B.flac", dir / "Music" / "02 - B.flac");
    std::filesystem::remove(dir / "Music" / "03 - B.mp3");
    files = scr::find_music_files(dir.string());
    REQUIRE(files.size() == 2);
    CHECK(files[2].filename() == "Track01.wav");
    CHECK(files[3].filename() == "02 - B.flac");

    // A mono 22 kHz WAV: on both sides, resampled, looping.
    {
        scr::AudioFilePlayer p(files[2]);
        REQUIRE(p.ok());
        CHECK(p.rate() == 22050);
        std::vector<float> buf(2 * 10000, 0.0f);
        p.mix(buf.data(), 10000, 44100, 1.0f);  // 5000 source frames: looped twice and a half
        CHECK(std::abs(buf[2] - 0.5f) < 1e-4f);
        CHECK(std::abs(buf[3] - 0.5f) < 1e-4f);
        CHECK(std::abs(buf[2 * 9999] - 0.5f) < 1e-4f);
        CHECK(p.ok());
    }
    {
        scr::AudioFilePlayer once(files[2], false);
        std::vector<float> buf(2 * 10000, 0.0f);
        once.mix(buf.data(), 10000, 44100, 1.0f);
        CHECK(!once.ok());  // played to the end
        CHECK(buf[2 * 9999] == 0.0f);
    }
    // Not a FLAC file after all: no player.
    CHECK(!scr::AudioFilePlayer(files[3]).ok());

    // With a CD image too: the folder's tracks win, the image fills in the rest.
    {
        std::ofstream cue(dir / "SCREAM.cue");
        cue << "FILE \"SCREAM.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n"
               "  TRACK 02 AUDIO\n    INDEX 01 00:00:10\n  TRACK 03 AUDIO\n    INDEX 01 00:00:20\n"
               "  TRACK 04 AUDIO\n    INDEX 01 00:00:30\n";
        std::ofstream bin(dir / "SCREAM.bin", std::ios::binary);
        std::vector<char> data(2352 * 40, 0);
        bin.write(data.data(), std::streamsize(data.size()));
    }
    scr::CdAudio cd;
    REQUIRE(cd.open(dir.string()));
    REQUIRE(cd.image.has_value());
    CHECK(cd.first_track() == 2);
    CHECK(cd.last_track() == 4);
    CHECK(dynamic_cast<scr::AudioFilePlayer*>(cd.play(2).get()) != nullptr);
    CHECK(dynamic_cast<scr::CdAudioPlayer*>(cd.play(3).get()) != nullptr);  // (its file is broken)
    CHECK(dynamic_cast<scr::CdAudioPlayer*>(cd.play(4).get()) != nullptr);
    CHECK(cd.play(5) == nullptr);
    // The folder alone.
    std::filesystem::remove(dir / "SCREAM.cue");
    REQUIRE(cd.open(dir.string()));
    CHECK(!cd.image);
    CHECK(cd.first_track() == 2);
    CHECK(cd.last_track() == 3);
    CHECK(cd.play(3) == nullptr);
    std::filesystem::remove_all(dir);
    CHECK(!cd.open(dir.string()));
}

TEST_CASE("sound: the game's sample tables") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto gen = scr::resolve_game_file(*dir, "DATA/GEN.DAT");
    auto snd = scr::resolve_game_file(*dir, "DATA/SOUND.DAT");
    auto map = scr::resolve_game_file(*dir, "DATA/MAP1.DAT");
    REQUIRE(gen && snd && map);
    scr::SoundBank bank;
    REQUIRE(bank.load(*gen, *snd, *map, "MAP1"));
    CHECK(bank.num_base == 12);
    CHECK(bank.fx[3].name == "automoto");
    CHECK(bank.fx[12].name == "truck");     // MAP1DAT.DTR
    CHECK(bank.speech_first == 14);
    CHECK(bank.num_speech == 58);           // SPFXBASE 11 + SPFXFULL 47
    CHECK(bank.speech_full);
    CHECK(bank.fx[size_t(bank.speech_first + 2)].name == "three");
    for (const scr::SoundFx& f : bank.fx) CHECK(!f.data.empty());
}

TEST_CASE("sound: a race on MAP1 - engines, countdown and announcer") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto map = scr::resolve_game_file(*dir, "GFX/MAP1H.DAT");
    auto data = scr::resolve_game_file(*dir, "DATA/MAP1.DAT");
    auto gen = scr::resolve_game_file(*dir, "DATA/GEN.DAT");
    auto snd = scr::resolve_game_file(*dir, "DATA/SOUND.DAT");
    REQUIRE(map && data && gen && snd);
    auto track = scr::load_track(*map, "MAP1");
    auto model = scr::load_object(*map, "AUTO00.3DX");
    auto a = scr::Archive::open(*gen);
    auto text = a ? a->read("CARS.DTR") : std::nullopt;
    REQUIRE(track && model && text);
    auto cars = scr::DtrFile(std::string(text->begin(), text->end())).pack_section("CARS_DATA", 0x40, 0x40);
    REQUIRE(cars.has_value());
    const scr::CarSetup setup = scr::car_setup(cars->data(), *model);
    scr::Race race;
    REQUIRE(race.load(*data, "MAP1"));
    race.start(*track, setup, std::vector<scr::CarSetup>(9, setup));
    scr::SoundBank bank;
    REQUIRE(bank.load(*gen, *snd, *data, "MAP1"));
    scr::Mixer mixer;
    mixer.set_bank(&bank);
    scr::RaceAudio audio;
    audio.start(mixer, bank, race, 0, 0);
    CHECK(mixer.active_voices() == 1);  // the player's engine
    {
        // it is the ENGINE volume's, nothing else's
        std::vector<float> b(2 * 441);
        auto loud = [&] {
            mixer.mix(b.data(), 441, 22050);
            float m = 0;
            for (float v : b) m = std::max(m, std::fabs(v));
            return m;
        };
        CHECK(loud() > 0.0f);
        mixer.set_group_volume(scr::SoundGroup::Announcer, 0.0f);
        mixer.set_group_volume(scr::SoundGroup::Effects, 0.0f);
        mixer.set_group_volume(scr::SoundGroup::Music, 0.0f);
        CHECK(loud() > 0.0f);
        mixer.set_group_volume(scr::SoundGroup::Engine, 0.0f);
        CHECK(loud() == 0.0f);
        CHECK(mixer.active_voices() == 1);  // still running
        for (int g = 0; g < scr::kSoundGroups; ++g) mixer.set_group_volume(scr::SoundGroup(g), 1.0f);
    }
    scr::SimClock clock;
    scr::CarInput in;
    in.accel = 1023;
    std::vector<float> buf(2 * 441);
    std::vector<int> heard;  // speech samples that started
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            clock.add_ticks(2);
            clock.begin_frame();
            race.update(*track, in, clock.frame_time(), clock.pow_table_row());
            audio.update(race, clock.frame_time());
            if (audio.speech_handle() >= 0) {
                const int s = mixer.sample_of(audio.speech_handle());
                if (s >= 0 && (heard.empty() || heard.back() != s)) heard.push_back(s);
            }
            mixer.mix(buf.data(), 441, 22050);  // 1/50 s
        }
    };
    run(1);
    // "three" straight away, the engine, and three CPU engines (the nearest).
    CHECK(mixer.active_voices() == 1 + 1 + 3);
    // "three" is the ANNOUNCER volume's (the CPU engines EFFECTS')
    mixer.set_group_volume(scr::SoundGroup::Engine, 0.0f);
    mixer.set_group_volume(scr::SoundGroup::Effects, 0.0f);
    {
        std::vector<float> b(2 * 2205);  // 0.1 s of "three"
        mixer.mix(b.data(), 2205, 22050);
        float m = 0;
        for (float v : b) m = std::max(m, std::fabs(v));
        CHECK(m > 0.01f);
        mixer.set_group_volume(scr::SoundGroup::Announcer, 0.0f);
        mixer.mix(b.data(), 2205, 22050);
        m = 0;
        for (float v : b) m = std::max(m, std::fabs(v));
        CHECK(m == 0.0f);
    }
    for (int g = 0; g < scr::kSoundGroups; ++g) mixer.set_group_volume(scr::SoundGroup(g), 1.0f);
    run(400);  // past "go"
    CHECK(race.started);
    run(300);
    CHECK(mixer.active_voices() >= 4);
    for (float v : buf) CHECK(std::fabs(v) <= 1.0f);
}

TEST_CASE("animations: the moving scenery of MAP1 follows its splines") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto data = scr::resolve_game_file(*dir, "DATA/MAP1.DAT");
    REQUIRE(data.has_value());
    scr::TrackAnimations anims;
    REQUIRE(anims.load(*data, "MAP1"));
    REQUIRE(anims.list.size() == 5);
    CHECK(anims.list[0].name == "awtruck");
    CHECK(anims.list[4].name == "ajet");
    CHECK(anims.list[4].sound_fx == 1);  // "airplane", after the base table
    anims.start(0.02f);
    CHECK(anims.list[4].y == 9000);
    // Every frame each one moves about speed * frame time along its line (listener close to all).
    for (int f = 0; f < 500; ++f) {
        std::vector<std::array<int, 2>> before;
        for (const auto& a : anims.list) before.push_back({a.x, a.z});
        anims.update(anims.list[0].x, anims.list[0].z, 0.02f);
        const auto& a = anims.list[0];
        const double moved = std::hypot(double(a.x - before[0][0]), double(a.z - before[0][1]));
        CHECK(moved > 16000 * 0.02 * 0.7);
        CHECK(moved < 16000 * 0.02 * 2.0);  // a knot can add a jump, as in the original
        CHECK(a.yaw >= 0.0f);
        CHECK(a.yaw < 6.2832f);
    }
}

TEST_CASE("obstacles: MAP1's cones, barriers and slalom gates") {
    auto dir = scr::find_game_dir();
    if (!dir) SKIP("original game data not present");
    auto data = scr::resolve_game_file(*dir, "DATA/MAP1.DAT");
    auto gfx = scr::resolve_game_file(*dir, "GFX/MAP1H.DAT");
    REQUIRE(data && gfx);
    auto track = scr::load_track(*gfx, "MAP1");
    REQUIRE(track.has_value());
    scr::Obstacles ost;
    REQUIRE(ost.load(*data, *gfx, "MAP1", "OST", *track));
    CHECK(ost.list.size() == 45);
    scr::Obstacles cng;
    REQUIRE(cng.load(*data, *gfx, "MAP1", "CNG", *track));
    CHECK(cng.list.size() == 36);
    CHECK(cng.list[0].x == 930);
    CHECK(cng.list[0].z == 44477);
    // A car driving into the first cone knocks it over and sends it flying
    scr::Car car;
    car.reset(scr::CarSetup{}, *track, 930, 44000);
    car.collision_radius = 300;
    car.pos_x = 930;
    car.pos_z = 44477 + 200;
    car.pos_y = cng.list[0].y;
    car.yaw = 0;
    car.speed = 8000;
    CHECK(cng.collide(car) == 1);
    CHECK(cng.hits == 1);
    CHECK(cng.list[0].hit);
    const int y0 = cng.list[0].y;
    cng.update(*track, 0.02f);
    CHECK(cng.list[0].y > y0);
    CHECK(cng.collide(car) == 0);  // counted once
    scr::Race race;
    REQUIRE(race.load(*data, "MAP1"));
    REQUIRE(race.loads_gates(*data, "MAP1"));
    CHECK(race.gates.size() == 14);
    CHECK(race.gates[0].x == 900);
}

TEST_CASE("sound: a lead line that waited too long is dropped") {
    // Synthetic announcer: every SPFX sample is a short blip, except "checkpoint" (8), which
    // talks for 8 s and holds up the queue.
    scr::SoundBank bank;
    bank.num_base = 1;
    bank.fx.resize(1 + 58);
    for (scr::SoundFx& f : bank.fx) f.data.assign(110, 128);  // 0.01 s
    bank.fx[1 + 8].data.assign(size_t(scr::kSampleRate) * 8, 128);
    bank.speech_first = 1;
    bank.num_speech = 58;
    bank.speech_full = false;  // variant 0 only: "lead" is 31, "lost lead" 34
    auto heard_lead = [&](bool drop) {
        scr::Mixer mixer;
        mixer.set_bank(&bank);
        scr::Race race;
        race.started = true;
        race.time_left = 1000.0f;
        race.player.speed = 5000.0f;
        race.player_position = 1;
        scr::RaceAudio audio;
        audio.start(mixer, bank, race, 0, 0);
        audio.drop_stale_speech = drop;
        std::vector<float> buf(2 * 441);
        std::vector<int> heard;
        for (int f = 0; f < 50 * 14; ++f) {
            race.speech_cues.clear();
            if (f == 0) race.speech_cues.push_back({4, 0, 0.0f});  // the long line starts at once
            race.player_position = f < 50 * 6 ? 1 : 2;              // 6 s in the lead, then passed
            audio.update(race, 0.02f);
            const int s = mixer.sample_of(audio.speech_handle()) - bank.speech_first;
            if (s >= 0 && (heard.empty() || heard.back() != s)) heard.push_back(s);
            mixer.mix(buf.data(), 441, 22050);
        }
        return heard;
    };
    // The original: "in the lead" after the checkpoint line, 8 s in, when 2nd already.
    const std::vector<int> original = heard_lead(false);
    REQUIRE(original.size() >= 2);
    CHECK(original[0] == 8);
    CHECK(original[1] == 31);
    // Ours: dropped. "lost the lead" (queued 5 s after being passed, 11 s in) still comes.
    const std::vector<int> ours = heard_lead(true);
    REQUIRE(ours.size() == 2);
    CHECK(ours[0] == 8);
    CHECK(ours[1] == 34);
}
