// SPDX-License-Identifier: MIT
#include "session.h"
#include "gpu/decode_internal.h"
extern "C" {
#include <libavutil/frame.h>
}
#include "file_io.h"
#include <libplacebo/shaders/custom.h>

#include <algorithm>
#include <map>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
}

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {

constexpr uint32_t kTag = 0x30315a41;  // 'AZ10'
constexpr int kHeader = 32;

PFN_vkGetInstanceProcAddr vulkan_loader() {
#ifdef _WIN32
    static HMODULE lib = LoadLibraryW(L"vulkan-1.dll");
    return lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                     reinterpret_cast<void *>(GetProcAddress(lib, "vkGetInstanceProcAddr"))) : nullptr;
#else
    static void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
    return lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr")) : nullptr;
#endif
}

// Compiled shaders are kept between runs, so only the first clip ever opened
// on a machine pays for compiling them.
std::string cache_path() {
#ifdef _WIN32
    wchar_t dir[32768];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, DWORD(std::size(dir)));
    if (!n || n >= std::size(dir)) return {};
    std::wstring w = std::wstring(dir) + L"\\AZ10 for TouchDesigner";
    CreateDirectoryW(w.c_str(), nullptr);
    w += L"\\shaders.cache";
    int m = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(m > 0 ? m - 1 : 0, '\0');
    if (m > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), m, nullptr, nullptr);
    return s;
#else
    const char *p = std::getenv("AZ10TD_CACHE");
    return p ? p : "";
#endif
}

}  // namespace

struct Device {
    pl_log log = nullptr;
    pl_vk_inst instance = nullptr;
    pl_vulkan vk = nullptr;
    pl_cache cache = nullptr;
    std::array<uint8_t, 16> uuid{};
    std::mutex cache_mutex;
    uint64_t saved = 0;
    std::string messages;
    std::mutex log_mutex;

    explicit Device(const std::array<uint8_t, 16> &id) : uuid(id) {
        pl_log_params lp{};
        lp.log_level = PL_LOG_ERR;
        lp.log_priv = this;
        lp.log_cb = [](void *priv, pl_log_level, const char *msg) {
            auto *d = static_cast<Device *>(priv);
            std::lock_guard lock(d->log_mutex);
            if (d->messages.size() < 600) (d->messages += msg) += "; ";
        };
        log = pl_log_create(PL_API_VER, &lp);
        auto loader = vulkan_loader();
        if (!loader) throw std::runtime_error("Vulkan is not installed. Update the NVIDIA driver.");
        pl_vk_inst_params ip = pl_vk_inst_default_params;
        ip.get_proc_addr = loader;
        instance = pl_vk_inst_create(log, &ip);
        if (instance) {
            pl_vulkan_params vp = pl_vulkan_default_params;
            vp.instance = instance->instance;
            vp.get_proc_addr = loader;
            std::copy(uuid.begin(), uuid.end(), vp.device_uuid);
            // Decoding runs at low GPU priority: TouchDesigner's own drawing
            // goes first, and the pictures decoded ahead cover the wait.
            static const char *const background[] = {VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME};
            vp.opt_extensions = background;
            vp.num_opt_extensions = 1;
            vk = pl_vulkan_create(log, &vp);
            if (!vk) {  // a driver that refuses the priority
                vp.num_opt_extensions = 0;
                vk = pl_vulkan_create(log, &vp);
            }
        }
        if (!vk) {
            std::string text = "Could not open the GPU TouchDesigner uses through Vulkan: " + messages;
            destroy();
            throw std::runtime_error(text);
        }
        pl_cache_params cp{};
        cp.log = log;
        cp.max_total_size = 64 << 20;
        cache = pl_cache_create(&cp);
        const auto path = cache_path();
        if (FILE *f = path.empty() ? nullptr : az_open_file(path, false)) {
            pl_cache_load_file(cache, f);
            std::fclose(f);
        }
        saved = pl_cache_signature(cache);
        pl_gpu_set_cache(vk->gpu, cache);
    }
    ~Device() { destroy(); }

