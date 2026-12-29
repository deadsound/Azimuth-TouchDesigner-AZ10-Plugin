// SPDX-License-Identifier: MIT
// Draws the test pictures in floating point, saves them as 16-bit TIFF masters
// and encodes the same numbers to AZ10. NotchLC is encoded from the masters in
// TouchDesigner, so both codecs start from identical pictures.
#include <az10/az10.h>
extern "C" {
#include <libavformat/avformat.h>
}
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
struct Px { float r, g, b, a; };
struct Ctx { int w, h; float t; int frame; };  // t: motion phase in pixels at UHD scale
using Draw = Px (*)(const Ctx &, int, int);

static float clamp01(float v) { return std::min(1.f, std::max(0.f, v)); }
static float mix(float a, float b, float t) { return a + (b - a) * t; }
static Px mix(Px a, Px b, float t) { return {mix(a.r, b.r, t), mix(a.g, b.g, t), mix(a.b, b.b, t), mix(a.a, b.a, t)}; }
static float smooth(float t) { t = clamp01(t); return t * t * (3 - 2 * t); }
static Px grey(float v) { return {v, v, v, 1}; }
static uint32_t hash(uint32_t x, uint32_t y, uint32_t z) {
    uint32_t h = x * 374761393u + y * 668265263u + z * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
static float rnd(int x, int y, int z) { return float(hash(uint32_t(x), uint32_t(y), uint32_t(z)) >> 8) / 16777216.f; }
static float gauss(int x, int y, int z) { return (rnd(x, y, z) + rnd(x, y, z + 7919) + rnd(x, y, z + 15838) + rnd(x, y, z + 23757) - 2) * 1.7320508f; }
static float value_noise(float x, float y, int z) {
    const int xi = int(std::floor(x)), yi = int(std::floor(y));
    const float fx = smooth(x - xi), fy = smooth(y - yi);
    return mix(mix(rnd(xi, yi, z), rnd(xi + 1, yi, z), fx), mix(rnd(xi, yi + 1, z), rnd(xi + 1, yi + 1, z), fx), fy);
}
static float fbm(float x, float y, int z) { float s = 0, a = .5f; for (int i = 0; i < 5; ++i, x *= 2, y *= 2, a *= .5f) s += a * value_noise(x, y, z + i); return s; }
static Px hsv(float h, float s, float v) {
    h = (h - std::floor(h)) * 6;
    auto f = [&](float n) { const float k = std::fmod(n + h, 6.f); return v - v * s * clamp01(std::min(k, 4 - k)); };
    return {f(5), f(3), f(1), 1};
}

// 5x7 capitals, digits and a few marks.
static const char *kGlyphs = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:/.-";
static const unsigned char kFont[][7] = {
    {0,0,0,0,0,0,0},{14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},{30,17,17,17,17,17,30},{31,16,16,30,16,16,31},
    {31,16,16,30,16,16,16},{14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},{7,2,2,2,2,18,12},{17,18,20,24,20,18,17},
    {16,16,16,16,16,16,31},{17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},{30,17,17,30,16,16,16},{14,17,17,17,21,18,13},
    {30,17,17,30,20,18,17},{15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},{17,17,17,17,17,10,4},{17,17,17,21,21,27,17},
    {17,17,10,4,10,17,17},{17,17,10,4,4,4,4},{31,1,2,4,8,16,31},{14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,6,8,16,31},
    {30,1,1,14,1,1,30},{2,6,10,18,31,2,2},{31,16,30,1,1,17,14},{6,8,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},
    {14,17,17,15,1,2,12},{0,4,0,0,0,4,0},{1,2,2,4,8,8,16},{0,0,0,0,0,12,12},{0,0,0,31,0,0,0}};
static bool glyph(const char *s, int x, int y, int scale) {
    if (x < 0 || y < 0 || y >= 7 * scale) return false;
    const int n = int(std::strlen(s)), i = x / (6 * scale), cx = x / scale % 6;
    if (i >= n || cx > 4) return false;
    const char *p = std::strchr(kGlyphs, s[i]);
    return p && *p && (kFont[p - kGlyphs][y / scale] >> (4 - cx) & 1);
}

// --- Pictures. Coordinates are scaled so 1080p and 4K show the same scene.
#define U (float(x) / float(c.w - 1))
#define V (float(y) / float(c.h - 1))
static float unit(const Ctx &c) { return 3840.f / c.w; }

static Px grey_ramp(const Ctx &c, int x, int y) {
    const float u = clamp01(U + c.t / 3840);
    if (V < .5f) return grey(u);
    static const float base[4] = {0, .3f, .6f, .9f};
    return grey(base[std::min(3, int((V - .5f) * 8))] + .1f * u);
}
static Px dark_ramp(const Ctx &c, int x, int y) { return grey(.08f * clamp01((U + V * .35f + c.t / 3840) / 1.35f)); }
static Px grey_drift(const Ctx &c, int x, int y) { return grey(.45f + .10f * clamp01((U * .9f + V * .4f + c.t / 3840) / 1.3f)); }
static Px colour_ramps(const Ctx &c, int x, int y) {
    static const Px k[6] = {{1,0,0,1},{0,1,0,1},{0,0,1,1},{0,1,1,1},{1,0,1,1},{1,1,0,1}};
    const Px p = k[std::min(5, int(V * 6))]; const float u = clamp01(U + c.t / 3840);
    return {p.r * u, p.g * u, p.b * u, 1};
}
static Px colour_blends(const Ctx &c, int x, int y) {
    static const Px k[4][2] = {{{.10f,.16f,.85f,1},{.72f,.05f,.60f,1}}, {{.02f,.50f,.52f,1},{.86f,.36f,.06f,1}}, {{.80f,.08f,.10f,1},{.38f,.14f,.82f,1}}, {{.10f,.56f,.14f,1},{.05f,.48f,.80f,1}}};
    const int i = std::min(3, int(V * 4)); return mix(k[i][0], k[i][1], clamp01(U + c.t / 3840));
}
static Px dusk(const Ctx &c, int x, int y) {
    const float v = V + c.t / 6000, sx = U - .68f, sy = V - .72f;
    Px p = v < .55f ? mix(Px{.015f,.03f,.13f,1}, Px{.24f,.10f,.36f,1}, smooth(v / .55f)) : mix(Px{.24f,.10f,.36f,1}, Px{.88f,.42f,.18f,1}, smooth((v - .55f) / .45f));
    const float g = std::exp(-(sx * sx * 3.2f + sy * sy) * 14);
    return {clamp01(p.r + .55f * g), clamp01(p.g + .34f * g), clamp01(p.b + .10f * g), 1};
}
static Px hue_field(const Ctx &c, int x, int y) { return hsv(U + c.t / 3840, 1 - .9f * V, .82f); }
static Px soft_glows(const Ctx &c, int x, int y) {
    static const struct { float x, y, s; Px k; } g[5] = {{.22f,.35f,.16f,{.95f,.10f,.25f,1}},{.50f,.60f,.22f,{.08f,.30f,.95f,1}},{.76f,.32f,.18f,{.55f,.06f,.80f,1}},{.35f,.78f,.13f,{.02f,.70f,.45f,1}},{.85f,.75f,.12f,{.95f,.55f,.05f,1}}};
    Px p{0, 0, 0, 1}; const float asp = float(c.h) / c.w;
    for (int i = 0; i < 5; ++i) { const float dx = U - g[i].x - c.t / 3840 * (i % 2 ? 1 : -1), dy = (V - g[i].y) * asp, e = std::exp(-(dx * dx + dy * dy) / (g[i].s * g[i].s * .32f)); p.r += e * g[i].k.r; p.g += e * g[i].k.g; p.b += e * g[i].k.b; }
    return {clamp01(p.r), clamp01(p.g), clamp01(p.b), 1};
}
static Px dusk_grain(const Ctx &c, int x, int y) { Px p = dusk(c, x, y); const float n = .004f * gauss(x, y, 11 + c.frame * 31); return {clamp01(p.r + n), clamp01(p.g + n), clamp01(p.b + n), 1}; }
static Px colour_text(const Ctx &c, int x, int y) {
    static const Px bg[4] = {{.05f,.08f,.45f,1},{.45f,.03f,.05f,1},{.50f,.50f,.50f,1},{.02f,.02f,.02f,1}}, fg[4] = {{.95f,.15f,.10f,1},{.10f,.85f,.90f,1},{.80f,.20f,.70f,1},{.95f,.80f,.05f,1}};
    const int col = std::min(3, x * 4 / c.w), lx = x - col * c.w / 4 - 24 + int(c.t); int ly = y - 24;
    if (y > c.h * 3 / 4) {  // one, two and three pixel lines
        const int band = std::min(2, (y - c.h * 3 / 4) * 3 / std::max(1, c.h / 4)) + 1;
        return (x / band) % 2 ? fg[col] : bg[col];
    }
    static const int scale[6] = {1, 2, 3, 4, 2, 1};
    for (int row = 0; ly >= 0; ++row) { const int s = scale[row % 6], step = 10 * s; if (ly < step) { static const char *t[3] = {"AZ10 NOTCHLC FINE COLOUR TEXT 0123456789 SHOW CUE 47", "LEFT WALL 3840-2160 60.00 FPS CAMERA 2 READY", "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG"}; return glyph(t[row % 3], lx, ly, s) ? fg[col] : bg[col]; } ly -= step; }
    return bg[col];
}
static float zone(const Ctx &c, int x, int y) {
    const float dx = float(x) - c.w * .5f + c.t, dy = float(y) - c.h * .5f, r2 = dx * dx + dy * dy, m = c.w * .5f;
    return .5f + .5f * std::cos(3.14159265f * r2 / (m * 1.02f) * .5f) * smooth((m - std::sqrt(r2)) / (m * .04f));
}
static Px luma_zone(const Ctx &c, int x, int y) { return grey(.06f + .88f * zone(c, x, y)); }
static Px chroma_zone(const Ctx &c, int x, int y) { return mix(Px{.78f,.22f,.20f,1}, Px{.08f,.44f,.50f,1}, zone(c, x, y)); }
static Px confetti(const Ctx &c, int x, int y) {
    const float k = unit(c); const float fx = x * k + c.t * 3, fy = y * k + c.t * 5; Px p{.03f, .03f, .05f, 1};
    for (int layer = 0; layer < 2; ++layer) { const float cell = layer ? 26.f : 44.f; const int cx = int(std::floor(fx / cell)), cy = int(std::floor(fy / cell));
        for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) { const int a = cx + i, b = cy + j; if (rnd(a, b, 3 + layer) < .45f) continue;
            const float px = (a + rnd(a, b, 5 + layer)) * cell - fx, py = (b + rnd(a, b, 6 + layer)) * cell - fy, r = cell * (.12f + .22f * rnd(a, b, 8 + layer));
            const float cover = clamp01((r - std::sqrt(px * px + py * py)) / k + .5f); if (cover > 0) p = mix(p, hsv(rnd(a, b, 9 + layer), .9f, .95f), cover); } }
    return p;
}
static Px heavy_grain(const Ctx &c, int x, int y) {
    Px p = mix(Px{.30f,.24f,.20f,1}, Px{.55f,.45f,.36f,1}, fbm(U * 6, V * 4, 40)); const int f = c.frame * 97;
    return {clamp01(p.r + .05f * gauss(x, y, 1 + f)), clamp01(p.g + .05f * gauss(x, y, 2 + f)), clamp01(p.b + .05f * gauss(x, y, 3 + f)), 1};
}
static Px hard_edges(const Ctx &c, int x, int y) {
    static const Px k[6] = {{1,1,1,1},{0,0,0,1},{.90f,.04f,.06f,1},{.03f,.12f,.92f,1},{.98f,.85f,.02f,1},{.02f,.70f,.25f,1}};
    const float s = unit(c), d = (x * s * .92f + y * s * .39f + c.t) / 90; const int i = int(std::floor(d)); const float cover = clamp01((d - i) * 90 / s / 1.0f);
    const float ring = std::hypot((x - c.w * .5f) * s, (y - c.h * .5f) * s); Px p = mix(k[((i - 1) % 6 + 6) % 6], k[(i % 6 + 6) % 6], cover);
    const float cut = clamp01((std::fabs(std::fmod(ring, 220.f) - 110) - 100) / s + .5f); return mix(p, k[int(ring / 220) % 6], ring < 900 ? cut : 0);
}
// With straight alpha.
static Px alpha_ramp(const Ctx &c, int x, int y) {
    const float u = clamp01(U + c.t / 3840); static const float base[4] = {0, .3f, .6f, .9f};
    return {1, 1, 1, V < .5f ? u : base[std::min(3, int((V - .5f) * 8))] + .1f * u};
}
static Px alpha_smoke(const Ctx &c, int x, int y) {
    const float s = 5, n = fbm(U * s + c.t / 900, V * s * c.h / c.w, 70), e = smooth(1.25f - 2.1f * std::hypot(U - .5f, (V - .5f) * .8f));
    return {mix(.55f, .80f, n), mix(.60f, .78f, n), mix(.85f, .95f, n), clamp01((n - .22f) * 1.5f) * e};
}
static Px alpha_glow(const Ctx &c, int x, int y) {
    const float d = std::hypot(U - .5f + c.t / 3840, (V - .5f) * c.h / c.w); return {1, mix(.75f, .25f, clamp01(d * 3)), mix(.35f, .08f, clamp01(d * 3)), std::exp(-d * d * 22) * .95f};
}
static Px alpha_title(const Ctx &c, int x, int y) {
    const int s = std::max(1, c.w / 115); const float bx = (x - c.w * .13f + c.t) / 4, by = (y - c.h * .30f) / 4; float a = 0;
    for (int j = 0; j < 4; ++j) for (int i = 0; i < 4; ++i) a += glyph("AZ10 : NOTCHLC", int(std::floor((bx * 4 + i * .25f))), int(std::floor((by * 4 + j * .25f + bx * .25f))), s);
    a /= 16; const float bar = smooth((V - .62f) * 14) * smooth((.80f - V) * 14) * smooth((U - .08f) * 9) * smooth((.92f - U) * 4) * .72f;
    const Px t{1, .92f, .70f, 1}, b{.05f, .20f, .55f, 1}; const float al = a + bar * (1 - a); if (al <= 0) return {t.r, t.g, t.b, 0};
    return {(t.r * a + b.r * bar * (1 - a)) / al, (t.g * a + b.g * bar * (1 - a)) / al, (t.b * a + b.b * bar * (1 - a)) / al, al};
}
// Moving scene for the speed test. The top left blocks spell the frame number.
static Px show_scene(const Ctx &c, int x, int y) {
    const int size = std::max(16, c.w / 120);
    if (y < size && x < size * 16) { const int bit = 15 - x / size; return grey(bit == 15 ? 1 : bit == 14 ? 0 : (c.frame >> bit & 1) ? .9f : .1f); }
    Px p = dusk(c, x, y); const Px g = soft_glows(c, x, y); p = {p.r + g.r * .4f, p.g + g.g * .4f, p.b + g.b * .4f, 1};
    if (V > .55f) { const Px k = confetti(c, x, y); const float m = smooth((V - .55f) * 5) * .8f; p = mix(p, k, m * (std::max({k.r, k.g, k.b}) > .2f ? 1 : 0)); }
    const float n = .012f * gauss(x, y, c.frame * 31); return {clamp01(p.r + n), clamp01(p.g + n), clamp01(p.b + n), 1};
}

