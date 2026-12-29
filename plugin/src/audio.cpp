// SPDX-License-Identifier: MIT
#include "audio.h"
#include "file_io.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
}

namespace {

constexpr int kBlock = 8192;       // sample frames per cached block
constexpr size_t kMaxBlocks = 96;  // about 16 s at 48 kHz

// One PCM track, read ahead of the playhead by its own thread.
class AudioFile {
public:
    enum Status { Opening, Open, Error };

    AudioFile(std::string path, int track) : path_(std::move(path)), track_(track) {
        thread_ = std::thread(&AudioFile::run, this);
    }
    ~AudioFile() {
        stop();
        thread_.join();
    }
    void stop() {
        { std::lock_guard lock(mutex_); stop_ = true; }
        work_.notify_all(), ready_.notify_all();
    }
    bool finished() const { return finished_.load(std::memory_order_acquire); }
    Status status() const { return status_.load(std::memory_order_acquire); }
    std::string error() const { std::lock_guard lock(mutex_); return error_; }
    const std::string &path() const { return path_; }
    int track() const { return track_; }
    // Valid once Open.
    int channels() const { return channels_; }
    int rate() const { return rate_; }
    int tracks() const { return tracks_; }
    double start() const { return start_; }  // seconds after the first picture

    // Blocks to keep loaded, most urgent first.
    void want(std::vector<int64_t> blocks) {
        {
            std::lock_guard lock(mutex_);
            if (blocks == want_) return;
            want_ = std::move(blocks);
        }
        work_.notify_one();
    }

    // Copies interleaved samples. Outside the track is silence. Returns false
    // if part of the range was not loaded yet (left silent).
    bool read(int64_t first, int64_t count, float *out, bool wait) {
        std::fill(out, out + count * channels_, 0.f);
        const int64_t begin = std::max<int64_t>(first, 0), end = std::min(first + count, length_);
        bool all = true;
        std::unique_lock lock(mutex_);
        for (int64_t at = begin; at < end;) {
            const int64_t b = at / kBlock, n = std::min(end, (b + 1) * kBlock) - at;
            auto it = blocks_.find(b);
            if (it == blocks_.end() && wait) {
                want_.insert(want_.begin(), b);
                work_.notify_one();
                ready_.wait_for(lock, std::chrono::seconds(5), [&] { return stop_ || (it = blocks_.find(b)) != blocks_.end(); });
            }
            if (it != blocks_.end())
                std::memcpy(out + (at - first) * channels_, it->second.data() + (at - b * kBlock) * channels_,
                            size_t(n * channels_) * sizeof(float));
            else all = false;
            at += n;
        }
        return all;
    }

private:
    struct Piece { int64_t first, pos; int64_t count; };

    void run() {
        try {
            open();
            status_.store(Open, std::memory_order_release);
            loop();
        } catch (const std::exception &e) {
            { std::lock_guard lock(mutex_); error_ = e.what(); }
            status_.store(Error, std::memory_order_release);
        }
        if (file_) std::fclose(file_);
        finished_.store(true, std::memory_order_release);
    }

