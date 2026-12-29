// SPDX-License-Identifier: MIT
// Plays AZ10 clips outside TouchDesigner and times each step, once per
// variant of the pipeline. Each variant is checked against the first.
#include "movie.h"
#include <ffnvcodec/dynlink_cuda.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
static void *lib(const char *name) { return (void *) LoadLibraryA(name); }
static void *sym(void *l, const char *n) { return (void *) GetProcAddress((HMODULE) l, n); }
static void put(const char *k, const char *v) { _putenv_s(k, v); }
#define CUDA_LIB "nvcuda.dll"
#define NVML_LIB "nvml.dll"
#else
#include <dlfcn.h>
static void *lib(const char *name) { return dlopen(name, RTLD_NOW); }
static void *sym(void *l, const char *n) { return dlsym(l, n); }
static void put(const char *k, const char *v) { setenv(k, v, 1); }
#define CUDA_LIB "libcuda.so.1"
#define NVML_LIB "libnvidia-ml.so.1"
#endif
void az_profile_reset();
std::string az_profile_text(int pictures);
using Clock = std::chrono::steady_clock;
static double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

static FILE *report;
static void say(const char *f, ...) {
    char text[4096];
    va_list a;
    va_start(a, f);
    std::vsnprintf(text, sizeof text, f, a);
    va_end(a);
    std::fputs(text, stdout), std::fflush(stdout);
    if (report) std::fputs(text, report), std::fflush(report);
}
[[noreturn]] static void stop(const std::string &why) {
    say("\nSTOPPED: %s\n", why.c_str());
    if (report) std::fclose(report);
    std::_Exit(1);
}

typedef CUresult CUDAAPI tArray3DCreate(CUarray *, const CUDA_ARRAY3D_DESCRIPTOR *);
typedef CUresult CUDAAPI tArrayDestroy(CUarray);
typedef CUresult CUDAAPI tCtxSynchronize(void);
typedef CUresult CUDAAPI tCtxSetCurrent(CUcontext);
static struct Cuda {
    tcuInit *Init; tcuDeviceGet *DeviceGet; tcuDeviceGetName *DeviceGetName; tcuCtxCreate_v2 *CtxCreate; tCtxSetCurrent *CtxSetCurrent;
    tArray3DCreate *Array3DCreate; tArrayDestroy *ArrayDestroy; tCtxSynchronize *CtxSynchronize; tcuMemcpy2D_v2 *Memcpy2D;
} cu;
static void ok(CUresult r, const char *what) { if (r != CUDA_SUCCESS) stop(std::string(what) + " failed with CUDA error " + std::to_string(int(r))); }

// Whole-GPU figures from the NVIDIA driver.
struct Nvml {
    struct Util { unsigned gpu, memory; };
    struct Memory { unsigned long long total, free, used; };
    int (*utilization)(void *, Util *) = nullptr;
    int (*memory)(void *, Memory *) = nullptr;
    int (*clock)(void *, int, unsigned *) = nullptr;
    int (*power)(void *, unsigned *) = nullptr;
    void *device = nullptr;
    double gpu = 0, mhz = 0, watts = 0, busy = 0;
    int n = 0;
    Nvml() {
        void *l = lib(NVML_LIB);
        if (!l) return;
        auto init = (int (*)()) sym(l, "nvmlInit_v2");
        auto get = (int (*)(unsigned, void **)) sym(l, "nvmlDeviceGetHandleByIndex_v2");
        utilization = (decltype(utilization)) sym(l, "nvmlDeviceGetUtilizationRates");
        memory = (decltype(memory)) sym(l, "nvmlDeviceGetMemoryInfo");
        clock = (decltype(clock)) sym(l, "nvmlDeviceGetClockInfo");
        power = (decltype(power)) sym(l, "nvmlDeviceGetPowerUsage");
        if (!init || !get || !utilization || !memory || !clock || !power || init() || get(0, &device)) device = nullptr;
    }
    double used() const { Memory m{}; return device && !memory(device, &m) ? m.used / 1e6 : 0; }
    void reset() { gpu = mhz = watts = busy = 0, n = 0; }
    void sample() {
        Util u{};
        unsigned c = 0, w = 0;
        if (!device || utilization(device, &u) || clock(device, 0, &c)) return;
        power(device, &w);
        gpu += u.gpu, mhz += c, watts += w / 1000., busy += u.gpu / 100. * c, ++n;
    }
    double avg(double v) const { return n ? v / n : 0; }
};

