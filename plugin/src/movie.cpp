// SPDX-License-Identifier: MIT
// Playhead, clip switching and the Vulkan to CUDA handoff. Every function
// here runs on TouchDesigner's main thread.
#include "movie.h"
#include "convert_ptx.h"
#include "cuda_api.h"
#include "session.h"
#include "file_io.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <utility>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

// After a jump the picture is worth a short wait: it then shows in the same
// cook. All players share the allowance, so many jumping at once cannot hold
// TouchDesigner up for longer than this.
int jump_wait() {
    constexpr double kFrame = 14, kAllowance = 8;  // ms
    using Clock = std::chrono::steady_clock;
    static Clock::time_point start{};
    const double t = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (t > kFrame) {
        start = Clock::now();
        return int(kAllowance);
    }
    return std::max(0, int(kAllowance - t));
}

// A session plus the CUDA views of its buffers.
struct Player {
    std::unique_ptr<Session> session;
    std::vector<CUexternalMemory> memory;
    std::vector<CUdeviceptr> pointer;
    std::vector<CUevent> event;    // last copy out of each buffer
    std::vector<uint32_t> copied;  // cook that recorded it, 0 for none
    std::vector<bool> held;        // we own exactly one hold on this slot
    bool imported = false;
    int shown = -1;                // held slot on screen

    explicit Player(std::unique_ptr<Session> s) : session(std::move(s)) {}
};

class ContextScope {
public:
    explicit ContextScope(CUcontext c) : on_(c && cuda_api() && cuda_api()->CtxPushCurrent(c) == CUDA_SUCCESS) {}
    ~ContextScope() {
        CUcontext old;
        if (on_) cuda_api()->CtxPopCurrent(&old);
    }
    bool ok() const { return on_; }
private:
    bool on_;
};

double wrap(double p, double n) {
    p = std::fmod(p, n);
    if (p < 0) p += n;
    return p >= n ? 0 : p;  // -tiny + n can round up to n
}

// Timing of the last ten seconds, to tell late pictures from skipped cooks.
struct Timing {
    using Clock = std::chrono::steady_clock;
    struct Cook { double at, gap, node, skipped; int late, ahead; };
    std::vector<Cook> cooks;  // oldest first
    Clock::time_point origin = Clock::now(), begin;
    double last = -1, total_skipped = 0, logged = 0;
    FILE *file = nullptr;

    ~Timing() { if (file) std::fclose(file); }
    double now() const { return std::chrono::duration<double, std::milli>(Clock::now() - origin).count(); }
    void start(double delta_frames) {
        const double t = now();
        // Longer pauses mean the node was not being cooked at all.
        const bool running = last >= 0 && t - last < 1000;
        const double skipped = running && delta_frames > 1 ? delta_frames - 1 : 0;
        total_skipped += skipped;
        cooks.push_back({t, running ? t - last : 0, 0, skipped, 0, 0});
        last = t;
        size_t old = 0;
        while (old < cooks.size() && t - cooks[old].at > 10000) ++old;
        if (old > 60) cooks.erase(cooks.begin(), cooks.begin() + long(old));
    }
    void finish(int late, int ahead) {
        if (cooks.empty()) return;
        cooks.back().node = now() - last;
        cooks.back().late = late;
        cooks.back().ahead = ahead;
    }
    template <class F> void recent(double ms, F f) const {
        for (const auto &c : cooks) if (last - c.at <= ms) f(c);
    }
    // One line a second, flushed rarely so logging cannot cause a stutter.
    void log(bool on, const char *name, double decode_ms) {
        if (!on) {
            if (file) std::fclose(std::exchange(file, nullptr));
            return;
        }
        if (!file) {
            const auto path = log_path();
            if (path.empty() || !(file = az_open_file(path, true))) return;
            std::setvbuf(file, nullptr, _IOFBF, 1 << 16);
            std::fputs("seconds,cooks,td_skipped,late,longest_gap_ms,shortest_gap_ms,node_ms,decode_ms,least_ahead,movie\n", file);
            logged = last;
        }
        if (last - logged < 1000) return;
        int n = 0, late = 0, ahead = 99;
        double skipped = 0, longest = 0, shortest = 1e9, node = 0;
        recent(last - logged, [&](const Cook &c) {
            ++n, late += c.late, skipped += c.skipped, ahead = std::min(ahead, c.ahead);
            longest = std::max(longest, c.gap), shortest = c.gap > 0 ? std::min(shortest, c.gap) : shortest, node = std::max(node, c.node);
        });
        std::fprintf(file, "%.1f,%d,%.0f,%d,%.2f,%.2f,%.2f,%.2f,%d,%s\n", last / 1000, n, skipped, late, longest, shortest, node,
                     decode_ms, ahead, name);
        if (int(last / 5000) != int(logged / 5000)) std::fflush(file);
        logged = last;
    }
    static std::string log_path() {
#ifdef _WIN32
        HMODULE dll = nullptr;
        wchar_t name[4096];
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&az_movie_create), &dll)) return {};
        const DWORD n = GetModuleFileNameW(dll, name, DWORD(std::size(name)));
        if (!n || n >= std::size(name)) return {};
        char text[8192];
        if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, text, sizeof text, nullptr, nullptr)) return {};
        std::string s = text;
        s.resize(s.find_last_of("\\/") + 1);
        static std::atomic<int> count{0};
        const int i = count++;
        return s + "az10-performance" + (i ? "-" + std::to_string(i + 1) : "") + ".csv";