    void open() {
        AVFormatContext *fmt = nullptr;
        const int err = avformat_open_input(&fmt, ("file:" + path_).c_str(), av_find_input_format("mov"), nullptr);
        if (err < 0) throw std::runtime_error("Could not open " + path_);
        std::unique_ptr<AVFormatContext, void (*)(AVFormatContext *)> guard(
            fmt, [](AVFormatContext *f) { avformat_close_input(&f); });
        AVStream *st = nullptr;
        double picture = 0;
        bool have_picture = false;
        for (unsigned i = 0; i < fmt->nb_streams; ++i) {
            AVStream *s = fmt->streams[i];
            const AVIndexEntry *e = avformat_index_get_entry(s, 0);
            if (s->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && e && !have_picture)
                picture = e->timestamp * av_q2d(s->time_base), have_picture = true;
            if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && tracks_++ == track_) st = s;
        }
        if (!tracks_) throw std::runtime_error("This movie has no audio track.");
        if (!st) throw std::runtime_error("This movie has only " + std::to_string(tracks_) + " audio track" +
                                          (tracks_ == 1 ? "." : "s."));
        codec_ = st->codecpar->codec_id;
        switch (codec_) {
        case AV_CODEC_ID_PCM_S16LE: case AV_CODEC_ID_PCM_S16BE: bytes_ = 2; break;
        case AV_CODEC_ID_PCM_S24LE: case AV_CODEC_ID_PCM_S24BE: bytes_ = 3; break;
        case AV_CODEC_ID_PCM_S32LE: case AV_CODEC_ID_PCM_S32BE:
        case AV_CODEC_ID_PCM_F32LE: case AV_CODEC_ID_PCM_F32BE: bytes_ = 4; break;
        default: throw std::runtime_error("The audio track is not PCM. AZ10 movies carry PCM sound.");
        }
        channels_ = st->codecpar->ch_layout.nb_channels;
        rate_ = st->codecpar->sample_rate;
        if (channels_ < 1 || channels_ > 256 || rate_ < 1000 || rate_ > 768000)
            throw std::runtime_error("The audio track has an unsupported format.");
        const int frame = bytes_ * channels_, count = avformat_index_get_entries_count(st);
        for (int i = 0; i < count; ++i) {
            const AVIndexEntry *e = avformat_index_get_entry(st, i);
            if (!i) start_ = e->timestamp * av_q2d(st->time_base) - picture;
            if (const int64_t n = e->size / frame) pieces_.push_back({length_, e->pos, n}), length_ += n;
        }
        if (!length_) throw std::runtime_error("The audio track is empty.");
        file_ = az_open_file(path_, false);
        if (!file_) throw std::runtime_error("Could not read " + path_);
    }

    std::vector<float> load(int64_t block) {
        std::vector<float> out(size_t(kBlock) * channels_, 0.f);
        const int frame = bytes_ * channels_;
        int64_t at = block * kBlock;
        const int64_t end = std::min(at + kBlock, length_);
        auto p = std::upper_bound(pieces_.begin(), pieces_.end(), at, [](int64_t v, const Piece &q) { return v < q.first; });
        if (p != pieces_.begin()) --p;
        for (; at < end && p != pieces_.end(); ++p) {
            const int64_t skip = at - p->first, n = std::min(end - at, p->count - skip);
            if (n <= 0) continue;
            raw_.resize(size_t(n * frame));
            float *dst = out.data() + (at - block * kBlock) * channels_;
            // A short read leaves silence for that stretch.
            const size_t got = az_seek_file(file_, p->pos + skip * frame) ? std::fread(raw_.data(), 1, raw_.size(), file_) : 0;
            convert(raw_.data(), dst, got / bytes_);
            at += n;
        }
        return out;
    }

    void convert(const uint8_t *s, float *d, size_t n) const {
        auto each = [&](auto f) { for (size_t i = 0; i < n; ++i, s += bytes_) d[i] = f(s); };
        switch (codec_) {
        case AV_CODEC_ID_PCM_S16LE: each([](const uint8_t *p) { return float(int16_t(AV_RL16(p))) / 32768.f; }); break;
        case AV_CODEC_ID_PCM_S16BE: each([](const uint8_t *p) { return float(int16_t(AV_RB16(p))) / 32768.f; }); break;
        case AV_CODEC_ID_PCM_S24LE: each([](const uint8_t *p) { return float(int32_t(AV_RL24(p) << 8) >> 8) / 8388608.f; }); break;
        case AV_CODEC_ID_PCM_S24BE: each([](const uint8_t *p) { return float(int32_t(AV_RB24(p) << 8) >> 8) / 8388608.f; }); break;
        case AV_CODEC_ID_PCM_S32LE: each([](const uint8_t *p) { return float(int32_t(AV_RL32(p)) / 2147483648.0); }); break;
        case AV_CODEC_ID_PCM_S32BE: each([](const uint8_t *p) { return float(int32_t(AV_RB32(p)) / 2147483648.0); }); break;
        case AV_CODEC_ID_PCM_F32LE: each([](const uint8_t *p) { return finite(av_int2float(AV_RL32(p))); }); break;
        default: each([](const uint8_t *p) { return finite(av_int2float(AV_RB32(p))); }); break;
        }
    }
    static float finite(float v) { return std::isfinite(v) ? v : 0.f; }  // never send NaN to an amplifier

