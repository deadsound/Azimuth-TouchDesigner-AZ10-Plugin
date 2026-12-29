// SPDX-License-Identifier: MIT
// One opened AZ10 movie: a background thread that reads, decodes and converts
// pictures ahead of the playhead into a small set of shared GPU buffers.
#pragma once
#include "convert.h"
#include <az10/gpu.h>
#include <libplacebo/cache.h>
#include <libplacebo/dispatch.h>
#include <libplacebo/log.h>
#include <libplacebo/vulkan.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct Device;  // the shared Vulkan device

struct Options {
    int format = 0;
    bool premultiply = true, flip = true;
    int lookahead = 3;
    std::array<uint8_t, 16> uuid{};
    bool share = true;  // hand buffers to CUDA directly instead of through system memory
    bool planes = true; // share the decoder's planes and let CUDA convert them, where the clip allows
    bool operator==(const Options &) const = default;
};

struct Slot {
    enum State { Free, Busy, Ready, Failed };
    pl_buf buf = nullptr;
    State state = Free;
    int64_t frame = -1;
    int holds = 0;  // pictures the cook thread still uses
    az_convert look{};  // how to convert the planes, addresses left out
};

struct Clip {
    uint32_t width = 0, height = 0;
    double rate = 0;
    int64_t length = 0;
    bool alpha = false;
    int version = 0, grid = 0;
    double sar = 1;
};

class Session {
public:
    Session(std::string path, const Options &options);
    ~Session();  // blocks until the thread has ended

    enum Status { Opening, Open, Error };
    Status status() const { return status_.load(std::memory_order_acquire); }
    // Valid after status() reports Open. Immutable from then on.
    const Clip &clip() const { return clip_; }
    size_t pitch() const { return pitch_; }
    const std::vector<Slot> &slots() const { return slots_; }  // buffers only
    bool shared() const { return shared_; }
    // The buffers hold planes for az_convert instead of finished pictures.
    bool planar() const { return planar_; }
    size_t chroma_offset() const { return chroma_offset_; }
    size_t alpha_offset() const { return alpha_offset_; }
    size_t picture_bytes() const { return slots_.empty() ? 0 : slots_[0].buf->params.size; }
    std::string error() const;
    const std::string &path() const { return path_; }
    const Options &options() const { return options_; }

    // Frames to keep decoded, most urgent first.
    void want(const std::vector<int64_t> &frames);
    // Holds and returns the slot with this frame, or -1. Waits up to wait_ms.
    int acquire(int64_t frame, int wait_ms);
    // Closest picture that is already decoded, if nearer than `limit` frames.
    int acquire_near(int64_t frame, int64_t limit);
    int64_t frame_of(int slot) const;
    void release(int slot);
    int ready_ahead() const;
    int64_t direct_pictures() const { return direct_pictures_.load(std::memory_order_relaxed); }
    double decode_ms() const { return decode_ms_.load(std::memory_order_relaxed); }

    void stop();  // asks the thread to end and returns at once
    bool finished() const { return finished_.load(std::memory_order_acquire); }

private:
    void run();
    void open();
    void loop();
    void close();
    bool decode(int64_t frame, Slot &slot);
    bool convert(const az10_gpu_image &image, pl_tex alpha, pl_buf out);
    bool copy_planes(const az10_gpu_image &image, pl_buf out);
    bool finish_planes(const az10_gpu_image &image, pl_tex alpha, Slot &slot);
    void fail(std::string text);

    struct Sample { int64_t pos; int size; };

    const std::string path_;
    const Options options_;
    std::atomic<Status> status_{Opening};
    std::atomic<bool> finished_{false};
    std::atomic<double> decode_ms_{0};
    std::atomic<int64_t> direct_pictures_{0};

    mutable std::mutex mutex_;
    std::condition_variable work_, ready_;
    bool stop_ = false;
    std::string error_;
    std::vector<int64_t> want_;
    std::vector<Slot> slots_;

    Clip clip_;
    size_t pitch_ = 0;
    bool shared_ = false, planar_ = false;
    bool direct_planes_ = true;  // false after the decoder refused to write them
    size_t chroma_offset_ = 0, alpha_offset_ = 0, alpha_pitch_ = 0;
    std::vector<Sample> samples_;
    std::shared_ptr<Device> device_;
    FILE *file_ = nullptr;
    az10_gpu_decoder *decoder_ = nullptr;
    pl_dispatch dispatch_ = nullptr;
    std::thread thread_;
};

// GPU time of every shader pass, collected when AZ10TD_PROFILE is set.
void az_profile_reset();
std::string az_profile_text(int pictures);

// Keeps the Vulkan device alive between clips. Null until one was opened.
std::shared_ptr<Device> current_device();