static float half(uint16_t h) {
    const int e = h >> 10 & 31, f = h & 1023;
    const float v = e ? std::ldexp(1.f + float(f) / 1024.f, e - 15) : std::ldexp(float(f), -24);
    return h >> 15 ? -v : v;
}

static CUcontext context;
struct Target {
    CUarray array = nullptr;
    int w = 0, h = 0, format = 0;
    Target(int width, int height, int f) : w(width), h(height), format(f) {
        CUDA_ARRAY3D_DESCRIPTOR d{};
        d.Width = size_t(w), d.Height = size_t(h);
        d.Format = format == 1 ? CU_AD_FORMAT_HALF : format == 2 ? CU_AD_FORMAT_UNSIGNED_INT8 : CU_AD_FORMAT_UNSIGNED_INT16;
        d.NumChannels = 4;
        d.Flags = 2;  // CUDA_ARRAY3D_SURFACE_LDST, as TouchDesigner registers its textures
        ok(cu.Array3DCreate(&array, &d), "cuArray3DCreate");
    }
    ~Target() { cu.ArrayDestroy(array); }
    std::vector<uint16_t> pixels() const {
        const size_t bpp = format == 2 ? 4 : 8;
        std::vector<uint8_t> raw(size_t(w) * h * bpp);
        CUDA_MEMCPY2D m{};
        m.srcMemoryType = CU_MEMORYTYPE_ARRAY, m.srcArray = array;
        m.dstMemoryType = CU_MEMORYTYPE_HOST, m.dstHost = raw.data();
        m.dstPitch = m.WidthInBytes = size_t(w) * bpp, m.Height = size_t(h);
        ok(cu.Memcpy2D(&m), "cuMemcpy2D");
        std::vector<uint16_t> out(size_t(w) * h * 4);
        if (format == 2) std::copy(raw.begin(), raw.end(), out.begin());
        else std::memcpy(out.data(), raw.data(), raw.size());
        return out;
    }
};
struct Player {
    az_movie *m = az_movie_create();
    az_params p{};
    az_output o{};
    std::unique_ptr<Target> to;
    explicit Player(const std::string &file) : file_(file) {
        p.file = file_.c_str(), p.play = 1, p.loop = 1, p.premultiply = 1, p.flip = 1, p.lookahead = 3, p.wait = 1;
        p.speed = 1, p.rate = 60, p.delta_frames = 1, p.timeline_frame = 1;
    }
    ~Player() { az_movie_destroy(m); }
    void cook() {
        az_movie_update(m, &p, &o);
        if (!to || to->w != int(o.width) || to->h != int(o.height) || to->format != o.format) to = std::make_unique<Target>(int(o.width), int(o.height), o.format);
        az_movie_copy(m, to->array);
        p.timeline_frame += p.delta_frames;
        if (*az_movie_error(m)) stop(az_movie_error(m));
    }
    void ready() {
        for (int i = 0; i < 3000; ++i) {
            cook();
            az_info in;
            az_movie_get_info(m, &in);
            if (in.open && o.width > 8) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        stop("the clip did not open");
    }
    az_info info() const { az_info i; az_movie_get_info(m, &i); return i; }
private:
    std::string file_;
};

struct Variant { const char *name, *planes, *vram; };

int main(int argc, char **argv) {
    std::string folder = ".", out = "az10-bench.txt";
    int seconds = 6;
    std::vector<int> walls = {4, 6};
    bool check = false;
    for (int i = 1; i < argc; ++i) check |= !std::strcmp(argv[i], "--check");
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--clips") folder = argv[i + 1];
        else if (a == "--out") out = argv[i + 1];
        else if (a == "--seconds") seconds = std::max(1, std::atoi(argv[i + 1]));
        else if (a == "--layers") walls = {std::max(1, std::atoi(argv[i + 1]))};
    }
    report = std::fopen(out.c_str(), "w");
#ifdef _WIN32
    timeBeginPeriod(1);
#endif
    put("AZ10TD_PROFILE", "1");
    void *l = lib(CUDA_LIB);
    if (!l) stop("no NVIDIA driver was found");
    auto load = [&](auto &fn, const char *name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(sym(l, name));
        if (!fn) stop(std::string("the driver has no ") + name);
    };
    load(cu.Init, "cuInit"), load(cu.DeviceGet, "cuDeviceGet"), load(cu.DeviceGetName, "cuDeviceGetName");
    load(cu.CtxCreate, "cuCtxCreate_v2"), load(cu.CtxSetCurrent, "cuCtxSetCurrent"), load(cu.Array3DCreate, "cuArray3DCreate_v2");
    load(cu.ArrayDestroy, "cuArrayDestroy"), load(cu.CtxSynchronize, "cuCtxSynchronize"), load(cu.Memcpy2D, "cuMemcpy2D_v2");
    CUdevice dev;
    char gpu[128] = "";
    ok(cu.Init(0), "cuInit"), ok(cu.DeviceGet(&dev, 0), "cuDeviceGet"), cu.DeviceGetName(gpu, sizeof gpu, dev);
    ok(cu.CtxCreate(&context, 0, dev), "cuCtxCreate");
    Nvml nvml;
    say("AZ10 playback benchmark 1 on %s\nClose TouchDesigner while this runs.\n", gpu);