    void loop() {
        for (;;) {
            int64_t block = -1;
            {
                std::unique_lock lock(mutex_);
                work_.wait(lock, [&] {
                    if (stop_) return true;
                    for (int64_t b : want_) if (!blocks_.count(b)) return block = b, true;
                    return false;
                });
                if (stop_) return;
            }
            auto data = load(block);
            {
                std::lock_guard lock(mutex_);
                // Drop blocks nobody asked for lately, oldest first.
                order_.push_back(block);
                blocks_.emplace(block, std::move(data));
                for (auto it = order_.begin(); blocks_.size() > kMaxBlocks && it != order_.end();) {
                    if (std::find(want_.begin(), want_.end(), *it) != want_.end()) { ++it; continue; }
                    blocks_.erase(*it);
                    it = order_.erase(it);
                }
            }
            ready_.notify_all();
        }
    }

    const std::string path_;
    const int track_;
    std::atomic<Status> status_{Opening};
    std::atomic<bool> finished_{false};
    mutable std::mutex mutex_;
    std::condition_variable work_, ready_;
    bool stop_ = false;
    std::string error_;
    std::vector<int64_t> want_, order_;
    std::unordered_map<int64_t, std::vector<float>> blocks_;
    AVCodecID codec_{};
    int bytes_ = 0, channels_ = 0, rate_ = 0, tracks_ = 0;
    double start_ = 0;
    int64_t length_ = 0;
    std::vector<Piece> pieces_;
    std::vector<uint8_t> raw_;
    FILE *file_ = nullptr;
    std::thread thread_;
};

// Kaiser windowed sinc, tabulated from 0 to 16 zero crossings.
constexpr int kZeros = 16, kSteps = 512;
const std::array<float, kZeros * kSteps + 2> &kernel() {
    static const auto table = [] {
        std::array<float, kZeros * kSteps + 2> t{};
        auto bessel = [](double x) {
            double sum = 1, term = 1;
            for (int k = 1; k < 40; ++k) term *= x / (2 * k) * (x / (2 * k)), sum += term;
            return sum;
        };
        const double pi = 3.14159265358979323846, beta = 9;
        for (int i = 0; i <= kZeros * kSteps; ++i) {
            const double x = double(i) / kSteps, w = x / kZeros;
            t[size_t(i)] = float((i ? std::sin(pi * x) / (pi * x) : 1) * bessel(beta * std::sqrt(std::max(0., 1 - w * w))) / bessel(beta));
        }
        return t;
    }();
    return table;
}

}  // namespace

struct az_audio {
    std::unique_ptr<AudioFile> current, next;
    std::vector<std::unique_ptr<AudioFile>> retired;
    az_clock clock{};
    std::string path;
    az_audio_params params{};
    bool have_clock = false;
    double out_rate = 48000;

    // All positions are in file samples, on a line where the picture starts at 0.
    double cursor = 0;     // next sample to play
    double playing = 0;    // velocity of the last slice, 0 when silent
    double level = 0;      // volume at the end of the last slice
    uint32_t last_cook = 0;
    double stale = 0;      // seconds since the TOP last cooked
    double drift = 0;
    double missed = 0, realigned = 0;
    std::string error, warning, summary;
    std::vector<float> window, voice;

    ~az_audio() {
        for (auto *f : {&current, &next}) if (*f) (*f)->stop();
        for (auto &f : retired) f->stop();
    }

    void retire(std::unique_ptr<AudioFile> &f) {
        if (!f) return;
        f->stop();
        retired.push_back(std::move(f));
    }