struct Pattern { const char *key, *title, *group, *shows; Draw draw; };
static const Pattern kMain[] = {
    {"grey_ramp", "Gray ramp", "gradient", "Smooth black to white, plus four slow 10% ramps", grey_ramp},
    {"dark_ramp", "Near-black ramp", "gradient", "0 to 8% brightness, where banding shows first on LED and projection", dark_ramp},
    {"grey_drift", "Slow mid-gray ramp", "gradient", "45 to 55% on a shallow angle", grey_drift},
    {"colour_ramps", "Pure color ramps", "gradient", "Red, green, blue, cyan, magenta and yellow from black", colour_ramps},
    {"colour_blends", "Color to color blends", "gradient", "Hue changes with little change in brightness", colour_blends},
    {"dusk", "Dusk sky", "gradient", "A typical background plate with a sun glow", dusk},
    {"hue_field", "Hue and saturation field", "gradient", "Every hue against saturation", hue_field},
    {"soft_glows", "Soft colored glows", "gradient", "Overlapping saturated light on black", soft_glows},
    {"dusk_grain", "Dusk sky with fine grain", "detail", "Whether light grain survives", dusk_grain},
    {"colour_text", "Fine colored text and lines", "detail", "Color resolution at 1, 2 and 3 pixels", colour_text},
    {"luma_zone", "Brightness zone plate", "detail", "Every spatial frequency in gray", luma_zone},
    {"chroma_zone", "Color zone plate", "detail", "Every spatial frequency in color", chroma_zone},
    {"confetti", "Confetti", "detail", "Many small saturated shapes", confetti},
    {"heavy_grain", "Heavy color grain", "detail", "Worst case for size and texture", heavy_grain},
    {"hard_edges", "Hard colored edges", "detail", "Ringing and color bleed", hard_edges}};