    void save_cache() {
        std::lock_guard lock(cache_mutex);
        const uint64_t now = pl_cache_signature(cache);
        if (now == saved) return;
        const auto path = cache_path();
        if (path.empty()) return;
        // Write beside the old file, then swap, so a crash cannot leave half a cache.
        const auto temp = path + ".new";
        FILE *f = az_open_file(temp, true);
        if (!f) return;
        pl_cache_save_file(cache, f);
        const bool ok = std::fflush(f) == 0 && !std::ferror(f);
        std::fclose(f);
#ifdef _WIN32
        if (ok && MoveFileExW(az_wide(temp).c_str(), az_wide(path).c_str(), MOVEFILE_REPLACE_EXISTING)) saved = now;
#else
        if (ok && std::rename(temp.c_str(), path.c_str()) == 0) saved = now;
#endif
    }

    void destroy() {
        if (vk) pl_gpu_set_cache(vk->gpu, nullptr);
        pl_vulkan_destroy(&vk);
        pl_vk_inst_destroy(&instance);
        pl_cache_destroy(&cache);
        pl_log_destroy(&log);
    }

    std::string take_messages() {
        std::lock_guard lock(log_mutex);
        return std::exchange(messages, {});
    }
};

namespace {
std::mutex device_mutex;
std::weak_ptr<Device> device_shared;

std::shared_ptr<Device> get_device(const std::array<uint8_t, 16> &uuid) {
    std::lock_guard lock(device_mutex);
    auto d = device_shared.lock();
    if (!d || d->uuid != uuid) {
        d = std::make_shared<Device>(uuid);
        device_shared = d;
    }
    return d;
}
}  // namespace

std::shared_ptr<Device> current_device() {
    std::lock_guard lock(device_mutex);
    return device_shared.lock();
}

namespace {
struct Pass { std::string name; double average = 0; int calls = 0; };
std::mutex profile_mutex;
std::map<uint64_t, Pass> profile;
void profile_pass(void *, const pl_dispatch_info *i) {
    std::lock_guard lock(profile_mutex);
    Pass &p = profile[i->signature];
    p.name = i->shader->description;
    ++p.calls;
    if (i->num_samples) p.average = double(i->average) / 1e6;
}
}  // namespace

void az_profile_reset() {
    std::lock_guard lock(profile_mutex);
    profile.clear();
}

std::string az_profile_text(int pictures) {
    std::lock_guard lock(profile_mutex);
    std::string out;
    double sum = 0;
    char line[200];
    for (auto &[id, p] : profile) {
        const double ms = p.average * p.calls / std::max(1, pictures);
        sum += ms;
        std::snprintf(line, sizeof line, "    %-44s %6.3f ms  x%.2f\n", p.name.c_str(), ms, double(p.calls) / std::max(1, pictures));
        if (ms >= 0.0005) out += line;
    }
    std::snprintf(line, sizeof line, "    %-44s %6.3f ms\n", "all shader passes, one picture", sum);
    return out + line;
}

Session::Session(std::string path, const Options &options) : path_(std::move(path)), options_(options) {
    thread_ = std::thread(&Session::run, this);
}

Session::~Session() {
    stop();
    if (thread_.joinable()) thread_.join();
}

void Session::stop() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    work_.notify_all();
    ready_.notify_all();
}

std::string Session::error() const {
    std::lock_guard lock(mutex_);
    return error_;
}

void Session::fail(std::string text) {
    std::lock_guard lock(mutex_);
    if (error_.empty()) error_ = std::move(text);
}

void Session::run() {
    try {
        open();
        status_.store(Open, std::memory_order_release);
        loop();
    } catch (const std::exception &e) {
        fail(e.what());
        status_.store(Error, std::memory_order_release);
        ready_.notify_all();
        std::unique_lock lock(mutex_);
        work_.wait(lock, [&] { return stop_; });
    }
    close();
    finished_.store(true, std::memory_order_release);
}