    // The picture's loop is rarely a whole number of samples long. Each pass
    // starts on a whole sample, and `phase` carries the remainder so sound and
    // picture never drift apart however long the loop runs.
    double phase = 0.5;
    int64_t pass_start(int64_t k) const { return int64_t(std::floor(double(k) * loop_length() + phase)); }
    int64_t pass_of(int64_t at) const {
        int64_t k = int64_t(std::floor(double(at) / loop_length()));
        while (at < pass_start(k)) --k;
        while (at >= pass_start(k + 1)) ++k;
        return k;
    }
    void wrap_cursor() {
        if (loop_length() < 1) return;
        const int64_t k = pass_of(int64_t(std::floor(cursor)));
        const double whole = double(k) * loop_length() + phase;
        cursor -= double(pass_start(k));
        phase = whole - std::floor(whole);
    }

    double loop_length() const { return clock.loop && clock.duration > 0 ? clock.duration * current->rate() : 0; }

    void prepare(const az_clock *c, const az_audio_params &p);
    void render(float **out, int channels, int count);
    void voice_from(double from, double step, int count, bool counted);
    void prefetch(double from, double step);
};

void az_audio::prepare(const az_clock *c, const az_audio_params &p) {
    error.clear();
    warning.clear();
    std::erase_if(retired, [](auto &f) { return f->finished(); });
    params = p;
    params.track = std::max(p.track, 0);
    have_clock = c != nullptr;
    if (c) {
        clock = *c;
        path = c->path ? c->path : "";
    } else {
        clock.velocity = 0;
        path.clear();
    }

    // Load the next file while the old one fades. They swap once silent.
    auto matches = [&](const std::unique_ptr<AudioFile> &f) { return f && f->path() == path && f->track() == params.track; };
    if (path.empty()) {
        retire(next);
        if (!playing) retire(current);
    } else if (matches(current)) {
        retire(next);
    } else {
        if (!matches(next)) {
            retire(next);
            next = std::make_unique<AudioFile>(path, params.track);
        }
        if (clock.wait) for (int i = 0; i < 5000 && next->status() == AudioFile::Opening; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!playing && next->status() != AudioFile::Opening) {
            retire(current);
            current = std::move(next);
            missed = realigned = 0;
        }
    }
    if (current && current->status() == AudioFile::Error) warning = current->error();
    const bool open = current && current->status() == AudioFile::Open;
    out_rate = params.output_rate > 0 ? params.output_rate : open ? current->rate() : 48000;
}

// Renders `count` output samples into `voice`, interleaved.
void az_audio::voice_from(double from, double step, int count, bool counted) {
    const int ch = current->channels();
    voice.assign(size_t(count) * ch, 0.f);
    if (count <= 0) return;
    const double origin = current->start() * current->rate();
    const double wrap = loop_length();

    // Collects file samples [lo, lo + n) into `window`, across loop points.
    auto collect = [&](int64_t lo, int64_t n) {
        window.resize(size_t(n) * ch);
        bool all = true;
        for (int64_t i = 0; i < n;) {
            int64_t at = lo + i, run = n - i;
            if (wrap >= 1) {
                const int64_t k = pass_of(at);
                run = std::min(run, pass_start(k + 1) - at);
                at -= pass_start(k);
            }
            all &= current->read(at - std::llround(origin), run, window.data() + i * ch, clock.wait);
            i += run;
        }
        if (!all && counted) ++missed;
    };

    if (std::fabs(std::fabs(step) - 1) < 1e-9) {
        // Normal speed, forwards or backwards: the file's own samples.
        const int64_t first = std::llround(from);
        const int64_t lo = step > 0 ? first : first - count + 1;
        collect(lo, count);
        for (int i = 0; i < count; ++i)
            std::memcpy(&voice[size_t(i) * ch], &window[size_t(step > 0 ? i : count - 1 - i) * ch], size_t(ch) * sizeof(float));
        return;
    }
    const auto &table = kernel();
    const double stretch = std::max(1.0, std::fabs(step));  // lower the cutoff when speeding up
    const int half = int(std::ceil(kZeros * stretch));
    const double last = from + step * (count - 1);
    const int64_t lo = int64_t(std::floor(std::min(from, last))) - half;
    const int64_t n = int64_t(std::floor(std::max(from, last))) + half + 2 - lo;
    collect(lo, n);
    for (int i = 0; i < count; ++i) {
        const double x = from + step * i;
        const int64_t base = int64_t(std::floor(x));
        float *dst = &voice[size_t(i) * ch];
        for (int64_t k = base - half + 1; k <= base + half; ++k) {
            const double t = std::fabs(x - double(k)) / stretch * kSteps;
            const int at = int(t);
            if (at >= kZeros * kSteps) continue;
            const float w = (table[size_t(at)] + (table[size_t(at) + 1] - table[size_t(at)]) * float(t - at)) / float(stretch);
            const float *src = &window[size_t(k - lo) * ch];
            for (int c = 0; c < ch; ++c) dst[c] += src[c] * w;
        }
    }
}

