// SPDX-License-Identifier: MIT
// Plays small AZ10 movies with PCM through both engines the way TouchDesigner
// would, and checks the samples against the file and the picture's playhead.
#include "audio.h"
#include "movie.h"
#include <az10/az10.h>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/intreadwrite.h>
}
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct FakeArray { size_t row, rows; unsigned char *data; };
typedef std::function<double(int64_t, int, int)> Signal;  // sample, channel, track

static std::string make(const char *name, int frames, AVRational fps, int rate, int channels, AVCodecID codec, int tracks, const Signal &f, int64_t length = -1) {
    const std::string path = std::string(name) + ".mov";
    const int w = 64, h = 32, bytes = codec == AV_CODEC_ID_PCM_S16LE || codec == AV_CODEC_ID_PCM_S16BE ? 2 : codec == AV_CODEC_ID_PCM_S24LE || codec == AV_CODEC_ID_PCM_S24BE ? 3 : 4;
    AVFormatContext *o = nullptr;
    CHECK(avformat_alloc_output_context2(&o, nullptr, "mov", path.c_str()) >= 0);
    o->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;
    AVStream *v = avformat_new_stream(o, nullptr);
    v->time_base = av_inv_q(fps);
    v->codecpar->codec_type = AVMEDIA_TYPE_VIDEO, v->codecpar->codec_tag = AZ10_FOURCC, v->codecpar->width = w, v->codecpar->height = h;
    std::vector<AVStream *> as;
    for (int t = 0; t < tracks; ++t) {
        AVStream *a = avformat_new_stream(o, nullptr);
        a->time_base = {1, rate};
        auto *p = a->codecpar;
        p->codec_type = AVMEDIA_TYPE_AUDIO, p->codec_id = codec, p->sample_rate = rate, p->block_align = bytes * channels;
        p->bits_per_coded_sample = p->bits_per_raw_sample = bytes * 8;
        av_channel_layout_default(&p->ch_layout, channels);
        as.push_back(a);
    }
    CHECK(avio_open(&o->pb, path.c_str(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(o, nullptr) >= 0);
    az10_config c; az10_config_init(&c, w, h, AZ10_YUV422); c.backend = AZ10_CPU;
    az10_encoder *e; CHECK(!az10_encoder_create(&c, &e));
    std::vector<uint16_t> y(w * h, 500);
    az10_image im; az10_image_init(&im, w, h, AZ10_YUV422);
    im.plane[0] = im.plane[1] = im.plane[2] = (uint8_t *) y.data(), im.stride[0] = 2 * w, im.stride[1] = im.stride[2] = w;
    az10_packet pk; CHECK(!az10_encode(e, &im, &pk));
    AVPacket *q = av_packet_alloc();
    if (length < 0) length = av_rescale(frames, int64_t(rate) * fps.den, fps.num);
    int64_t at = 0;
    for (int n = 0; n < frames; ++n) {
        CHECK(av_new_packet(q, int(pk.size)) >= 0); std::memcpy(q->data, pk.data, pk.size);
        q->pts = q->dts = n, q->duration = 1, q->flags = AV_PKT_FLAG_KEY, q->stream_index = 0;
        av_packet_rescale_ts(q, av_inv_q(fps), v->time_base);
        CHECK(av_interleaved_write_frame(o, q) >= 0);
        const int64_t end = std::min(length, n + 1 == frames ? length : av_rescale(n + 1, int64_t(rate) * fps.den, fps.num));
        for (int t = 0; t < tracks && end > at; ++t) {
            CHECK(av_new_packet(q, int(end - at) * bytes * channels) >= 0);
            uint8_t *d = q->data;
            for (int64_t i = at; i < end; ++i) for (int ch = 0; ch < channels; ++ch, d += bytes) {
                const double s = f(i, ch, t);
                switch (codec) {
                case AV_CODEC_ID_PCM_S16LE: AV_WL16(d, int(std::lrint(s * 32768))); break;
                case AV_CODEC_ID_PCM_S16BE: AV_WB16(d, int(std::lrint(s * 32768))); break;
                case AV_CODEC_ID_PCM_S24LE: AV_WL24(d, int(std::lrint(s * 8388608))); break;
                case AV_CODEC_ID_PCM_S24BE: AV_WB24(d, int(std::lrint(s * 8388608))); break;
                case AV_CODEC_ID_PCM_S32LE: AV_WL32(d, int(std::llrint(s * 2147483648.))); break;
                default: AV_WL32(d, av_float2int(float(s))); break;
                }
            }
            q->pts = q->dts = at, q->duration = end - at, q->flags = AV_PKT_FLAG_KEY, q->stream_index = 1 + t;
            av_packet_rescale_ts(q, {1, rate}, as[t]->time_base);
            CHECK(av_interleaved_write_frame(o, q) >= 0);
        }
        at = std::max(at, end);
    }
    CHECK(av_write_trailer(o) >= 0);
    avio_closep(&o->pb); avformat_free_context(o); av_packet_free(&q); az10_encoder_destroy(&e);
    return path;
}

struct Rig {
    az_movie *m = az_movie_create();
    az_audio *a = az_audio_create();
    az_params p{};
    az_audio_params ap{0, 48000, 1, 0};
    std::vector<uint8_t> px;
    std::vector<std::vector<float>> got;  // everything played, per channel
    int channels = 0; double rate = 0, due = 0;
    std::string path;
    Rig(const std::string &file) : path(file) { p.file = path.c_str(), p.play = p.loop = p.wait = 1, p.lookahead = 3, p.speed = 1, p.rate = 60, p.delta_frames = 1, p.timeline_frame = 1; }
    ~Rig() { az_movie_destroy(m); az_audio_destroy(a); }
    void cook(int jitter = 0) {
        az_output o; az_movie_update(m, &p, &o);
        const size_t bpp = o.format == 2 ? 4 : 8; px.resize(o.width * o.height * bpp); FakeArray fa{o.width * bpp, o.height, px.data()}; az_movie_copy(m, &fa);
        az_clock c{}; c.size = sizeof c; az_movie_get_clock(m, &c);
        az_audio_prepare(a, &c, &ap, &channels, &rate);
        due += rate * p.delta_frames / p.rate; const int n = int(due) + jitter; due -= n;
        std::vector<std::vector<float>> s(channels, std::vector<float>(n, 9.f)); std::vector<float *> ptr; for (auto &v : s) ptr.push_back(v.data());
        az_audio_render(a, ptr.data(), channels, n);
        if (int(got.size()) != channels) got.assign(channels, {});
        for (int i = 0; i < channels; ++i) got[i].insert(got[i].end(), s[i].begin(), s[i].end());
        p.timeline_frame += p.delta_frames;
    }
    void run(int n) { for (int i = 0; i < n; ++i) cook(); }
    void clear() { for (auto &g : got) g.clear(); }
    az_audio_info info() { az_audio_info i; az_audio_get_info(a, &i); return i; }
    double playhead() { az_clock c{}; c.size = sizeof c; az_movie_get_clock(m, &c); return c.position; }
    void fine() { if (*az_audio_error(a) || *az_audio_warning(a)) std::printf("'%s' '%s'\n", az_audio_error(a), az_audio_warning(a)); CHECK(!*az_audio_error(a) && !*az_audio_warning(a)); }
};
// Largest second difference: small for a clean tone, large at any click.
static double roughness(const std::vector<float> &v, size_t from = 2, size_t to = SIZE_MAX) { double w = 0; for (size_t i = std::max<size_t>(from, 2); i < std::min(to, v.size()); ++i) w = std::max(w, std::fabs(double(v[i]) - 2. * v[i - 1] + v[i - 2])); return w; }

int main() {
    // Each sample's value is its own index, so one wrong sample shows.
    Signal ramp = [](int64_t i, int c, int t) { return double((i * 4 + c + t * 2) % 8000000 - 4000000) / 8388608; };
    auto want = [&](int64_t i, int c, int t) { return i < 0 ? 0.f : float(ramp(i, c, t)); };
    const auto sync = make("a_ramp", 120, {60, 1}, 48000, 2, AV_CODEC_ID_PCM_S24LE, 2, ramp);
    {
        Rig r(sync); r.run(400); r.fine();
        CHECK(r.channels == 2 && r.got[0].size() == 400 * 800);
        for (int c = 0; c < 2; ++c) for (size_t i = 0; i < r.got[c].size(); ++i) CHECK(r.got[c][i] == want(i % 96000, c, 0));
        CHECK(r.info().missed == 0 && r.info().realigned == 0);
        std::puts("normal speed: 320000 samples identical to the file, across 3 loops");
        // Pause, resume, cue, dropped frames: always lands back on the picture.
        auto aligned = [&](const char *what) {
            r.clear(); const double at = r.playhead(); r.cook();
            const double t = r.playhead(); const int64_t first = std::llround(t * 48000); int bad = 0;
            for (int i = 0; i < 800; ++i) bad += r.got[0][i] != want((first + i) % 96000, 0, 0);
            if (bad) std::printf("%s: %d wrong, playhead %.4f -> %.4f, got[0] index %.0f want %lld\n", what, bad, at, t, (r.got[0][0] * 8388608 + 4000000) / 4, (long long) first % 96000);
            CHECK(!bad);
        };
        r.p.play = 0; r.cook(); r.clear(); r.run(5); for (float x : r.got[0]) CHECK(x == 0);
        r.p.play = 1; r.run(3); aligned("resume");
        r.p.cue = 1, r.p.cue_frame = 30; r.run(3); r.clear(); r.run(2); for (float x : r.got[0]) CHECK(x == 0);
        r.p.cue = 0; r.run(2); aligned("cue release");
        az_movie_cue_pulse(r.m); r.run(2); aligned("cue pulse");
        r.p.delta_frames = 3; r.cook(); r.p.delta_frames = 1; const double before = r.info().realigned; r.cook(); aligned("dropped frames"); CHECK(r.info().realigned == before);
        r.p.speed = -1; r.run(3); r.clear(); r.cook();
        for (int i = 1; i < 800; ++i) CHECK(std::fabs((r.got[0][i - 1] - r.got[0][i]) * 8388608 - 4) < .01 || r.got[0][i] > r.got[0][i - 1] + .01);
        r.p.speed = 1; r.run(3); aligned("back to forwards");
        r.p.mode = AZ_MODE_TIMELINE, r.p.cue_frame = 0; r.run(3); aligned("timeline");
        const double keep = r.p.timeline_frame; r.cook(); r.p.timeline_frame = keep + 1; r.cook(); r.p.timeline_frame = keep + 1; r.cook(); r.clear(); r.p.timeline_frame = keep + 1; r.cook(); for (float x : r.got[0]) CHECK(x == 0);
        r.p.mode = AZ_MODE_INDEX; for (int i = 0; i < 20; ++i) r.p.index = 20 + i, r.cook();
        r.p.index = 40; aligned("index");
        r.p.mode = AZ_MODE_SEQUENTIAL; r.ap.track = 1; r.run(6); r.clear(); { r.cook(); const int64_t f = std::llround(r.playhead() * 48000); CHECK(r.got[1][5] == want((f + 5) % 96000, 1, 1)); }
        r.ap.track = 5; r.run(4); CHECK(std::strstr(az_audio_warning(r.a), "only 2")); std::printf("bad track: %s\n", az_audio_warning(r.a));
        std::puts("pause, cue, drops, reverse, timeline, index, tracks: aligned to the sample");
    }
    {   // Every PCM layout the container allows, and other rates.
        const struct { const char *n; AVCodecID id; double tol; int ch; } all[] = {{"a_s16", AV_CODEC_ID_PCM_S16LE, 2e-5, 1}, {"a_s16be", AV_CODEC_ID_PCM_S16BE, 2e-5, 2}, {"a_s24be", AV_CODEC_ID_PCM_S24BE, 0, 6}, {"a_s32", AV_CODEC_ID_PCM_S32LE, 0, 8}, {"a_f32", AV_CODEC_ID_PCM_F32LE, 0, 2}};
        for (auto &k : all) { Rig r(make(k.n, 30, {60, 1}, 48000, k.ch, k.id, 1, ramp)); r.run(30); r.fine(); CHECK(r.channels == k.ch); for (int c = 0; c < k.ch; ++c) for (size_t i = 0; i < 24000; ++i) CHECK(std::fabs(r.got[c][i] - want(i, c, 0)) <= k.tol); }
        std::puts("16, 24, 32 bit and float, 1 to 8 channels: correct");
    }
    const double pi = 3.14159265358979323846;
    {   // Resampling: 44.1 kHz file at 48 kHz, and varispeed, against the true tone.
        Signal tone = [&](int64_t i, int, int) { return .5 * std::sin(2 * pi * 1000 * i / 44100.); };
        const auto f = make("a_44k", 300, {60, 1}, 44100, 2, AV_CODEC_ID_PCM_S24LE, 1, tone);
        for (double speed : {1., .5, 1.7, -1., -.25, .999}) {
            Rig r(f); r.p.speed = speed; r.p.cue_frame = 100; r.run(60); r.fine();
            double worst = 0; const double t0 = 100 / 60.;
            for (size_t i = 200; i < r.got[0].size(); ++i) worst = std::max(worst, std::fabs(r.got[0][i] - .5 * std::sin(2 * pi * 1000 * (t0 + speed * i / 48000.))));
            std::printf("44.1k to 48k at speed %5.3f: worst error %.1f dB\n", speed, 20 * std::log10(worst / .5)); CHECK(worst < 1e-3); CHECK(r.info().realigned == 0);
        }
    }
    {   // Clicks: a tone through every transition stays as smooth as fades allow.
        Signal tone = [&](int64_t i, int, int) { return .5 * std::sin(2 * pi * 500 * i / 48000.); };
        Rig r(make("a_tone", 300, {60, 1}, 48000, 2, AV_CODEC_ID_PCM_S24LE, 1, tone));
        r.run(20); const double clean = roughness(r.got[0], 200); r.clear();
        r.p.play = 0; r.run(3); r.p.play = 1; r.run(5); az_movie_cue_pulse(r.m); r.run(5); r.p.cue_frame = 77; az_movie_cue_pulse(r.m); r.run(5); r.ap.volume = .2; r.run(4); r.ap.volume = 1; r.run(4); r.p.speed = 1.01; r.run(5); r.p.speed = 1; r.run(5); r.ap.offset = .04; r.run(5); r.p.play = 0; r.run(3);
        std::printf("roughness: clean tone %.5f, through all transitions %.5f\n", clean, roughness(r.got[0])); CHECK(roughness(r.got[0]) < 0.02);
    }
    {   // Offset delays the sound by exactly that much.
        Rig r(sync); r.ap.offset = .1; r.run(40); r.clear(); r.cook(); const int64_t f = std::llround(r.playhead() * 48000) - 4800; for (int i = 0; i < 800; ++i) CHECK(r.got[0][i] == want(f + i, 0, 0));
    }
    {   // 59.94 fps with a loop that is not a whole number of samples, for a long time.
        Rig r(make("a_ntsc", 61, {60000, 1001}, 48000, 1, AV_CODEC_ID_PCM_S24LE, 1, ramp)); r.run(20000); r.fine();
        std::printf("59.94 fps, %.0f loops: %.0f realignments, drift %.3f ms\n", 20000 / 60. / (61 * 1001 / 60000.), r.info().realigned, r.info().drift_ms); CHECK(r.info().realigned == 0 && std::fabs(r.info().drift_ms) < .1);
        int breaks = 0; for (size_t i = 1; i < r.got[0].size(); ++i) breaks += std::fabs((r.got[0][i] - r.got[0][i - 1]) * 8388608 - 4) > .01; CHECK(breaks <= 328);
    }
    {   // Uneven slices, 24 fps index counting in whole numbers, slow timelines.
        Rig r(sync); srand(3); for (int i = 0; i < 300; ++i) r.cook(rand() % 21 - 10); CHECK(r.info().realigned == 0);
        Rig q(make("a_24", 48, {24, 1}, 48000, 2, AV_CODEC_ID_PCM_S24LE, 1, ramp)); q.p.mode = AZ_MODE_INDEX; for (int i = 0; i < 400; ++i) q.p.index = (i * 24 / 60) % 48, q.cook();
        std::printf("24 fps whole-number index: %.0f realignments in 400 cooks\n", q.info().realigned); CHECK(q.info().realigned <= 2);
        Rig s(sync); s.p.rate = 30; s.run(60); for (size_t i = 0; i < s.got[0].size(); ++i) CHECK(s.got[0][i] == want(i % 96000, 0, 0));
    }
    {   // No sound, short sound, switching files, TOP gone.
        const auto none = make("a_none", 30, {60, 1}, 48000, 2, AV_CODEC_ID_PCM_S24LE, 0, ramp), shorter = make("a_short", 60, {60, 1}, 48000, 2, AV_CODEC_ID_PCM_S24LE, 1, ramp, 10000);
        Rig r(shorter); r.run(120); r.fine(); for (size_t i = 0; i < r.got[0].size(); ++i) CHECK(r.got[0][i] == (i % 48000 < 10000 ? want(i % 48000, 0, 0) : 0));
        r.p.file = none.c_str(); r.run(4); std::printf("no sound: %s\n", az_audio_warning(r.a)); CHECK(*az_audio_warning(r.a));
        r.p.file = sync.c_str(); r.run(4); r.fine(); r.clear(); r.cook(); CHECK(r.got[0][3] == want(std::llround(r.playhead() * 48000) + 3, 0, 0));
        int ch; double rate; az_audio_prepare(r.a, nullptr, &r.ap, &ch, &rate); std::vector<float> x(800), y(800); float *o[] = {x.data(), y.data()}; az_audio_render(r.a, o, 2, 800); CHECK(x[799] == 0); az_audio_prepare(r.a, nullptr, &r.ap, &ch, &rate); az_audio_render(r.a, o, 2, 800); CHECK(x[0] == 0);
    }
    {   // Real time, nothing waits.
        Rig r(sync); r.p.wait = 0; auto next = std::chrono::steady_clock::now();
        for (int i = 0; i < 300; ++i) { if (i == 150) r.p.file = "a_tone.mov"; r.cook(); std::this_thread::sleep_until(next += std::chrono::microseconds(16667)); }
        std::printf("real time: %.0f missed, %.0f realigned\n", r.info().missed, r.info().realigned); CHECK(r.info().missed == 0);
    }
    std::puts("AUDIO PASSED");
}