static const Pattern kAlpha[] = {
    {"alpha_ramp", "Alpha ramp", "alpha", "White with a smooth and four slow alpha ramps", alpha_ramp},
    {"alpha_smoke", "Smoke", "alpha", "Soft, uneven transparency", alpha_smoke},
    {"alpha_glow", "Soft glow", "alpha", "A round falloff to nothing", alpha_glow},
    {"alpha_title", "Title and lower third", "alpha", "Sharp lettering over a soft bar", alpha_title}};

// Workers live until the program ends. MinGW can crash while destroying
// thread_local objects of a thread that exits, and the encoder has some.
class Pool {
public:
    Pool() { const int n = int(std::max(1u, std::min(16u, std::thread::hardware_concurrency()))); for (int i = 0; i < n; ++i) std::thread([this] { work(); }).detach(); }
    void run(int n, const std::function<void(int)> &f) {
        std::unique_lock lock(m_); f_ = &f; next_ = 0; count_ = n; left_ = n; wake_.notify_all(); done_.wait(lock, [&] { return left_ == 0; }); f_ = nullptr;
    }
private:
    void work() {
        std::unique_lock lock(m_);
        for (;;) { wake_.wait(lock, [&] { return f_ && next_ < count_; }); const int i = next_++; const auto *f = f_; lock.unlock(); (*f)(i); lock.lock(); if (--left_ == 0) done_.notify_all(); }
    }
    std::mutex m_; std::condition_variable wake_, done_; const std::function<void(int)> *f_ = nullptr; int next_ = 0, count_ = 0, left_ = 0;
};
static void parallel(int n, const std::function<void(int)> &f) { static Pool *pool = new Pool; if (n > 0) pool->run(n, f); }
[[noreturn]] static void leave(int code) { std::fflush(nullptr); std::_Exit(code); }
[[noreturn]] static void die(const std::string &s) { std::fprintf(stderr, "\nERROR: %s\n", s.c_str()); leave(1); }