void Session::open() {
    AVFormatContext *fmt = nullptr;
    // "file:" keeps FFmpeg from reading a drive letter or colon as a protocol.
    int err = avformat_open_input(&fmt, ("file:" + path_).c_str(), av_find_input_format("mov"), nullptr);
    if (err < 0) {
        char text[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(err, text, sizeof text);
        throw std::runtime_error("Could not open " + path_ + ": " + text);
    }
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext *)> guard(
        fmt, [](AVFormatContext *f) { avformat_close_input(&f); });

    AVStream *st = nullptr;
    for (unsigned i = 0; i < fmt->nb_streams && !st; ++i)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
            fmt->streams[i]->codecpar->codec_tag == kTag) st = fmt->streams[i];
    if (!st) throw std::runtime_error("This movie has no AZ10 video track. Use a Movie File In TOP for other codecs.");

    const int count = avformat_index_get_entries_count(st);
    samples_.reserve(count);
    int64_t first = 0, last = 0;
    for (int i = 0; i < count; ++i) {
        const AVIndexEntry *e = avformat_index_get_entry(st, i);
        if (e->size < kHeader) throw std::runtime_error("The movie's frame table is damaged.");
        if (!i) first = e->timestamp;
        last = e->timestamp;
        samples_.push_back({e->pos, e->size});
    }
    if (samples_.empty()) throw std::runtime_error("The movie has no frames.");

    clip_.length = int64_t(samples_.size());
    clip_.width = uint32_t(st->codecpar->width);
    clip_.height = uint32_t(st->codecpar->height);
    // The whole track is constant rate, so the frame table is the exact source.
    if (count > 1 && last > first) clip_.rate = (count - 1) / ((last - first) * av_q2d(st->time_base));
    else if (st->r_frame_rate.num > 0) clip_.rate = av_q2d(st->r_frame_rate);
    else clip_.rate = 60;
    const AVRational sar = st->sample_aspect_ratio.num > 0 ? st->sample_aspect_ratio : st->codecpar->sample_aspect_ratio;
    if (sar.num > 0 && sar.den > 0) clip_.sar = av_q2d(sar);

    file_ = az_open_file(path_, false);
    if (!file_) throw std::runtime_error("Could not read " + path_);
    std::setvbuf(file_, nullptr, _IONBF, 0);  // one read per picture, straight from the OS cache
    uint8_t head[kHeader];
    if (!az_seek_file(file_, samples_[0].pos) || std::fread(head, 1, kHeader, file_) != kHeader)
        throw std::runtime_error("Could not read the first picture.");
    clip_.version = int(AV_RL32(head + 4));
    clip_.grid = head[24];
    clip_.alpha = clip_.version == 5;
    if (AV_RL32(head + 8) != clip_.width || AV_RL32(head + 12) != clip_.height)
        throw std::runtime_error("The picture size does not match the movie header.");

    device_ = get_device(options_.uuid);
    pl_gpu gpu = device_->vk->gpu;
    if (clip_.width > gpu->limits.max_tex_2d_dim || clip_.height > gpu->limits.max_tex_2d_dim)
        throw std::runtime_error("This picture is larger than the GPU supports (" +
                                 std::to_string(gpu->limits.max_tex_2d_dim) + " pixels per side).");
    decoder_ = az10_gpu_create(gpu, device_->log);
    dispatch_ = pl_dispatch_create(device_->log, gpu);
    if (!decoder_ || !dispatch_) throw std::runtime_error("The GPU cannot run the AZ10 decoder.");
    if (std::getenv("AZ10TD_PROFILE")) {
        pl_dispatch_callback(az10_gpu_dispatch(decoder_), nullptr, profile_pass);
        pl_dispatch_callback(dispatch_, nullptr, profile_pass);
    }

    const size_t bpp = options_.format == 2 ? 4 : 8;
    pitch_ = (clip_.width * bpp + 255) & ~size_t(255);
    pl_buf_params bp{};
    bp.size = pitch_ * clip_.height;
    bp.storable = true;