#else
        const char *p = std::getenv("AZ10TD_LOG");
        return p ? p : "";
#endif
    }
};

}  // namespace

struct az_movie {
    std::unique_ptr<Player> current, next;
    std::vector<std::unique_ptr<Player>> retired;
    std::shared_ptr<Device> device;  // keeps the GPU device warm between clips
    CUcontext context = nullptr;

    std::string wanted_path;
    Options wanted;
    bool direct = true;              // false after CUDA refused a shared buffer
    bool planes = [] { const char *v = std::getenv("AZ10TD_PLANES"); return !v || *v != '0'; }();  // false after CUDA refused the conversion
    CUmodule module = nullptr;       // the conversion kernel, loaded in module_context
    CUfunction kernel = nullptr;
    CUcontext module_context = nullptr;
    struct Surface { unsigned long long id; CUevent done; };
    std::vector<Surface> surfaces;   // still in use by the GPU
    bool reload = false, cue_pulse = false;

    double position = 0;             // in frames
    double last_index = 0, index_step = 1;
    bool primed = false;             // the first picture has been shown
    int pick = -1;                   // slot to copy this cook
    az_clock clock{};                // for the AZ10 Audio In CHOP
    std::array<double, 8> moves{};   // recent playhead steps in Specify Index
    size_t move_count = 0;
    double last_raw = 0;             // playhead before looping, previous cook
    double last_moved = 0;           // and how far it had moved then
    double dropped = 0, loops = 0;
    Timing timing;
    double dropped_before = 0;
    bool logging = false;
    double version = 0;
    std::string error, warning, summary, cuda_error, notes;
    int cuda_ordinal = -1;
    int blank_format = 0;            // of the empty picture shown without a clip
    std::array<uint8_t, 16> uuid{};

    ~az_movie() {
        for (auto *c : {&current, &next}) if (*c) retired.push_back(std::move(*c));
        for (auto &c : retired) drop_cuda(*c);
        for (auto &c : retired) c->session->stop();
        retired.clear();  // joins the threads
        if (auto *cu = cuda_api(); cu && module) {
            ContextScope scope(module_context);
            sweep(true);
            if (scope.ok()) cu->ModuleUnload(module);
        }
    }

    // Surfaces can go once the kernel that wrote them has finished.
    void sweep(bool all) {
        auto *cu = cuda_api();
        std::erase_if(surfaces, [&](Surface &s) {
            if (all) cu->EventSynchronize(s.done);
            else if (cu->EventQuery(s.done) != CUDA_SUCCESS) return false;
            cu->SurfObjectDestroy(s.id);
            cu->EventDestroy(s.done);
            return true;
        });
    }