    if (check) {  // every pixel format, alpha and orientation on this GPU
        const char *all[] = {"az10_speed_422_q10.mov", "az10_speed_444_q10.mov", "az10_main_422_q10.mov", "az10_main_444_q10.mov", "az10_alpha_422_q10.mov", "az10_alpha_444_q10.mov"};
        int bad = 0, done = 0;
        for (const char *clip : all) {
            const std::string file = (std::filesystem::path(folder) / clip).string();
            if (!std::filesystem::exists(file)) continue;
            for (int format = 0; format < 3; ++format) {
                std::vector<std::vector<uint16_t>> want;
                int worst = 0, direct = 0;
                for (const char *planes : {"0", "1"}) {
                    put("AZ10TD_PLANES", planes);
                    Player q(file);
                    q.p.format = format, q.p.flip = format != 2, q.p.premultiply = format != 1;
                    q.ready();
                    q.p.mode = AZ_MODE_INDEX;
                    for (int i = 0; i < 4; ++i) {
                        q.p.index = i * 2;
                        q.cook(), cu.CtxSynchronize();
                        auto px = q.to->pixels();
                        if (*planes == '0') want.push_back(std::move(px));
                        else for (size_t k = 0; k < px.size(); ++k) {
                            const auto a = px[k], b = want[size_t(i)][k];
                            if (a != b) worst = std::max(worst, format == 1 ? int(std::fabs(half(a) - half(b)) * 65535 + .5f) : std::abs(int(a) - int(b)));
                        }
                    }
                    if (*planes == '1') direct = std::strstr(az_movie_summary(q.m), "straight to the texture") != nullptr;
                }
                const bool good = direct && worst <= (format == 0 ? 16 : format == 1 ? 80 : 1);
                bad += !good, ++done;
                say("  %-24s %-13s largest difference %d %s\n", clip, format == 0 ? "16-bit fixed" : format == 1 ? "16-bit float" : "8-bit", worst, good ? "ok" : direct ? "<<< WRONG" : "<<< DID NOT USE THE NEW PATH");
            }
        }
        say("\n%s: %d checks, %d wrong\n", bad || !done ? "NOT OK" : "ALL OK", done, bad);
        std::fclose(report);
        std::_Exit(bad || !done);
    }