#ifdef _WIN32
    const pl_handle_type handle = PL_HANDLE_WIN32;
#else
    const pl_handle_type handle = PL_HANDLE_FD;
#endif
    shared_ = options_.share && (gpu->export_caps.buf & handle);
    if (shared_ && options_.planes) {
        const size_t planes = az10_gpu_planes_size(int(clip_.width), int(clip_.height), unsigned(clip_.grid), &chroma_offset_);
        if (planes) {
            planar_ = true;
            bp.size = planes;
            if (clip_.alpha) {
                alpha_offset_ = (planes + 255) & ~size_t(255);
                alpha_pitch_ = (clip_.width * 2 + 255) & ~size_t(255);
                bp.size = alpha_offset_ + alpha_pitch_ * clip_.height;
            }
        }
    }
    if (shared_) {
        bp.export_handle = handle;
        bp.memory_type = PL_BUF_MEM_DEVICE;
    } else {
        bp.host_mapped = bp.host_readable = true;
        bp.memory_type = PL_BUF_MEM_HOST;
    }
    if (bp.size > gpu->limits.max_ssbo_size) throw std::runtime_error("This picture is too large for one GPU buffer.");
    // One extra buffer is on screen and one more may still be copying.
    std::vector<Slot> slots(size_t(std::clamp(options_.lookahead, 1, 16)) + 2);
    for (auto &s : slots) {
        s.buf = pl_buf_create(gpu, &bp);
        if (!s.buf) {
            for (auto &t : slots) pl_buf_destroy(gpu, &t.buf);
            throw std::runtime_error("Out of GPU memory for the frame buffers. Lower Read Ahead or close other clips. " +
                                     device_->take_messages());
        }
    }
    slots_ = std::move(slots);
}

void Session::close() {
    if (device_) {
        pl_gpu gpu = device_->vk->gpu;
        pl_gpu_finish(gpu);
        for (auto &s : slots_) pl_buf_destroy(gpu, &s.buf);
        pl_dispatch_destroy(&dispatch_);
        az10_gpu_destroy(&decoder_);
        // Other clips keep the device open, so hand this clip's memory back now.
        // libplacebo releases idle blocks after 32 flushes.
        for (int i = 0; i < 40; ++i) pl_gpu_flush(gpu);
        device_->save_cache();
        device_.reset();
    }
    if (file_) std::fclose(std::exchange(file_, nullptr));
}

void Session::loop() {
    int decoded = 0;
    for (;;) {
        Slot *slot = nullptr;
        int64_t frame = -1;
        {
            std::unique_lock lock(mutex_);
            work_.wait(lock, [&] {
                if (stop_) return true;
                for (int64_t f : want_) {
                    if (std::any_of(slots_.begin(), slots_.end(), [&](const Slot &s) {
                            return s.frame == f && s.state != Slot::Free; })) continue;
                    // Reuse a buffer nobody shows and nobody is waiting for.
                    for (auto &s : slots_) {
                        if (s.holds || (s.state != Slot::Free &&
                                        std::find(want_.begin(), want_.end(), s.frame) != want_.end())) continue;
                        slot = &s;
                        frame = f;
                        s.state = Slot::Busy;
                        s.frame = f;
                        return true;
                    }
                    return false;
                }
                return false;
            });
            if (stop_) return;
        }
        const auto begin = std::chrono::steady_clock::now();
        const bool ok = decode(frame, *slot);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        const double old = decode_ms_.load(std::memory_order_relaxed);
        decode_ms_.store(decoded ? old * 0.9 + ms * 0.1 : ms, std::memory_order_relaxed);
        {
            std::lock_guard lock(mutex_);
            slot->state = ok ? Slot::Ready : Slot::Failed;
        }
        ready_.notify_all();
        if (++decoded == 1) decode_ms_.store(0, std::memory_order_relaxed);  // includes shader setup
        if (decoded == 60) device_->save_cache();
    }
}