void az_audio::prefetch(double from, double step) {
    if (std::fabs(step) < 1e-6) step = 1;
    const double wrap = loop_length(), origin = current->start() * current->rate();
    const double span = current->rate() * std::max(1.0, std::fabs(step));  // one second of output
    std::vector<int64_t> blocks;
    // Start a little behind the playhead, which the resampler also reads.
    const double sign = step < 0 ? -1 : 1;
    for (double d = -600; d < span + kBlock / 2.0; d += kBlock / 2.0) {
        double x = from + sign * d;
        if (wrap >= 1) x -= std::floor(x / wrap) * wrap;
        const int64_t b = int64_t(std::floor((x - origin) / kBlock));
        if (x - origin >= 0 && std::find(blocks.begin(), blocks.end(), b) == blocks.end()) blocks.push_back(b);
    }
    if (blocks.size() > kMaxBlocks / 2) blocks.resize(kMaxBlocks / 2);
    current->want(std::move(blocks));
}

void az_audio::render(float **out, int channels, int count) {
    for (int c = 0; c < channels; ++c) std::fill(out[c], out[c] + count, 0.f);
    if (!current || current->status() != AudioFile::Open) {
        playing = 0;
        return;
    }
    const double rate = current->rate(), ratio = rate / out_rate, wrap = loop_length();
    const bool same_file = current->path() == path && current->track() == params.track;

    // If the TOP stops cooking, for example when bypassed, go quiet with it.
    if (have_clock && clock.cooks != last_cook) stale = 0;
    else stale += count / out_rate;
    const bool fresh = stale == 0;
    last_cook = clock.cooks;
    double velocity = have_clock && same_file && stale < 0.5 ? clock.velocity : 0;
    if (std::fabs(velocity) > 4) velocity = 0;  // scrubbing, not playing

    // The slice ends when the picture now on screen is replaced by the next.
    const double tick = 1 / (clock.timeline_rate > 0 ? clock.timeline_rate : 60);
    const double step = velocity * ratio;
    const double target = (clock.position + velocity * (tick - params.offset)) * rate - step * count;

    const double old_cursor = cursor, old_step = playing * ratio;
    double old_phase = phase;
    int fade_out = 0, fade_in = 0;
    if (velocity) {
        double off = target - cursor;
        if (wrap >= 1) off -= std::round(off / wrap) * wrap;
        if (!playing) {
            cursor = target, phase = 0.5;
            fade_in = std::fabs(clock.position) < 1e-6 && velocity > 0 ? 0 : 64;
            drift = 0;
        } else if (fresh) {
            drift = off / rate;
            const double limit = std::max(0.015, clock.tolerance) * std::max(1.0, std::fabs(velocity));
            if (std::fabs(drift) > limit) {
                cursor = target, phase = 0.5;
                fade_in = fade_out = 256;
                ++realigned;
            }
        }
    } else if (playing) {
        fade_out = 256;
    }
    fade_in = std::min(fade_in, count);
    fade_out = std::min(fade_out, count);

    const double level_to = params.volume;
    if (!playing) level = level_to;
    const double slope = count ? (level_to - level) / count : 0;
    const int ch = std::min(channels, current->channels());
    auto mix = [&](int n, auto gain) {
        for (int i = 0; i < n; ++i) {
            const float g = float(gain(i) * (level + slope * i));
            for (int c = 0; c < ch; ++c) out[c][i] += voice[size_t(i) * current->channels() + c] * g;
        }
    };
    if (fade_out) {
        std::swap(phase, old_phase);
        voice_from(old_cursor, old_step, fade_out, false);
        std::swap(phase, old_phase);
        mix(fade_out, [&](int i) { return 1 - (i + 0.5) / fade_out; });
    }
    if (velocity) {
        // At normal speed stay on whole samples, so slices join exactly.
        if (std::fabs(std::fabs(step) - 1) < 1e-9) cursor = double(std::llround(cursor));
        voice_from(cursor, step, count, true);
        mix(count, [&](int i) { return i < fade_in ? (i + 0.5) / fade_in : 1.0; });
        cursor += step * count;
        wrap_cursor();
    } else {
        cursor = clock.position * rate;
    }
    playing = velocity;
    level = level_to;
    if (same_file) prefetch(cursor, (velocity ? velocity : clock.speed) * ratio);
}