    const Variant variants[] = {{"A now", "0", "0"}, {"B compressed data copied to GPU memory", "0", "1"},
                                {"C planes straight to the texture", "1", "0"}, {"D both", "1", "1"}, {"A again", "0", "0"}};
    const char *clips[] = {"az10_speed_422_q10.mov", "az10_speed_444_q10.mov"};
    for (const char *clip : clips) {
        const std::string file = (std::filesystem::path(folder) / clip).string();
        if (!std::filesystem::exists(file)) { say("\n%s is not in %s, skipped\n", clip, folder.c_str()); continue; }
        say("\n======== %s ========\n", clip);
        std::vector<std::vector<uint16_t>> want;
        for (const Variant &v : variants) {
            put("AZ10TD_PLANES", v.planes), put("AZ10_GPU_VRAM", v.vram);
            say("\n--- %s ---\n", v.name);
            {   // one player, as fast as it goes
                Player q(file);
                q.ready();
                q.p.mode = AZ_MODE_INDEX;
                int worst = 0;
                const int frames[] = {0, 37, 91, 12};
                for (int i = 0; i < 4; ++i) {
                    q.p.index = frames[i];
                    q.cook(), cu.CtxSynchronize();
                    auto px = q.to->pixels();
                    if (int(want.size()) <= i) want.push_back(std::move(px));
                    else for (size_t k = 0; k < px.size(); ++k) worst = std::max(worst, std::abs(int(px[k]) - int(want[size_t(i)][k])));
                }
                say("  picture check: largest difference from A is %d of 65535%s\n", worst, worst > 16 ? "   <<< WRONG" : "");
                q.p.mode = AZ_MODE_SEQUENTIAL;
                for (int i = 0; i < 40; ++i) q.cook();
                cu.CtxSynchronize();
                az_profile_reset();
                const auto begin = Clock::now();
                const int n = 200;
                for (int i = 0; i < n; ++i) q.cook();
                cu.CtxSynchronize();
                const double each = ms_since(begin) / n;
                const az_info in = q.info();
                say("  one player flat out: %.2f ms a picture, decode %.2f ms, %s\n%s", each, in.decode_ms,
                    in.direct_pictures ? "decoder wrote the planes" : in.gpu_direct ? "through finished pictures" : "THROUGH SYSTEM MEMORY",
                    az_profile_text(n).c_str());
                if (*az_movie_notes(q.m)) say("  note: %s\n", az_movie_notes(q.m));
                // The same held picture again and again: only the hand-over.
                q.p.play = 0;
                q.cook(), cu.CtxSynchronize();
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                const auto copy = Clock::now();
                for (int i = 0; i < 200; ++i) q.cook();
                cu.CtxSynchronize();
                say("    %-44s %6.3f ms\n", "hand-over to the texture", ms_since(copy) / 200);
                // Random jumps, without the wait option.
                q.p.play = 1, q.p.mode = AZ_MODE_INDEX, q.p.wait = 0;
                unsigned r = 5;
                int same = 0;
                std::vector<double> wait;
                for (int i = 0; i < 30; ++i) {
                    r = r * 1103515245u + 12345u;
                    q.p.index = double((r >> 16) % 140);
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    const auto t = Clock::now();
                    q.cook();
                    wait.push_back(ms_since(t));
                    same += q.info().frame == q.p.index;
                }
                std::sort(wait.begin(), wait.end());
                say("  jumps shown in the same cook: %d of 30, typical wait %.1f ms, longest %.1f ms\n", same, wait[15], wait.back());
            }
            for (int layers : walls) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const double idle = nvml.used();
                std::vector<std::unique_ptr<Player>> wall;
                for (int i = 0; i < layers; ++i) wall.push_back(std::make_unique<Player>(file)), wall.back()->ready(), wall.back()->p.wait = 0;
                nvml.reset();
                double worst = 0;
                std::vector<double> late(size_t(layers), 0.);
                auto next = Clock::now();
                const int warm = 120, total = warm + seconds * 60;
                int behind = 0;
                for (int i = 0; i < total; ++i) {
                    if (i == warm) for (int k = 0; k < layers; ++k) late[size_t(k)] = wall[size_t(k)]->info().dropped;
                    const auto t = Clock::now();
                    for (auto &q : wall) q->cook();
                    cu.CtxSynchronize();
                    if (i >= warm) worst = std::max(worst, ms_since(t));
                    if (i > warm && i % 15 == 0) nvml.sample();
                    next += std::chrono::microseconds(16667);
                    if (Clock::now() > next) ++behind, next = Clock::now();
                    std::this_thread::sleep_until(next);
                }
                double sum = 0;
                for (int k = 0; k < layers; ++k) sum += wall[size_t(k)]->info().dropped - late[size_t(k)];
                say("  %d layers at 60 fps: %.1f%% on time, GPU %.0f%% at %.0f MHz (%.0f busy), %.0f W, %.0f MB a layer, longest cook %.1f ms, %d slow cooks\n",
                    layers, 100 - 100 * sum / (layers * seconds * 60.), nvml.avg(nvml.gpu), nvml.avg(nvml.mhz), nvml.avg(nvml.busy), nvml.avg(nvml.watts),
                    (nvml.used() - idle) / layers, worst, behind);
            }
        }
    }
    say("\nFinished. The results are in %s\n", out.c_str());
    std::fclose(report);
    std::_Exit(0);
}