bool Session::decode(int64_t frame, Slot &slot) {
    const Sample s = samples_[size_t(frame)];
    AVPacket *packet = av_packet_alloc();
    std::unique_ptr<AVPacket, void (*)(AVPacket *)> guard(packet, [](AVPacket *p) { av_packet_free(&p); });
    const std::string name = "Frame " + std::to_string(frame);
    if (!packet || av_new_packet(packet, s.size) < 0) return fail(name + ": out of memory."), false;
    if (!az_seek_file(file_, s.pos) || std::fread(packet->data, 1, size_t(s.size), file_) != size_t(s.size))
        return fail(name + ": could not be read from disk."), false;
    if (AV_RL32(packet->data + 8) != clip_.width || AV_RL32(packet->data + 12) != clip_.height)
        return fail(name + ": its size differs from the rest of the movie."), false;

    az10_gpu_packet *prepared = az10_gpu_prepare_av(packet);
    if (!prepared) return fail(name + ": damaged picture."), false;
    az10_gpu_image image{};
    pl_tex alpha = nullptr;
    // Most pictures are GPU2, which the decoder can write as planes itself.
    // Simple ones may use another profile and go through its textures.
    bool ok = false, direct = planar_ && direct_planes_ && !std::memcmp(prepared->frame->opaque_ref->data + 20, "GPU2", 4);
    if (direct) {
        az10_gpu_set_planes(decoder_, slot.buf);
        ok = az10_gpu_render_alpha(decoder_, prepared, &image, &alpha);
        az10_gpu_set_planes(decoder_, nullptr);
        if (!ok) direct = direct_planes_ = false;
        else direct_pictures_.fetch_add(1, std::memory_order_relaxed);
    }
    if (!ok) ok = az10_gpu_render_alpha(decoder_, prepared, &image, &alpha);
    if (ok && planar_ && !direct) ok = copy_planes(image, slot.buf);
    az10_gpu_packet_free(&prepared);
    if (!ok || !(planar_ ? finish_planes(image, alpha, slot) : convert(image, alpha, slot.buf)))
        return fail(name + ": GPU decode failed. " + device_->take_messages()), false;

    pl_gpu gpu = device_->vk->gpu;
    if (shared_ && !pl_buf_export(gpu, slot.buf)) return fail(name + ": could not share the picture."), false;
    pl_gpu_flush(gpu);
    while (pl_buf_poll(gpu, slot.buf, 100'000'000))
        if (pl_gpu_is_failed(gpu)) return fail("The GPU stopped responding."), false;
    return true;
}

namespace {
// Colour constants for both conversions. Codes follow AVColorSpace.
struct Colour { double kr, kg, kb, ys, yo, cs, co; };
Colour colour_of(const az10_gpu_image &image, double scale) {
    const bool full = image.color_range == 2;
    double kr = 0.2126, kb = 0.0722;
    if (image.colorspace == 5 || image.colorspace == 6) kr = 0.299, kb = 0.114;
    if (image.colorspace == 7) kr = 0.212, kb = 0.087;
    if (image.colorspace == 9 || image.colorspace == 10) kr = 0.2627, kb = 0.0593;
    return {kr, 1 - kr - kb, kb, full ? scale / 1023 : scale / 876, full ? 0 : 64.0 / 876,
            full ? scale / 1023 : scale / 896, full ? 512.0 / 1023 : 512.0 / 896};
}
}  // namespace