static std::vector<Px> render(Draw d, const Ctx &c) { std::vector<Px> p(size_t(c.w) * c.h); parallel(c.h, [&](int y) { for (int x = 0; x < c.w; ++x) p[size_t(y) * c.w + x] = d(c, x, y); }); return p; }
static uint16_t to16(float v) { return uint16_t(clamp01(v) * 65535.f + .5f); }

// Baseline TIFF, 16 bits a channel, uncompressed, so nothing is lost or guessed.
static void write_tiff(const fs::path &path, const std::vector<Px> &p, int w, int h, bool alpha) {
    const int n = alpha ? 4 : 3; const uint32_t bytes = uint32_t(w) * h * n * 2; std::vector<uint8_t> head;
    auto u16 = [&](uint32_t v) { head.push_back(uint8_t(v)); head.push_back(uint8_t(v >> 8)); }; auto u32 = [&](uint32_t v) { u16(v & 65535); u16(v >> 16); };
    const int tags = alpha ? 12 : 11; const uint32_t extra = 8 + 2 + tags * 12 + 4, data = 256;
    head = {'I', 'I', 42, 0}; u32(8); u16(tags);
    auto tag = [&](int id, int type, uint32_t count, uint32_t v) { u16(id); u16(type); u32(count); u32(v); };
    tag(256, 4, 1, w); tag(257, 4, 1, h); tag(258, 3, n, extra); tag(259, 3, 1, 1); tag(262, 3, 1, 2); tag(273, 4, 1, data); tag(274, 3, 1, 1); tag(277, 3, 1, n); tag(278, 4, 1, h); tag(279, 4, 1, bytes); tag(284, 3, 1, 1); if (alpha) tag(338, 3, 1, 2);
    u32(0); for (int i = 0; i < n; ++i) u16(16); head.resize(data);
    std::vector<uint16_t> out(size_t(w) * h * n); parallel(h, [&](int y) { uint16_t *d = &out[size_t(y) * w * n]; const Px *s = &p[size_t(y) * w]; for (int x = 0; x < w; ++x, ++s) { *d++ = to16(s->r); *d++ = to16(s->g); *d++ = to16(s->b); if (alpha) *d++ = to16(s->a); } });
    FILE *f = std::fopen(path.string().c_str(), "wb"); if (!f) die("cannot write " + path.string());
    const bool ok = std::fwrite(head.data(), 1, head.size(), f) == head.size() && std::fwrite(out.data(), 1, bytes, f) == bytes; if (std::fclose(f) || !ok) die("disk full while writing " + path.string());
}