    void drop_cuda(Player &c) {
        auto *cu = cuda_api();
        ContextScope scope(context);
        if (cu && scope.ok()) {
            for (size_t i = 0; i < c.event.size(); ++i) {
                if (!c.event[i]) continue;
                if (c.copied[i]) cu->EventSynchronize(c.event[i]);
                cu->EventDestroy(c.event[i]);
            }
            // The mapped pointers are freed on their own. Without that the
            // pictures stay in GPU memory after the player is gone.
            for (auto p : c.pointer) if (p) cu->MemFree(p);
            for (auto m : c.memory) if (m) cu->DestroyExternalMemory(m);
        }
        c.event.clear(), c.memory.clear(), c.pointer.clear(), c.copied.clear();
        c.imported = false;
    }

    void retire(std::unique_ptr<Player> &c) {
        if (!c) return;
        drop_cuda(*c);
        c->session->stop();
        retired.push_back(std::move(c));
    }

    bool find_gpu(int ordinal) {
        if (cuda_ordinal == ordinal) return true;
        auto *cu = cuda_api();
        CUdevice dev;
        CUuuid id;
        if (!cu) {
            error = "AZ10 playback here needs an NVIDIA GPU and driver.";
            return false;
        }
        if (cu->DeviceGet(&dev, std::max(ordinal, 0)) != CUDA_SUCCESS || cu->DeviceGetUuid(&id, dev) != CUDA_SUCCESS) {
            error = "TouchDesigner is not running on an NVIDIA GPU. Pick the NVIDIA GPU for TouchDesigner in Windows graphics settings.";
            return false;
        }
        std::memcpy(uuid.data(), &id, uuid.size());
        cuda_ordinal = ordinal;
        return true;
    }

    // Lets go of buffers that left the screen and whose last copy is done.
    void collect(Player &c) {
        auto *cu = cuda_api();
        ContextScope scope(context);
        for (size_t i = 0; i < c.held.size(); ++i) {
            if (!c.held[i] || int(i) == c.shown) continue;
            // Only a confirmed finish counts. Anything else could let a newer
            // picture overwrite one the GPU has yet to copy. The age limit
            // keeps playback alive if the driver stops answering.
            if (i < c.copied.size() && c.copied[i] && clock.cooks - c.copied[i] < 60 &&
                cu->EventQuery(c.event[i]) != CUDA_SUCCESS) continue;
            c.held[i] = false;
            c.session->release(int(i));
        }
    }

    // Turns a fresh hold from the session into our single one.
    void keep(Player &c, int slot) {
        if (slot < 0) return;
        if (c.held[size_t(slot)]) c.session->release(slot);
        c.held[size_t(slot)] = true;
    }

    void update(const az_params &p, az_output &out);
    void copy(CUarray array);
    bool import(Player &c);
    CUresult convert(Player &c, size_t slot, CUarray array);
    void choose(const az_params &p);
    void publish(const az_params &p, double raw);
};