// Writes the decoder's textures in the layout az10_gpu_set_planes uses.
bool Session::copy_planes(const az10_gpu_image &image, pl_buf out) {
    if (!image.chroma) return false;
    const int w = (int(clip_.width) + 15) & ~15, h = (int(clip_.height) + 7) & ~7;
    char code[1200];
    std::snprintf(code, sizeof code,
        "int x = int(gl_GlobalInvocationID.x), band = int(gl_GlobalInvocationID.y);\n"
        "ivec2 top = textureSize(az_luma, 0) - 1, end = textureSize(az_chroma, 0) - 1;\n"
        "uvec4 a = uvec4(0u), b = uvec4(0u), c = uvec4(0u);\n"
        "for (int i = 0; i < 8; ++i) {\n"
        "  uint s = uint((i & 1) * 16), y = uint(texelFetch(az_luma, min(ivec2(x, band * 8 + i), top), 0).r * 65535.0 + 0.5) >> 6;\n"
        "  uvec2 uv = uvec2(texelFetch(az_chroma, min(ivec2(x, band * 8 + i), end), 0).rg * 65535.0 + 0.5) >> 6;\n"
        "  a[i >> 1] |= y << s;\n"
        "  if (i < 4) b[i] = uv.x | (uv.y << 16); else c[i - 4] = uv.x | (uv.y << 16);\n"
        "}\n"
        "if (x < %d) az_planes[band * %d + x] = a;\n"
        "if (x < %d) { int at = %d + (band * %d + x) * 2; az_planes[at] = b; az_planes[at + 1] = c; }\n",
        w, w, image.grid == 2 ? w / 2 : w, int(chroma_offset_ / 16), image.grid == 2 ? w / 2 : w);
    pl_buffer_var var{};
    var.var = pl_var_uvec4("az_planes");
    var.var.dim_a = int(out->params.size / 16);
    var.layout = pl_std430_layout(0, &var.var);
    pl_shader_desc desc[3]{};
    const pl_tex tex[] = {image.picture, image.chroma};
    const char *names[] = {"az_luma", "az_chroma"};
    for (int i = 0; i < 2; ++i) {
        desc[i].desc.name = names[i];
        desc[i].desc.type = PL_DESC_SAMPLED_TEX;
        desc[i].binding.object = tex[i];
        desc[i].binding.sample_mode = PL_TEX_SAMPLE_NEAREST;
    }
    desc[2].desc.name = "AzPlanes";
    desc[2].desc.type = PL_DESC_BUF_STORAGE;
    desc[2].desc.access = PL_DESC_ACCESS_WRITEONLY;
    desc[2].binding.object = out;
    desc[2].buffer_vars = &var;
    desc[2].num_buffer_vars = 1;
    pl_custom_shader cs{};
    cs.description = "AZ10 textures to planes";
    cs.compute = true;
    cs.compute_group_size[0] = 32;
    cs.compute_group_size[1] = 1;
    cs.body = code;
    cs.input = cs.output = PL_SHADER_SIG_NONE;
    cs.descriptors = desc;
    cs.num_descriptors = 3;
    pl_shader sh = pl_dispatch_begin(dispatch_);
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(dispatch_, &sh);
        return false;
    }
    pl_dispatch_compute_params dp{};
    dp.shader = &sh;
    dp.dispatch_size[0] = (w + 31) / 32;
    dp.dispatch_size[1] = h / 8;
    dp.dispatch_size[2] = 1;
    return pl_dispatch_compute(dispatch_, &dp);
}

// The planes are already in the shared buffer. Adds alpha and the recipe.
bool Session::finish_planes(const az10_gpu_image &image, pl_tex alpha, Slot &slot) {
    const Colour k = colour_of(image, 1);
    az_convert &c = slot.look;
    c = {};
    c.width = int(clip_.width), c.height = int(clip_.height);
    c.stride = (c.width + 15) & ~15;
    c.alpha_pitch = int(alpha_pitch_ / 2);
    c.half_x = image.grid == 2;
    c.centre = image.chroma_location == 2 || image.chroma_location == 4 || image.chroma_location == 6;
    c.flip = options_.flip, c.premultiply = options_.premultiply, c.format = options_.format;
    c.ys = float(k.ys), c.yo = float(k.yo), c.cs = float(k.cs), c.co = float(k.co);
    c.rv = float(2 * (1 - k.kr)), c.bu = float(2 * (1 - k.kb));
    c.gu = float(2 * k.kb * (1 - k.kb) / k.kg), c.gv = float(2 * k.kr * (1 - k.kr) / k.kg);
    if (!clip_.alpha) return !alpha;
    if (!alpha) return false;
    pl_tex_transfer_params t{};
    t.tex = alpha;
    t.row_pitch = alpha_pitch_;
    t.buf = slot.buf;
    t.buf_offset = alpha_offset_;
    return pl_tex_download(device_->vk->gpu, &t);
}

