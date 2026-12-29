// SPDX-License-Identifier: MIT
// Writes small AZ10 movies, plays them through the engine and compares every
// pixel with the SDK's CPU decoder and a double precision colour conversion.
#include "movie.h"
#include <az10/az10.h>
extern "C" {
#include <libavformat/avformat.h>
}
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <thread>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct FakeArray { size_t row, rows; unsigned char *data; };

struct Spec { const char *name; int w, h; unsigned grid; int profile; bool alpha; int range, matrix, loc; int fps_num, fps_den; int frames; int detail = 0; };
struct Movie { Spec s; std::string path; std::vector<std::vector<uint8_t>> packets; };

static Movie make(const Spec &s) {
    Movie m{s, std::string(s.name) + ".mov", {}};
    const int cw = s.grid >= 2 ? (s.w + 1) / 2 : s.w, ch = s.grid == 3 ? (s.h + 1) / 2 : s.h;
    az10_config c;
    az10_config_init(&c, s.w, s.h, s.grid);
    c.profile = s.profile;
    c.backend = AZ10_CPU;
    c.quality = 4;
    c.index = AZ10_INDEX_4;
    az10_encoder *e = nullptr;
    CHECK(!az10_encoder_create(&c, &e));
    AVFormatContext *f = nullptr;
    CHECK(avformat_alloc_output_context2(&f, nullptr, "mov", m.path.c_str()) >= 0);
    f->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL;
    AVStream *st = avformat_new_stream(f, nullptr);
    st->time_base = {s.fps_den, s.fps_num};
    st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    st->codecpar->codec_tag = AZ10_FOURCC;
    st->codecpar->width = s.w;
    st->codecpar->height = s.h;
    st->codecpar->bits_per_coded_sample = 30;
    CHECK(avio_open(&f->pb, m.path.c_str(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(f, nullptr) >= 0);
    std::vector<uint16_t> a(s.w * s.h), b(cw * ch), d(cw * ch), k(s.w * s.h);
    for (int n = 0; n < s.frames; ++n) {
        // A moving gradient, a bright marker whose column is the frame number.
        for (int y = 0; y < s.h; ++y) for (int x = 0; x < s.w; ++x) {
            int v = 200 + (x * 3 + y * 2 + n * 11) % 600;
            // Detail makes the encoder pick GPU2. 2 alternates, as real clips can.
            if (s.detail == 1 || (s.detail == 2 && n % 2)) v += int((x * 7919u + y * 104729u + n * 31u) * 2654435761u >> 25) - 64;
            if (y < 16) v = (x / 16) % s.frames == n ? 900 : 80;
            a[y * s.w + x] = uint16_t(v);
            k[y * s.w + x] = uint16_t(std::clamp((x + n * 9) * 1023 / s.w, 0, 1023));
        }
        for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) {
            b[y * cw + x] = uint16_t(300 + (x * 5 + n * 7) % 400);
            d[y * cw + x] = uint16_t(300 + (y * 5 + n * 3) % 400);
        }
        az10_image im;
        az10_image_init(&im, s.w, s.h, s.grid);
        im.plane[0] = (uint8_t *) a.data(), im.plane[1] = (uint8_t *) b.data(), im.plane[2] = (uint8_t *) d.data();
        im.stride[0] = s.w * 2, im.stride[1] = im.stride[2] = cw * 2;
        im.range = uint8_t(s.range), im.matrix = uint8_t(s.matrix), im.chroma_location = uint8_t(s.loc);
        az10_packet p;
        const int r = s.alpha ? az10_encode_alpha(e, &im, (uint8_t *) k.data(), s.w * 2, &p) : az10_encode(e, &im, &p);
        if (r) std::fprintf(stderr, "%s: %s\n", s.name, az10_error(r));
        CHECK(!r);
        m.packets.emplace_back(p.data, p.data + p.size);
        AVPacket *q = av_packet_alloc();
        CHECK(av_new_packet(q, int(p.size)) >= 0);
        std::memcpy(q->data, p.data, p.size);
        q->pts = q->dts = n, q->duration = 1, q->flags = AV_PKT_FLAG_KEY;
        av_packet_rescale_ts(q, {s.fps_den, s.fps_num}, st->time_base);
        CHECK(av_interleaved_write_frame(f, q) >= 0);
        av_packet_free(&q);
    }
    CHECK(av_write_trailer(f) >= 0);
    avio_closep(&f->pb);
    avformat_free_context(f);
    az10_encoder_destroy(&e);
    return m;
}

// Expected RGBA, top row first, straight or premultiplied, unclamped.
static std::vector<double> expected(const Movie &m, int n, bool premultiply) {
    const Spec &s = m.s;
    az10_decoder *d = nullptr;
    CHECK(!az10_decoder_create(s.w, s.h, &d));
    az10_image im;
    const uint8_t *alpha = nullptr;
    int32_t as = 0;
    CHECK(!az10_decode_alpha(d, m.packets[n].data(), m.packets[n].size(), &im, &alpha, &as));
    const int cw = s.grid >= 2 ? (s.w + 1) / 2 : s.w, ch = s.grid == 3 ? (s.h + 1) / 2 : s.h;
    auto at = [&](int p, int x, int y) { return double(((const uint16_t *) (im.plane[p] + y * im.stride[p]))[x]); };
    double kr = .2126, kb = .0722;
    if (s.matrix == 9) kr = .2627, kb = .0593;
    if (s.matrix == 5 || s.matrix == 6) kr = .299, kb = .114;
    const double kg = 1 - kr - kb;
    std::vector<double> out(size_t(s.w) * s.h * 4);
    for (int y = 0; y < s.h; ++y) for (int x = 0; x < s.w; ++x) {
        double r, g, b;
        if (s.grid == AZ10_RGB) r = at(0, x, y) / 1023, g = at(1, x, y) / 1023, b = at(2, x, y) / 1023;
        else {
            // Chroma position of this luma pixel, in chroma pixels.
            double cx = x, cy = y;
            if (s.grid >= 2) cx = s.loc == 2 ? (x - .5) / 2 : x / 2.;
            if (s.grid == 3) cy = s.loc == 3 ? y / 2. : (y - .5) / 2;
            auto lerp = [&](int p) {
                const int x0 = int(std::floor(cx)), y0 = int(std::floor(cy));
                const double fx = cx - x0, fy = cy - y0;
                auto c = [&](int i, int j) { return at(p, std::clamp(i, 0, cw - 1), std::clamp(j, 0, ch - 1)); };
                return (c(x0, y0) * (1 - fx) + c(x0 + 1, y0) * fx) * (1 - fy) + (c(x0, y0 + 1) * (1 - fx) + c(x0 + 1, y0 + 1) * fx) * fy;
            };
            const bool full = s.range == 2;
            const double Y = full ? at(0, x, y) / 1023 : (at(0, x, y) - 64) / 876;
            const double U = (lerp(1) - 512) / (full ? 1023 : 896), V = (lerp(2) - 512) / (full ? 1023 : 896);
            r = Y + 2 * (1 - kr) * V, b = Y + 2 * (1 - kb) * U, g = (Y - kr * r - kb * b) / kg;
        }
        const double a = alpha ? ((const uint16_t *) (alpha + y * as))[x] / 1023. : 1;
        const double k = premultiply ? a : 1;
        double *q = &out[(size_t(y) * s.w + x) * 4];
        q[0] = r * k, q[1] = g * k, q[2] = b * k, q[3] = a;
    }
    az10_decoder_destroy(&d);
    return out;
}

static float half(uint16_t h) {
    const int e = h >> 10 & 31, f = h & 1023;
    const float v = e ? std::ldexp(1.f + f / 1024.f, e - 15) : std::ldexp(float(f), -24);
    return h >> 15 ? -v : v;
}

struct Player {
    az_movie *m = az_movie_create();
    az_params p{};
    az_output o{};
    std::vector<uint8_t> pixels;
    Player(const char *file) {
        p.file = file, p.play = 1, p.loop = 1, p.premultiply = 1, p.flip = 1, p.lookahead = 3, p.wait = 1;
        p.speed = 1, p.rate = 60, p.delta_frames = 1, p.timeline_frame = 1;
    }
    ~Player() { az_movie_destroy(m); }
    void cook() {
        az_movie_update(m, &p, &o);
        const size_t bpp = o.format == AZ_FMT_BGRA8 ? 4 : 8;
        pixels.assign(size_t(o.width) * o.height * bpp, 0xcd);
        FakeArray a{o.width * bpp, o.height, pixels.data()};
        az_movie_copy(m, &a);
        p.timeline_frame += p.delta_frames;
    }
    int frame() { az_info i; az_movie_get_info(m, &i); return int(i.frame); }
    void fine() {
        if (*az_movie_error(m) || *az_movie_warning(m)) std::fprintf(stderr, "error '%s' warning '%s'\n", az_movie_error(m), az_movie_warning(m));
        CHECK(!*az_movie_error(m) && !*az_movie_warning(m));
    }
};

static double compare(const Player &q, const Movie &m, int n) {
    const auto want = expected(m, n, q.p.premultiply);
    double worst = 0;
    CHECK(int(q.o.width) == m.s.w && int(q.o.height) == m.s.h);
    for (int y = 0; y < m.s.h; ++y) {
        const int row = q.p.flip ? m.s.h - 1 - y : y;
        for (int x = 0; x < m.s.w; ++x) for (int c = 0; c < 4; ++c) {
            const size_t i = (size_t(row) * m.s.w + x) * 4;
            double got, w = want[(size_t(y) * m.s.w + x) * 4 + c];
            if (q.o.format == AZ_FMT_RGBA16F) got = half(((const uint16_t *) q.pixels.data())[i + c]);
            else {
                got = q.o.format == AZ_FMT_RGBA16 ? ((const uint16_t *) q.pixels.data())[i + c] / 65535. : q.pixels[i + (c < 3 ? 2 - c : 3)] / 255.;
                w = std::clamp(w, 0., 1.);
            }
            worst = std::max(worst, std::fabs(got - w));
        }
    }
    return worst;
}

int main() {
    const Spec specs[] = {
        {"v4_422", 640, 360, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 20},
        {"v4_422_odd", 1283, 357, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 9, 3, 60, 1, 6},
        {"v4_444_full", 500, 300, AZ10_YUV444, AZ10_V4_GPU2, false, 2, 1, 1, 60, 1, 5},
        {"v4_420_left", 641, 363, AZ10_YUV420, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 5},
        {"v4_420_topleft", 640, 360, AZ10_YUV420, AZ10_V4_GPU1, false, 1, 9, 3, 60, 1, 5},
        {"v4_420_center", 640, 360, AZ10_YUV420, AZ10_V4_ZSTD, false, 1, 6, 2, 60, 1, 5},
        {"v4_rgb", 640, 360, AZ10_RGB, AZ10_V4_GPU2, false, 2, 0, 0, 60, 1, 5},
        {"v3_422", 640, 360, AZ10_YUV422, AZ10_V3, false, 1, 1, 1, 60, 1, 5},
        {"v5_422", 730, 411, AZ10_YUV422, AZ10_V4_GPU2, true, 1, 1, 1, 60, 1, 5},
        {"v5_444", 640, 368, AZ10_YUV444, AZ10_V4_GPU2, true, 1, 1, 1, 60, 1, 5},
        {"wide_7680x1080", 7680, 1080, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 3},
        {"tall_1080x5120", 1080, 5120, AZ10_YUV444, AZ10_V4_GPU2, true, 1, 1, 1, 60, 1, 2},
        {"ntsc", 320, 180, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 60000, 1001, 60},
        {"v5_422_1080", 1920, 1080, AZ10_YUV422, AZ10_V4_GPU2, true, 1, 1, 1, 60, 1, 3},
        {"v4_422_centre", 640, 360, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 9, 2, 60, 1, 5},
        {"v4_444_2020", 640, 360, AZ10_YUV444, AZ10_V4_GPU2, false, 2, 9, 1, 60, 1, 5},
        {"g2_422", 640, 360, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 6, 1},
        {"g2_422_odd", 1283, 357, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 9, 2, 60, 1, 4, 1},
        {"g2_444", 1000, 500, AZ10_YUV444, AZ10_V4_GPU2, false, 2, 1, 1, 60, 1, 4, 1},
        {"g2_422_mixed", 960, 540, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 6, 2},
        {"g2_420", 640, 360, AZ10_YUV420, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 4, 1},
        {"g2_alpha422", 1920, 1080, AZ10_YUV422, AZ10_V4_GPU2, true, 1, 1, 1, 60, 1, 3, 1},
        {"g2_alpha444", 730, 411, AZ10_YUV444, AZ10_V4_GPU2, true, 1, 1, 1, 60, 1, 4, 2},
        {"g2_wide", 7680, 1080, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 60, 1, 2, 1},
        {"p30", 320, 180, AZ10_YUV422, AZ10_V4_GPU2, false, 1, 1, 1, 30, 1, 20},
    };
    std::vector<Movie> movies;
    int gpu2 = 0, gpu1 = 0;
    for (auto &s : specs) {
        movies.push_back(make(s));
        int here = 0;
        for (auto &p : movies.back().packets) here += std::search(p.begin(), p.begin() + 256, "GPU2", "GPU2" + 4) != p.begin() + 256;
        gpu2 += here, gpu1 += s.frames - here;
        if (s.detail) CHECK(here == (s.detail == 1 ? s.frames : s.frames / 2));
    }
    std::printf("%d GPU2 pictures, %d others\n", gpu2, gpu1);

    for (auto &m : movies) {
        for (int format = 0; format < 3; ++format) {
            Player q(m.path.c_str());
            q.p.format = format;
            q.p.flip = format != 1;
            q.p.premultiply = format != 2;
            double worst = 0;
            for (int i = 0; i < std::min(m.s.frames, 5) + 1; ++i) {
                q.p.speed = 60. * m.s.fps_den / m.s.fps_num;  // one picture per cook
                q.cook();
                q.fine();
                CHECK(q.frame() == i % m.s.frames);
                worst = std::max(worst, compare(q, m, i % m.s.frames));
            }
            const double limit = format == 0 ? 3e-4 : format == 1 ? 1.2e-3 : 2.3e-3;
            const bool planar = std::strstr(az_movie_summary(q.m), "straight to the texture");
            if (planar != (m.s.grid == 1 || m.s.grid == 2)) std::printf("%s %d: %s %s\n", m.s.name, format, az_movie_summary(q.m), az_movie_notes(q.m));
            CHECK(planar == (m.s.grid == 1 || m.s.grid == 2));
            if (m.s.detail && planar) { az_info in; az_movie_get_info(q.m, &in); CHECK(in.direct_pictures >= (m.s.detail == 1 ? m.s.frames : m.s.frames / 2)); }
            std::printf("%-16s %-6s %-6s worst error %.6f\n", m.s.name, format == 0 ? "16-bit" : format == 1 ? "float" : "8-bit", planar ? "planes" : "", worst);
            CHECK(worst < limit);
        }
    }

    {   // Playhead: speed, reverse, loop, hold, cue, index, frame rates.
        Player q("v4_422.mov");
        std::vector<int> got;
        auto run = [&](int n) { got.clear(); for (int i = 0; i < n; ++i) { q.cook(); q.fine(); got.push_back(q.frame()); CHECK(compare(q, movies[0], q.frame()) < 3e-4); } };
        run(4); CHECK((got == std::vector<int>{0, 1, 2, 3}));
        q.p.speed = -2; run(3); CHECK((got == std::vector<int>{1, 19, 17}));
        q.p.speed = .5; run(4); CHECK((got == std::vector<int>{17, 18, 18, 19}));
        q.p.play = 0; run(3); CHECK((got == std::vector<int>{19, 19, 19}));
        q.p.play = 1, q.p.speed = 1, q.p.loop = 0; run(3); CHECK((got == std::vector<int>{19, 19, 19}));
        q.p.loop = 1, q.p.cue = 1, q.p.cue_frame = 7; run(2); CHECK((got == std::vector<int>{7, 7}));
        q.p.cue = 0; run(3); CHECK((got == std::vector<int>{8, 9, 10}));
        az_movie_cue_pulse(q.m); run(2); CHECK((got == std::vector<int>{7, 8}));
        q.p.delta_frames = 3; run(2); CHECK((got == std::vector<int>{11, 14}));  // timeline skipped
        q.p.delta_frames = 1, q.p.mode = AZ_MODE_INDEX;
        for (double i : {3., 15., 4., -1., 25.}) { q.p.index = i; run(1); CHECK(got[0] == (int(i) + 20) % 20); }
        q.p.mode = AZ_MODE_TIMELINE, q.p.cue_frame = 0, q.p.timeline_frame = 5; run(2); CHECK((got == std::vector<int>{4, 5}));
        q.p.mode = AZ_MODE_SEQUENTIAL;
        q.p.file = "p30.mov"; run(0);
        std::vector<int> f; for (int i = 0; i < 6; ++i) { q.cook(); q.fine(); f.push_back(q.frame()); }
        CHECK((f == std::vector<int>{0, 0, 1, 1, 2, 2}));
        q.p.file = "ntsc.mov"; int repeats = 0, last = -1;
        for (int i = 0; i < 1001; ++i) { q.cook(); q.fine(); repeats += q.frame() == last; last = q.frame(); }
        std::printf("59.94 in a 60 timeline: %d repeats in 1001 cooks\n", repeats);
        CHECK(repeats == 1);
    }
    {   // Errors and recovery.
        Player q("missing.mov");
        q.cook(); CHECK(*az_movie_error(q.m)); std::printf("missing file: %s\n", az_movie_error(q.m));
        CHECK(q.o.width == 8);
        FILE *f = std::fopen("junk.mov", "wb"); std::fputs("not a movie", f); std::fclose(f);
        q.p.file = "junk.mov"; q.cook(); CHECK(*az_movie_error(q.m)); std::printf("junk file: %s\n", az_movie_error(q.m));
        q.p.file = "v5_422.mov"; q.cook(); q.fine(); CHECK(q.o.width == 730);
        q.p.file = ""; q.p.format = 2; q.cook(); q.fine(); CHECK(q.o.width == 8 && q.o.format == 2 && !q.pixels[0]); q.p.format = 0;
        // A picture damaged in the middle of the file must not stop playback.
        std::system("cp v4_422.mov damaged.mov");
        f = std::fopen("damaged.mov", "r+b");
        std::fseek(f, 0, SEEK_END); std::vector<uint8_t> all(std::ftell(f)); std::rewind(f);
        CHECK(std::fread(all.data(), 1, all.size(), f) == all.size());
        auto &pk = movies[0].packets[3];
        auto it = std::search(all.begin(), all.end(), pk.begin(), pk.end()); CHECK(it != all.end());
        std::fseek(f, long(it - all.begin()) + 32, SEEK_SET); for (int i = 0; i < 64; ++i) std::fputc(255, f); std::fclose(f);
        q.p.file = "damaged.mov";
        for (int i = 0; i < 6; ++i) { q.cook(); CHECK(!*az_movie_error(q.m)); if (i == 3) { std::printf("damaged picture: %s\n", az_movie_warning(q.m)); CHECK(*az_movie_warning(q.m)); } }
        CHECK(q.frame() == 5);
    }
    {   // CUDA refuses shared memory: fall back to system memory and keep playing.
        setenv("FAKE_CUDA_REFUSE", "1", 1);
        Player q("v5_444.mov");
        q.cook(); CHECK(*az_movie_error(q.m));
        q.cook(); CHECK(!*az_movie_error(q.m)); std::printf("fallback: %s\n", az_movie_warning(q.m));
        CHECK(compare(q, movies[9], q.frame()) < 3e-4);
        unsetenv("FAKE_CUDA_REFUSE");
    }
    {   // CUDA cannot load the conversion: copy finished pictures instead.
        setenv("FAKE_CUDA_NO_KERNEL", "1", 1);
        Player q("v4_422.mov");
        q.cook(); q.cook(); q.fine();
        CHECK(std::strstr(az_movie_summary(q.m), "shared on the GPU"));
        CHECK(compare(q, movies[0], q.frame()) < 3e-4);
        unsetenv("FAKE_CUDA_NO_KERNEL");
        std::puts("without the kernel: finished pictures");
    }
    {   // Unblocked real time cooks, changing files and options on the way.
        Player q("v4_422.mov"); q.p.wait = 0;
        int late = 0, shown = 0;
        auto next = std::chrono::steady_clock::now();
        const char *files[] = {"v4_422.mov", "v5_422.mov", "v4_rgb.mov"};
        for (int i = 0; i < 300; ++i) {
            if (i % 100 == 0) q.p.file = files[i / 100];
            if (i % 100 == 50) q.p.format = (q.p.format + 1) % 3;
            q.cook(); CHECK(!*az_movie_error(q.m));
            az_info in; az_movie_get_info(q.m, &in); late = int(in.dropped), shown += in.open;
            std::this_thread::sleep_until(next += std::chrono::microseconds(16667));
        }
        std::printf("real time on a software GPU: %d of 300 cooks had a movie, %d late since the last file change\n", shown, late);
        CHECK(shown > 200);
    }
    {   // The timing readout tells skipped cooks from late pictures.
        setenv("AZ10TD_LOG", "perf.csv", 1);
        { Player q("v4_422.mov"); q.p.log = 1; q.p.wait = 1; auto next = std::chrono::steady_clock::now();
        for (int i = 0; i < 140; ++i) { q.p.delta_frames = i == 70 ? 4 : 1; if (i == 70) next += std::chrono::milliseconds(50); std::this_thread::sleep_until(next += std::chrono::microseconds(16667)); q.cook(); q.fine(); }
        az_info in; az_movie_get_info(q.m, &in); std::printf("%s\n", az_movie_summary(q.m));
        CHECK(in.td_skipped == 3 && in.recent_late == 0 && in.longest_gap > 50 && in.longest_gap < 3000 && in.node_ms > 0); }
        FILE *f = std::fopen("perf.csv", "r"); CHECK(f); char line[400]; int lines = 0; while (std::fgets(line, sizeof line, f)) ++lines, std::fputs(line, stdout); std::fclose(f); CHECK(lines >= 2);
    }
    {   // Rapid switching, option changes and closing while a clip is still opening.
        unsigned r = 7;
        auto next = [&] { return r = r * 1103515245 + 12345, r >> 16 & 0x7fff; };
        for (int round = 0; round < 12; ++round) {
            Player q(movies[next() % 10].path.c_str());
            q.p.wait = 0;
            for (int i = int(next() % 40); i >= 0; --i) {
                switch (next() % 9) {
                case 0: q.p.file = movies[next() % movies.size()].path.c_str(); break;
                case 1: q.p.format = int(next() % 3); break;
                case 2: q.p.lookahead = 1 + int(next() % 6); break;
                case 3: q.p.speed = int(next() % 9) - 4; break;
                case 4: az_movie_reload(q.m); break;
                case 5: q.p.file = next() % 2 ? "" : "missing.mov"; break;
                case 6: q.p.mode = int(next() % 3); break;
                }
                q.cook();
                if (next() % 3 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(next() % 20));
            }
        }
        std::puts("rapid switching survived");
    }
    {   // A jump shows its picture in the same cook when the decoder is quick enough.
        Player q("v4_422.mov"); q.p.mode = AZ_MODE_INDEX; q.p.index = 0; q.cook(); q.fine();
        q.p.wait = 0; int same = 0, tries = 0; double longest = 0;
        for (int i : {12, 2, 18, 5, 15, 1, 11, 0, 19, 9}) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            q.p.index = i; const auto t = std::chrono::steady_clock::now(); q.cook();
            longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
            ++tries, same += q.frame() == i;
        }
        std::printf("jumps: %d of %d in the same cook, longest cook %.1f ms\n", same, tries, longest);
    }
    {   // Several players at once share one device.
        std::vector<std::unique_ptr<Player>> many;
        for (int i = 0; i < 6; ++i) many.push_back(std::make_unique<Player>(movies[i].path.c_str()));
        for (int n = 0; n < 5; ++n) for (int i = 0; i < 6; ++i) { many[i]->cook(); many[i]->fine(); CHECK(compare(*many[i], movies[i], n) < 3e-4); }
        // CUDA must map each picture alone. Mapping the shared block around it
        // once per picture ran an 8 GB card out of memory at four 4K layers.
        auto mapped = (long long (*)()) dlsym(dlopen("libcuda.so.1", RTLD_NOW), "fakeMappedBytes");
        long long need = 0;
        for (int i = 0; i < 6; ++i) need += 5ll * ((movies[i].s.w * 8 + 255) & ~255) * movies[i].s.h;
        std::printf("CUDA maps %.1f MB for %.1f MB of pictures\n", mapped() / 1e6, need / 1e6);
        CHECK(mapped() < need * 1.5);
    }
    auto leaks = (int (*)()) dlsym(dlopen("libcuda.so.1", RTLD_NOW), "fake_cuda_leaks");
    CHECK(leaks && leaks() == 0);
    std::puts("ALL PASSED");
}
