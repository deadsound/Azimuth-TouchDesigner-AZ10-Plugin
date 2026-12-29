// SPDX-License-Identifier: MIT
// AZ10 playback engine for TouchDesigner, plain C interface.
// td_top.cpp (the operator) is the only caller. Nothing here knows about
// TouchDesigner classes, so the two halves can use different compilers.
#pragma once
#include "clock.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct az_movie az_movie;

enum { AZ_MODE_SEQUENTIAL = 0, AZ_MODE_TIMELINE = 1, AZ_MODE_INDEX = 2 };
enum { AZ_FMT_RGBA16 = 0, AZ_FMT_RGBA16F = 1, AZ_FMT_BGRA8 = 2 };

typedef struct az_params {
    const char *file;       // UTF-8 absolute path, may be empty
    int cuda_device;        // CUDA ordinal of the GPU TouchDesigner renders on
    int mode, play, cue, loop;
    int format, premultiply, flip;
    int lookahead;          // pictures decoded ahead, 1..16
    int wait;               // block until the exact picture is ready
    int log;                // write timing to az10-performance.csv beside the plugin
    double speed, cue_frame, index;
    double delta_frames;    // timeline frames since the previous cook
    double rate;            // timeline frames per second
    double timeline_frame;  // 1-based
} az_params;

typedef struct az_output {
    uint32_t width, height;
    float aspect_x, aspect_y;
    int format;
} az_output;

typedef struct az_info {
    double frame, length, rate, width, height, alpha, open, ready_ahead;
    double dropped, decode_ms, loops, gpu_direct, version;
    // Over the last ten seconds:
    double td_skipped;    // timeline frames TouchDesigner did not cook
    double longest_gap;   // ms between two cooks
    double node_ms;       // longest time this node held up a cook
    double recent_late;   // pictures that were not decoded in time
    double least_ahead;   // fewest pictures ready in advance
    double td_skipped_total;
    double direct_pictures;  // decoded straight into the shared planes
} az_info;

az_movie *az_movie_create(void);
void az_movie_destroy(az_movie *m);
void az_movie_cue_pulse(az_movie *m);
void az_movie_reload(az_movie *m);

// Once per cook, before any CUDA work. Moves the playhead and picks a picture.
void az_movie_update(az_movie *m, const az_params *p, az_output *out);
// Between beginCUDAOperations and endCUDAOperations. Copies the picked picture.
void az_movie_copy(az_movie *m, void *cuda_array);

const char *az_movie_error(const az_movie *m);    // "" when fine
const char *az_movie_warning(const az_movie *m);  // "" when fine
const char *az_movie_summary(az_movie *m);
const char *az_movie_notes(const az_movie *m);    // why a slower path was taken, "" when none was
void az_movie_get_info(az_movie *m, az_info *info);
void az_movie_get_clock(az_movie *m, az_clock *out);  // playhead of the last cook

#ifdef __cplusplus
}
#endif