bool Session::convert(const az10_gpu_image &image, pl_tex alpha, pl_buf out) {
    const int w = int(clip_.width), h = int(clip_.height);
    const int row = int(pitch_ / (options_.format == 2 ? 4 : 8));
    char text[2400];
    std::string code;

    if (!image.chroma) {
        code = "vec4 c = vec4(texelFetch(az_luma, p, 0).rgb, 1.0);\n";
    } else {
        // 10-bit codes sit in the high bits: 65535 / 64 / 1023 undoes the shift.
        const auto [kr, kg, kb, ys, yo, cs, co] = colour_of(image, 65535.0 / 64.0);
        // Where the chroma sample sits relative to luma, in luma pixels.
        // Codes follow AVChromaLocation. Unspecified means left, as in video.
        const int loc = image.chroma_location;
        const bool half_x = image.grid >= 2, half_y = image.grid == 3;
        const bool centre_x = loc == 2 || loc == 4 || loc == 6;
        const double oy = loc == 3 || loc == 4 ? 0.5 : loc == 5 || loc == 6 ? 0.0 : 0.25;
        const double ox = centre_x ? 0.25 : 0.5;
        std::snprintf(text, sizeof text,
            "vec2 cp = vec2(%s, %s) / vec2(%d.0, %d.0);\n"
            "float y = texelFetch(az_luma, p, 0).r * %.10f - %.10f;\n"
            "vec2 uv = textureLod(az_chroma, cp, 0.0).rg * %.10f - %.10f;\n"
            "vec4 c = vec4(y + %.10f * uv.y, y - %.10f * uv.x - %.10f * uv.y, y + %.10f * uv.x, 1.0);\n",
            half_x ? (ox == 0.5 ? "float(p.x) * 0.5 + 0.5" : "float(p.x) * 0.5 + 0.25") : "float(p.x) + 0.5",
            half_y ? (oy == 0.25 ? "float(p.y) * 0.5 + 0.25" : oy == 0.5 ? "float(p.y) * 0.5 + 0.5"
                                                                        : "float(p.y) * 0.5") : "float(p.y) + 0.5",
            image.chroma->params.w, image.chroma->params.h, ys, yo, cs, co,
            2 * (1 - kr), 2 * kb * (1 - kb) / kg, 2 * kr * (1 - kr) / kg, 2 * (1 - kb));
        code = text;
    }
    if (alpha) {
        code += "c.a = texelFetch(az_matte, p, 0).r;\n";
        if (options_.premultiply) code += "c.rgb *= c.a;\n";
    }
    static const char *pack[] = {
        "uvec4 u = uvec4(clamp(c, 0.0, 1.0) * 65535.0 + 0.5);\n"
        "az_pixels[at] = uvec2(u.r | (u.g << 16), u.b | (u.a << 16));\n",
        "az_pixels[at] = uvec2(packHalf2x16(c.rg), packHalf2x16(c.ba));\n",
        "uvec4 u = uvec4(clamp(c, 0.0, 1.0) * 255.0 + 0.5);\n"
        "az_pixels[at] = u.b | (u.g << 8) | (u.r << 16) | (u.a << 24);\n"};
    std::snprintf(text, sizeof text,
        "ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
        "if (p.x < %d && p.y < %d) {\nint at = %s * %d + p.x;\n", w, h,
        options_.flip ? (std::to_string(h - 1) + " - p.y").insert(0, "(").append(")").c_str() : "p.y", row);
    code = text + code + pack[options_.format] + "}\n";

    pl_buffer_var var{};
    var.var.name = "az_pixels";
    var.var.type = PL_VAR_UINT;
    var.var.dim_v = options_.format == 2 ? 1 : 2;
    var.var.dim_m = 1;
    var.var.dim_a = row * h;
    var.layout = pl_std430_layout(0, &var.var);

    pl_shader_desc desc[4]{};
    int n = 0;
    auto texture = [&](const char *name, pl_tex tex, pl_tex_sample_mode mode) {
        desc[n].desc.name = name;
        desc[n].desc.type = PL_DESC_SAMPLED_TEX;
        desc[n].binding.object = tex;
        desc[n].binding.sample_mode = mode;
        desc[n].binding.address_mode = PL_TEX_ADDRESS_CLAMP;
        ++n;
    };
    texture("az_luma", image.picture, PL_TEX_SAMPLE_NEAREST);
    if (image.chroma) texture("az_chroma", image.chroma, PL_TEX_SAMPLE_LINEAR);
    if (alpha) texture("az_matte", alpha, PL_TEX_SAMPLE_NEAREST);
    desc[n].desc.name = "AzOut";
    desc[n].desc.type = PL_DESC_BUF_STORAGE;
    desc[n].desc.access = PL_DESC_ACCESS_WRITEONLY;
    desc[n].binding.object = out;
    desc[n].buffer_vars = &var;
    desc[n].num_buffer_vars = 1;
    ++n;

    pl_custom_shader cs{};
    cs.description = "AZ10 to TouchDesigner";
    cs.compute = true;
    cs.compute_group_size[0] = 16;
    cs.compute_group_size[1] = 8;
    cs.body = code.c_str();
    cs.input = PL_SHADER_SIG_NONE;
    cs.output = PL_SHADER_SIG_NONE;
    cs.descriptors = desc;
    cs.num_descriptors = n;
    pl_shader sh = pl_dispatch_begin(dispatch_);
    if (!pl_shader_custom(sh, &cs)) {
        pl_dispatch_abort(dispatch_, &sh);
        return false;
    }
    pl_dispatch_compute_params dp{};
    dp.shader = &sh;
    dp.dispatch_size[0] = (w + 15) / 16;
    dp.dispatch_size[1] = (h + 7) / 8;
    dp.dispatch_size[2] = 1;
    return pl_dispatch_compute(dispatch_, &dp);
}