// RGB to 10-bit Y'CbCr BT.709, narrow range, straight from the float picture.
struct Planes { std::vector<uint16_t> y, u, v, a; int cw; };
static Planes convert(const std::vector<Px> &p, int w, int h, bool half, bool alpha) {
    Planes o; o.cw = half ? (w + 1) / 2 : w; o.y.resize(size_t(w) * h); o.u.resize(size_t(o.cw) * h); o.v.resize(size_t(o.cw) * h); if (alpha) o.a.resize(size_t(w) * h);
    parallel(h, [&](int j) {
        std::vector<float> cb(w), cr(w);
        for (int x = 0; x < w; ++x) { const Px &q = p[size_t(j) * w + x]; const float y = .2126f * q.r + .7152f * q.g + .0722f * q.b; cb[x] = (q.b - y) / 1.8556f; cr[x] = (q.r - y) / 1.5748f; o.y[size_t(j) * w + x] = uint16_t(64 + 876 * y + .5f); if (alpha) o.a[size_t(j) * w + x] = uint16_t(clamp01(q.a) * 1023 + .5f); }
        for (int i = 0; i < o.cw; ++i) { float b, r; if (half) { const int x = i * 2, l = std::max(0, x - 1), n = std::min(w - 1, x + 1); b = (cb[l] + 2 * cb[x] + cb[n]) / 4; r = (cr[l] + 2 * cr[x] + cr[n]) / 4; } else b = cb[i], r = cr[i]; o.u[size_t(j) * o.cw + i] = uint16_t(512 + 896 * b + .5f); o.v[size_t(j) * o.cw + i] = uint16_t(512 + 896 * r + .5f); }
    });
    return o;
}
static std::vector<uint8_t> encode(const Planes &o, int w, int h, bool half, int quality) {
    thread_local struct Slot { az10_encoder *e = nullptr; int w = 0, h = 0, q = 0; bool half = false; ~Slot() { az10_encoder_destroy(&e); } } s;
    if (!s.e || s.w != w || s.h != h || s.q != quality || s.half != half) { az10_encoder_destroy(&s.e); az10_config c; az10_config_init(&c, w, h, half ? AZ10_YUV422 : AZ10_YUV444); c.quality = quality; c.index = AZ10_INDEX_4; c.backend = AZ10_CPU; if (int r = az10_encoder_create(&c, &s.e)) die(az10_error(r)); s.w = w, s.h = h, s.q = quality, s.half = half; }
    az10_image im; az10_image_init(&im, w, h, half ? AZ10_YUV422 : AZ10_YUV444); im.plane[0] = (const uint8_t *) o.y.data(); im.plane[1] = (const uint8_t *) o.u.data(); im.plane[2] = (const uint8_t *) o.v.data(); im.stride[0] = w * 2; im.stride[1] = im.stride[2] = o.cw * 2;
    az10_packet p; const int r = o.a.empty() ? az10_encode(s.e, &im, &p) : az10_encode_alpha(s.e, &im, (const uint8_t *) o.a.data(), w * 2, &p); if (r) die(std::string("AZ10 encode: ") + az10_error(r));
    return {p.data, p.data + p.size};
}
struct Movie {
    AVFormatContext *f = nullptr; AVStream *st = nullptr; std::string path; int64_t n = 0;
    Movie(const fs::path &p, int w, int h, bool half, bool alpha) : path(p.string()) {
        avformat_alloc_output_context2(&f, nullptr, "mov", path.c_str()); if (!f) die("cannot create a movie"); f->strict_std_compliance = FF_COMPLIANCE_UNOFFICIAL; st = avformat_new_stream(f, nullptr); st->time_base = {1, 60}; st->avg_frame_rate = {60, 1};
        auto *c = st->codecpar; c->codec_type = AVMEDIA_TYPE_VIDEO; c->codec_tag = AZ10_FOURCC; c->width = w; c->height = h; c->bits_per_coded_sample = 30; c->bits_per_raw_sample = 10; c->color_range = AVCOL_RANGE_MPEG; c->color_space = AVCOL_SPC_BT709; c->color_primaries = AVCOL_PRI_BT709; c->color_trc = AVCOL_TRC_BT709; c->chroma_location = AVCHROMA_LOC_LEFT;
        const std::string label = std::string(alpha ? "Azimuth AZ10 v5 YUV" : "Azimuth AZ10 v4 GPU2 YUV") + (half ? "422" : "444") + (alpha ? "+A" : ""); av_dict_set(&st->metadata, "encoder", label.c_str(), 0);
        if (avio_open(&f->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 || avformat_write_header(f, nullptr) < 0) die("cannot write " + path);
    }
    void add(const std::vector<uint8_t> &d) { AVPacket *q = av_packet_alloc(); if (av_new_packet(q, int(d.size())) < 0) die("out of memory"); std::memcpy(q->data, d.data(), d.size()); q->pts = q->dts = n++; q->duration = 1; q->flags = AV_PKT_FLAG_KEY; av_packet_rescale_ts(q, {1, 60}, st->time_base); if (av_interleaved_write_frame(f, q) < 0) die("disk full while writing " + path); av_packet_free(&q); }
    ~Movie() { if (av_write_trailer(f) < 0) die("could not finish " + path); avio_closep(&f->pb); avformat_free_context(f); }
};

static void speed_clip(const fs::path &path, int w, int h, bool half, int total) {
    const int chunk = 32; std::printf("  Speed test %s, %d moving frames  ", half ? "4:2:2" : "4:4:4", total); std::fflush(stdout); fs::path part = path; part += ".part";
    { Movie m(part, w, h, half, false);
      for (int at = 0; at < total; at += chunk) { const int n = std::min(chunk, total - at); std::vector<Planes> pl; for (int i = 0; i < n; ++i) { const Ctx c{w, h, (at + i) * 1.0f, at + i}; pl.push_back(convert(render(show_scene, c), w, h, half, false)); } std::vector<std::vector<uint8_t>> d(n); parallel(n, [&](int i) { d[i] = encode(pl[i], w, h, half, 10); }); for (auto &e : d) m.add(e); std::printf("."); std::fflush(stdout); } }
    fs::remove(path); fs::rename(part, path); std::printf(" done\n");  // never leaves half a clip under the real name
}

int main(int argc, char **argv) {
    int w = 3840, h = 2160, seconds = 5; fs::path out = "clips"; const int phases = 2; bool speed = true, only444 = false;
    for (int i = 1; i < argc; ++i) { const std::string a = argv[i]; if (a == "--size" && i + 1 < argc) { if (std::sscanf(argv[++i], "%dx%d", &w, &h) != 2) die("use --size 3840x2160"); } else if (a == "--out" && i + 1 < argc) out = argv[++i]; else if (a == "--seconds" && i + 1 < argc) seconds = std::atoi(argv[++i]); else if (a == "--no-speed") speed = false; else if (a == "--speed-444") only444 = true; else die("options: --size 3840x2160  --out folder  --seconds 5  --no-speed  --speed-444"); }
    if (w < 640 || h < 360 || w > 16384 || h > 16384 || (w & 1) || (h & 1)) die("size must be even, from 640x360 to 16384x16384");
    if (only444) { fs::create_directories(out); if (fs::space(out).available < uintmax_t(w) * h * 150 * 2) die("not enough free disk space"); speed_clip(out / "az10_speed_444_q10.mov", w, h, false, 150); std::puts("All clips are ready."); leave(0); }
    const int nm = int(std::size(kMain)), na = int(std::size(kAlpha)); const double need = double(w) * h * phases * (nm * 6 + na * 8) * 1.25 + double(w) * h * seconds * 60 * .8;
    fs::create_directories(out); const auto space = fs::space(out); std::printf("Making %dx%d test clips in %s\nThey need about %.1f GB. %.0f GB is free.\n\n", w, h, fs::absolute(out).string().c_str(), need / 1e9, space.available / 1e9); if (space.available < need * 1.1) die("not enough free disk space");
    struct Variant { bool half; int q; }; const Variant vm[] = {{true, 3}, {true, 6}, {true, 10}, {true, 16}, {false, 3}, {false, 6}, {false, 10}, {false, 16}}, va[] = {{true, 6}, {true, 10}, {false, 6}, {false, 10}};
    std::string json = "{\n  \"width\": " + std::to_string(w) + ", \"height\": " + std::to_string(h) + ", \"phases\": " + std::to_string(phases) + ",\n  \"sets\": {\n";
    auto make = [&](const char *name, const Pattern *list, int count, const Variant *vars, int nv, bool alpha, bool last) {
        const fs::path dir = out / (std::string("master_") + name); fs::remove_all(dir); fs::create_directories(dir); std::vector<std::unique_ptr<Movie>> movies; json += std::string("    \"") + name + "\": {\"patterns\": [\n";
        std::string files; for (int i = 0; i < nv; ++i) { char f[80]; std::snprintf(f, sizeof f, "az10_%s_%s_q%02d.mov", name, vars[i].half ? "422" : "444", vars[i].q); movies.push_back(std::make_unique<Movie>(out / f, w, h, vars[i].half, alpha)); files += std::string(i ? ", " : "") + "\"" + f + "\""; }
        for (int i = 0; i < count; ++i) {
            std::printf("  %-30s", list[i].title); std::fflush(stdout);
            for (int ph = 0; ph < phases; ++ph) { const Ctx c{w, h, ph * 7.3f, ph}; const auto px = render(list[i].draw, c); char f[80]; std::snprintf(f, sizeof f, "%03d_%s_%d.tif", i * phases + ph, list[i].key, ph + 1); write_tiff(dir / f, px, w, h, alpha);
                const Planes half = convert(px, w, h, true, alpha), full = convert(px, w, h, false, alpha); std::vector<std::vector<uint8_t>> d(nv); parallel(nv, [&](int k) { d[k] = encode(vars[k].half ? half : full, w, h, vars[k].half, vars[k].q); }); for (int k = 0; k < nv; ++k) movies[k]->add(d[k]); }
            std::printf("done\n"); json += std::string("      {\"key\": \"") + list[i].key + "\", \"title\": \"" + list[i].title + "\", \"group\": \"" + list[i].group + "\", \"shows\": \"" + list[i].shows + "\"}" + (i + 1 < count ? "," : "") + "\n";
        }
        json += "    ], \"master\": \"master_" + std::string(name) + "\", \"az10\": [" + files + "]}" + (last ? "" : ",") + "\n";
    };
    make("main", kMain, nm, vm, int(std::size(vm)), false, false); make("alpha", kAlpha, na, va, int(std::size(va)), true, true); json += "  }";
    if (speed) {
        const int total = std::min(seconds * 60, 8000); speed_clip(out / "az10_speed_422_q10.mov", w, h, true, total);
        json += ",\n  \"speed\": {\"az10\": \"az10_speed_422_q10.mov\", \"frames\": " + std::to_string(total) + ", \"block\": " + std::to_string(std::max(16, w / 120)) + "}";
    }
    json += "\n}\n"; FILE *f = std::fopen((out / "clips.json").string().c_str(), "wb"); if (!f || std::fwrite(json.data(), 1, json.size(), f) != json.size() || std::fclose(f)) die("cannot write clips.json"); std::puts("\nAll clips are ready."); leave(0);
}