void az_movie::update(const az_params &p, az_output &out) {
    error.clear();
    warning.clear();
    pick = -1;
    ++clock.cooks;
    clock.velocity = 0;
    clock.speed = p.speed;
    clock.timeline_rate = p.rate;
    clock.wait = p.wait;
    blank_format = std::clamp(p.format, 0, 2);
    out = {8, 8, 0, 0, blank_format};

    std::erase_if(retired, [](auto &c) { return c->session->finished(); });

    const std::string path = p.file ? p.file : "";
    if (path.empty()) {
        retire(current), retire(next);
        wanted_path.clear();
        return;
    }
    if (!find_gpu(p.cuda_device)) return;

    Options o;
    o.format = std::clamp(p.format, 0, 2);
    o.premultiply = p.premultiply;
    o.flip = p.flip;
    o.lookahead = std::clamp(p.lookahead, 1, 16);
    o.uuid = uuid;
    o.share = direct;
    o.planes = planes;
    if (path != wanted_path || !(o == wanted) || reload) {
        // A new path or Reload starts over. New options keep the playhead.
        retire(next);
        next = std::make_unique<Player>(std::make_unique<Session>(path, o));
        if (path != wanted_path || reload) position = p.cue_frame, dropped = loops = 0, primed = false;
        wanted_path = path;
        wanted = o;
        reload = false;
    }
    // Until the picture is up, let the sound get ready at the start point.
    if (next && !primed) clock.position = clock.duration = 0;

    // The old clip stays on screen until the new one has a picture to show.
    if (next) {
        Session &s = *next->session;
        if (p.wait) for (int i = 0; i < 10000 && s.status() == Session::Opening; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (s.status() == Session::Error) {
            error = s.error();
            retire(current);
            return;
        }
        if (s.status() == Session::Open) {
            device = current_device();
            const int64_t n = s.clip().length;
            const int64_t f = std::clamp(int64_t(std::floor(position + 1e-6)), int64_t(0), n - 1);
            s.want({f, (f + 1) % n});
            int slot = p.wait ? s.acquire(f, 10000) : -1;
            if (slot < 0) slot = s.acquire_near(f, INT64_MAX);
            if (slot >= 0) {
                s.release(slot);
                retire(current);
                current = std::move(next);
                current->held.assign(s.slots().size(), false);
            } else {
                error = s.error();
            }
        }
    }
    if (!current) return;
    // Mid-switch to another file: freeze the old clip on its last picture.
    if (next && next->session->path() != current->session->path()) pick = current->shown;
    else choose(p);
    if (!direct) warning = "Pictures go through system memory because the GPU refused to share them (" + cuda_error + ").";

    const Clip &c = current->session->clip();
    version = c.version;
    out.width = c.width;
    out.height = c.height;
    out.aspect_x = float(c.width * c.sar);
    out.aspect_y = float(c.height);
    out.format = current->session->options().format;
}

void az_movie::choose(const az_params &p) {
    Session &s = *current->session;
    const Clip &clip = s.clip();
    const double n = double(clip.length);
    const double rate = p.rate > 0 ? p.rate : 60;
    const double tick = clip.rate / rate * p.speed;  // clip frames per timeline frame
    double step = tick;

    if (p.mode == AZ_MODE_INDEX) {
        if (p.index != last_index) index_step = p.index - last_index;
        last_index = p.index;
        step = std::fabs(index_step) > 8 ? 1 : index_step;
        position = p.index;
    } else if (p.mode == AZ_MODE_TIMELINE) {
        position = p.cue_frame + (p.timeline_frame - 1) * tick;
    } else if (p.cue || cue_pulse) {
        position = p.cue_frame;
    } else if (p.play && primed) {
        position += tick * p.delta_frames;
    }
    cue_pulse = false;
    const double raw = position;

    // Positions a hair under a whole frame belong to that frame.
    auto whole = [&](double x) {
        x = std::floor(x + 1e-6);
        return int64_t(p.loop ? wrap(x, n) : std::clamp(x, 0.0, n - 1));
    };
    const int64_t frame = whole(position);
    if (p.mode == AZ_MODE_SEQUENTIAL) {
        if (p.loop) {
            if (position >= n || position < 0) loops += std::fabs(std::floor(position / n));
            position = wrap(position, n);
        } else {
            position = std::clamp(position, 0.0, n);
        }
    }

    // Work out what the next cooks will ask for, across the loop point.
    std::vector<int64_t> want{frame};
    if (std::fabs(step) < 1e-9) step = 1;
    double x = p.mode == AZ_MODE_SEQUENTIAL ? position : p.mode == AZ_MODE_INDEX ? p.index : position;
    const size_t ahead = size_t(s.options().lookahead) + 1;
    for (int i = 0; want.size() < ahead && i < 512; ++i) {
        x += step;
        const int64_t f = whole(x);
        if (std::find(want.begin(), want.end(), f) == want.end()) want.push_back(f);
    }
    s.want(want);

    collect(*current);
    // A jump is a sudden change in how far the playhead moves, other than by
    // looping or a skipped cook. Steady playback at any speed never waits.
    const double moved = raw - last_raw, size = 2 * std::max(1., std::fabs(tick * p.delta_frames));
    const bool jumped = primed && std::fabs(moved - last_moved) > size && std::fabs(std::fabs(moved) - n) > size &&
                        std::fabs(std::fabs(last_moved) - n) > size;
    last_moved = moved;
    pick = s.acquire(frame, p.wait ? 10000 : jumped ? jump_wait() : 0);
    if (pick >= 0) {
        primed = true;
        keep(*current, pick);
    } else {
        warning = s.error();
        if (primed) ++dropped;
        // Late: show the closest finished picture rather than going back.
        const int64_t limit = current->shown >= 0 ? std::llabs(s.frame_of(current->shown) - frame) : INT64_MAX;
        pick = s.acquire_near(frame, limit);
        keep(*current, pick);
        if (pick < 0) pick = current->shown;
    }
    publish(p, raw);
}

// Tells the sound where the playhead is and how fast it is moving.
void az_movie::publish(const az_params &p, double raw) {
    const Clip &clip = current->session->clip();
    const double n = double(clip.length);
    const double step = raw - last_raw;
    last_raw = raw;
    double velocity = 0;
    if (p.mode == AZ_MODE_SEQUENTIAL) {
        const bool ended = !p.loop && (p.speed > 0 ? position >= n : position <= 0);
        velocity = p.play && !p.cue && !ended ? p.speed : 0;
    } else if (p.mode == AZ_MODE_TIMELINE) {
        // Any movement counts, so scrubbing or looping the timeline realigns.
        velocity = step != 0 && (p.loop || (raw >= 0 && raw < n)) ? p.speed : 0;
    } else {
        // The index comes from the user's network. Average the last few steps,
        // since whole-number indexes move unevenly, and skip over jumps.
        const double frames = p.delta_frames > 0 ? p.delta_frames : 1;
        moves[move_count++ % moves.size()] = std::fabs(step) > 8 * frames ? NAN : step / frames;
        double sum = 0;
        int used = 0, still = 0;
        for (size_t i = 0; i < std::min(move_count, moves.size()); ++i)
            if (!std::isnan(moves[i])) sum += moves[i], ++used;
        for (size_t i = 0; i < std::min<size_t>(move_count, 4); ++i) still += moves[(move_count - 1 - i) % moves.size()] == 0;
        if (used && still < 4) velocity = sum / used / (clip.rate / (p.rate > 0 ? p.rate : 60));
        if (std::fabs(std::fabs(velocity) - 1) < 0.03) velocity = velocity < 0 ? -1 : 1;
        if (!p.loop && (raw < 0 || raw >= n)) velocity = 0;
    }
    if (p.mode != AZ_MODE_INDEX) move_count = 0;
    clock.position = (p.loop ? wrap(raw, n) : std::clamp(raw, 0.0, n)) / clip.rate;
    clock.velocity = primed ? velocity : 0;
    clock.duration = n / clip.rate;
    clock.loop = p.loop;
    clock.tolerance = p.mode == AZ_MODE_INDEX ? 2.5 / clip.rate : 0;
}

bool az_movie::import(Player &c) {
    auto *cu = cuda_api();
    const auto &slots = c.session->slots();
    c.memory.assign(slots.size(), nullptr);
    c.pointer.assign(slots.size(), 0);
    c.event.assign(slots.size(), nullptr);
    c.copied.assign(slots.size(), 0);
    c.imported = true;
    auto check = [&](CUresult r, const char *what) {
        if (r == CUDA_SUCCESS) return true;
        const char *name = nullptr;
        cu->GetErrorName(r, &name);
        cuda_error = std::string(what) + ": " + (name ? name : "unknown error");
        return false;
    };
    for (size_t i = 0; i < slots.size(); ++i) {
        if (!check(cu->EventCreate(&c.event[i], 0), "cuEventCreate")) return false;
        if (!c.session->shared()) continue;
        const pl_shared_mem &m = slots[i].buf->shared_mem;
        CUDA_EXTERNAL_MEMORY_HANDLE_DESC hd{};
#ifdef _WIN32
        hd.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
        hd.handle.win32.handle = m.handle.handle;
#else
        hd.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
        hd.handle.fd = dup(m.handle.fd);  // CUDA takes ownership of the number
#endif
        hd.size = m.size;
        if (!check(cu->ImportExternalMemory(&c.memory[i], &hd), "cuImportExternalMemory")) return false;
        CUDA_EXTERNAL_MEMORY_BUFFER_DESC bd{};
        bd.offset = m.offset;
        bd.size = slots[i].buf->params.size;
        if (!check(cu->GetMappedBuffer(&c.pointer[i], c.memory[i], &bd), "cuExternalMemoryGetMappedBuffer")) return false;
    }
    return true;
}

// Turns the shared planes into the output texture, with nothing in between.
CUresult az_movie::convert(Player &c, size_t slot, CUarray array) {
    auto *cu = cuda_api();
    if (!module || module_context != context) {
        module = nullptr, kernel = nullptr;
        CUresult r = cu->ModuleLoadData(&module, kConvertPtx);
        if (r == CUDA_SUCCESS) r = cu->ModuleGetFunction(&kernel, module, "az_to_surface");
        if (r != CUDA_SUCCESS) return r;
        module_context = context;
    }
    sweep(false);
    CUDA_RESOURCE_DESC d{};
    d.resType = CU_RESOURCE_TYPE_ARRAY;
    d.res.array.hArray = array;
    Surface s{};
    CUresult r = cu->SurfObjectCreate(&s.id, &d);
    if (r != CUDA_SUCCESS) return r;
    r = cu->EventCreate(&s.done, 0);
    if (r != CUDA_SUCCESS) {
        cu->SurfObjectDestroy(s.id);
        return r;
    }
    az_convert k = c.session->slots()[slot].look;
    k.luma = c.pointer[slot];
    k.chroma = k.luma + c.session->chroma_offset();
    k.alpha = c.session->clip().alpha ? k.luma + c.session->alpha_offset() : 0;
    k.surface = s.id;
    void *params[] = {&k};
    r = cu->LaunchKernel(kernel, unsigned(k.width + 31) / 32, unsigned(k.height + 7) / 8, 1, 32, 8, 1, 0, nullptr, params, nullptr);
    if (r == CUDA_SUCCESS) r = cu->EventRecord(s.done, nullptr);
    surfaces.push_back(s);
    return r;
}

void az_movie::copy(CUarray array) {
    auto *cu = cuda_api();
    if (!cu || !array) return;
    CUcontext now = nullptr;
    if (cu->CtxGetCurrent(&now) == CUDA_SUCCESS && now) context = now;

    CUDA_MEMCPY2D m{};
    m.dstMemoryType = CU_MEMORYTYPE_ARRAY;
    m.dstArray = array;
    static const uint8_t blank[8 * 8 * 8]{};
    if (!current || pick < 0) {
        const size_t bpp = blank_format == AZ_FMT_BGRA8 ? 4 : 8;
        m.srcMemoryType = CU_MEMORYTYPE_HOST;
        m.srcHost = blank;
        m.srcPitch = m.WidthInBytes = 8 * bpp;
        m.Height = 8;
        cu->Memcpy2DAsync(&m, nullptr);
        return;
    }

    Player &c = *current;
    if (!c.imported && !import(c)) {
        if (c.session->shared()) {
            // Reopen with buffers in system memory. Slower, but it works
            // whenever a CUDA copy works at all.
            direct = false;
            drop_cuda(c);
            c.imported = true;  // do not try this session again
        }
        error = "CUDA: " + cuda_error;
    }
    if (c.event.empty() || !c.event[size_t(pick)]) return;

    const Clip &clip = c.session->clip();
    const pl_buf buf = c.session->slots()[size_t(pick)].buf;
    if (c.session->shared()) {
        m.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        m.srcDevice = c.pointer[size_t(pick)];
    } else {
        m.srcMemoryType = CU_MEMORYTYPE_HOST;
        m.srcHost = buf->data;
    }
    m.srcPitch = c.session->pitch();
    m.WidthInBytes = size_t(clip.width) * (c.session->options().format == 2 ? 4 : 8);
    m.Height = clip.height;
    CUresult r;
    if (c.session->planar()) {
        r = convert(c, size_t(pick), array);
        if (r != CUDA_SUCCESS) {  // open the clip again and copy finished pictures instead
            const char *name = nullptr;
            cu->GetErrorName(r, &name);
            notes = std::string("CUDA conversion: ") + (name ? name : "unknown error");
            planes = false;
            return;
        }
    } else {
        r = cu->Memcpy2DAsync(&m, nullptr);
    }
    if (r == CUDA_SUCCESS) r = cu->EventRecord(c.event[size_t(pick)], nullptr);
    if (r != CUDA_SUCCESS) {
        const char *name = nullptr;
        cu->GetErrorName(r, &name);
        error = std::string("CUDA could not copy the picture: ") + (name ? name : "unknown error");
    }
    c.copied[size_t(pick)] = clock.cooks;
    c.shown = pick;
}

// --- C interface -----------------------------------------------------------
// Nothing may throw into TouchDesigner.

az_movie *az_movie_create(void) {
    try { return new az_movie; } catch (...) { return nullptr; }
}

void az_movie_destroy(az_movie *m) { delete m; }
void az_movie_cue_pulse(az_movie *m) { if (m) m->cue_pulse = true; }
void az_movie_reload(az_movie *m) { if (m) m->reload = true; }

void az_movie_update(az_movie *m, const az_params *p, az_output *out) {
    *out = {8, 8, 0, 0, p->format};
    if (!m) return;
    try {
        m->timing.start(p->delta_frames);
        m->logging = p->log;
        m->dropped_before = m->dropped;
        m->update(*p, *out);
    } catch (const std::exception &e) {
        m->error = e.what();
    }
}

void az_movie_copy(az_movie *m, void *cuda_array) {
    if (!m) return;
    try {
        m->copy(static_cast<CUarray>(cuda_array));
        Session *s = m->current ? m->current->session.get() : nullptr;
        m->timing.finish(int(std::max(0., m->dropped - m->dropped_before)), s ? s->ready_ahead() : 0);
        m->timing.log(m->logging && s, m->wanted_path.c_str(), s ? s->decode_ms() : 0);
    } catch (const std::exception &e) {
        m->error = e.what();
    }
}

const char *az_movie_error(const az_movie *m) { return m ? m->error.c_str() : "Out of memory."; }
const char *az_movie_warning(const az_movie *m) { return m ? m->warning.c_str() : ""; }

const char *az_movie_notes(const az_movie *m) { return m ? m->notes.c_str() : ""; }

const char *az_movie_summary(az_movie *m) {
    if (!m || !m->current) return "AZ10 Movie In: no movie loaded";
    static const char *grid[] = {"RGB 4:4:4", "YUV 4:4:4", "YUV 4:2:2", "YUV 4:2:0"};
    const Clip &c = m->current->session->clip();
    char text[256];
    std::snprintf(text, sizeof text, "AZ10 v%d%s%s\n%u x %u at %.3f fps, %lld frames\nDecode %.2f ms, %s", c.version,
                  c.grid >= 0 && c.grid < 4 ? " " : "", c.grid >= 0 && c.grid < 4 ? grid[c.grid] : "", c.width, c.height,
                  c.rate, (long long) c.length, m->current->session->decode_ms(),
                  m->current->session->planar() ? "straight to the texture" : m->current->session->shared() ? "shared on the GPU" : "through system memory");
    m->summary = text;
    az_info i;
    az_movie_get_info(m, &i);
    std::snprintf(text, sizeof text,
                  "\nLast 10 s: %.0f late pictures, TouchDesigner skipped %.0f frames\nLongest gap between cooks %.1f ms, this node %.1f ms",
                  i.recent_late, i.td_skipped, i.longest_gap, i.node_ms);
    m->summary += text;
    return m->summary.c_str();
}

void az_movie_get_clock(az_movie *m, az_clock *out) {
    const uint32_t size = std::min<uint32_t>(out->size, sizeof(az_clock));
    az_clock c = m ? m->clock : az_clock{};
    c.path = m ? m->wanted_path.c_str() : "";
    c.size = size;
    std::memcpy(out, &c, size);
}

void az_movie_get_info(az_movie *m, az_info *info) {
    *info = {};
    if (!m || !m->current) return;
    Session &s = *m->current->session;
    const Clip &c = s.clip();
    info->open = 1;
    info->frame = m->current->shown >= 0 ? double(s.frame_of(m->current->shown)) : 0;
    info->length = double(c.length);
    info->rate = c.rate;
    info->width = c.width;
    info->height = c.height;
    info->alpha = c.alpha;
    info->ready_ahead = s.ready_ahead();
    info->dropped = m->dropped;
    info->decode_ms = s.decode_ms();
    info->loops = m->loops;
    info->gpu_direct = s.shared();
    info->version = c.version;
    info->direct_pictures = double(s.direct_pictures());
    info->least_ahead = 99;
    m->timing.recent(10000, [&](const Timing::Cook &k) {
        info->td_skipped += k.skipped, info->recent_late += k.late;
        info->longest_gap = std::max(info->longest_gap, k.gap);
        info->node_ms = std::max(info->node_ms, k.node);
        info->least_ahead = std::min(info->least_ahead, double(k.ahead));
    });
    info->td_skipped_total = m->timing.total_skipped;
}