void Session::want(const std::vector<int64_t> &frames) {
    {
        std::lock_guard lock(mutex_);
        if (want_ == frames) return;
        want_ = frames;
    }
    work_.notify_one();
}

int Session::acquire(int64_t frame, int wait_ms) {
    std::unique_lock lock(mutex_);
    int found = -1;
    auto look = [&] {
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].frame != frame) continue;
            if (slots_[i].state == Slot::Ready) found = int(i);
            if (slots_[i].state == Slot::Ready || slots_[i].state == Slot::Failed) return true;
        }
        return stop_;
    };
    if (!look() && wait_ms > 0) ready_.wait_for(lock, std::chrono::milliseconds(wait_ms), look);
    if (found >= 0) ++slots_[size_t(found)].holds;
    return found;
}

int Session::acquire_near(int64_t frame, int64_t limit) {
    std::lock_guard lock(mutex_);
    int found = -1;
    for (size_t i = 0; i < slots_.size(); ++i) {
        const int64_t d = std::llabs(slots_[i].frame - frame);
        if (slots_[i].state == Slot::Ready && d < limit) limit = d, found = int(i);
    }
    if (found >= 0) ++slots_[size_t(found)].holds;
    return found;
}

int64_t Session::frame_of(int slot) const {
    std::lock_guard lock(mutex_);
    return slots_[size_t(slot)].frame;
}

void Session::release(int slot) {
    {
        std::lock_guard lock(mutex_);
        --slots_[size_t(slot)].holds;
    }
    work_.notify_one();
}

int Session::ready_ahead() const {
    std::lock_guard lock(mutex_);
    int n = 0;
    for (size_t i = 1; i < want_.size(); ++i)
        for (const auto &s : slots_) n += s.state == Slot::Ready && s.frame == want_[i];
    return n;
}