// --- C interface -----------------------------------------------------------

int az_audio_read_clock(void *top, az_clock *out) {
#ifdef _WIN32
    // The operator's vtable lies inside the DLL that made it, so this finds
    // the right one even if several copies are loaded.
    HMODULE dll = nullptr;
    if (!top || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    *static_cast<LPCWSTR *>(top), &dll)) return 0;
    auto get = reinterpret_cast<az_get_clock_fn>(reinterpret_cast<void *>(GetProcAddress(dll, "AZ10GetClock")));
    if (!get) return 0;
    std::memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    return get(top, out);
#else
    (void) top, (void) out;
    return 0;
#endif
}

int az_audio_read_clock_by_id(uint32_t op_id, az_clock *out) {
#ifdef _WIN32
    HMODULE dll = GetModuleHandleW(L"AZ10MovieInTOP.dll");
    if (!dll) return 0;
    auto get = reinterpret_cast<az_get_clock_by_id_fn>(reinterpret_cast<void *>(GetProcAddress(dll, "AZ10GetClockById")));
    if (!get) return -1;
    std::memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    return get(op_id, out);
#else
    (void) op_id, (void) out;
    return 0;
#endif
}

az_audio *az_audio_create(void) {
    try { return new az_audio; } catch (...) { return nullptr; }
}
void az_audio_destroy(az_audio *a) { delete a; }

void az_audio_prepare(az_audio *a, const az_clock *clock, const az_audio_params *p, int *channels, double *rate) {
    *channels = 2, *rate = 48000;
    if (!a) return;
    try {
        a->prepare(clock, *p);
    } catch (const std::exception &e) {
        a->error = e.what();
    }
    if (a->current && a->current->status() == AudioFile::Open) *channels = a->current->channels();
    *rate = a->out_rate;
}

void az_audio_render(az_audio *a, float **out, int channels, int count) {
    if (a) try {
        return a->render(out, channels, count);
    } catch (const std::exception &e) {
        a->error = e.what();
    }
    for (int c = 0; c < channels; ++c) std::fill(out[c], out[c] + count, 0.f);
}

const char *az_audio_error(const az_audio *a) { return a ? a->error.c_str() : "Out of memory."; }
const char *az_audio_warning(const az_audio *a) { return a ? a->warning.c_str() : ""; }

const char *az_audio_summary(az_audio *a) {
    if (!a || !a->current || a->current->status() != AudioFile::Open) return "AZ10 Audio In: no sound loaded";
    char text[200];
    std::snprintf(text, sizeof text, "%d channels at %d Hz, track %d of %d\n%s, %.0f slices missed", a->current->channels(),
                  a->current->rate(), a->current->track() + 1, a->current->tracks(), a->playing ? "Playing" : "Silent", a->missed);
    a->summary = text;
    return a->summary.c_str();
}

void az_audio_get_info(const az_audio *a, az_audio_info *info) {
    *info = {};
    if (!a || !a->current || a->current->status() != AudioFile::Open) return;
    info->open = 1;
    info->channels = a->current->channels();
    info->rate = a->current->rate();
    info->tracks = a->current->tracks();
    info->position = a->cursor / a->current->rate();
    info->drift_ms = a->drift * 1000;
    info->missed = a->missed;
    info->realigned = a->realigned;
    info->playing = a->playing != 0;
}
