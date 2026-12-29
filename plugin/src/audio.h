// SPDX-License-Identifier: MIT
// Sound for the AZ10 Audio In CHOP, plain C interface. chop.cpp is the caller.
#pragma once
#include "clock.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct az_audio az_audio;

typedef struct az_audio_params {
    int track;          // first audio track is 0
    int output_rate;    // 0 keeps the file's own rate
    double volume;
    double offset;      // seconds, positive makes the sound later
} az_audio_params;

typedef struct az_audio_info {
    double open, channels, rate, tracks, position, drift_ms, missed, realigned, playing;
} az_audio_info;

az_audio *az_audio_create(void);
void az_audio_destroy(az_audio *a);

// Reads the playhead of an AZ10 Movie In TOP. 1 ok, 0 no such export (an older
// or foreign plugin).
int az_audio_read_clock(void *top_instance, az_clock *out);
// The same by operator ID. 1 ok, 0 no such operator, -1 plugin too old.
int az_audio_read_clock_by_id(uint32_t op_id, az_clock *out);

// Once per cook. `clock` may be null. Reports the format of the next slice.
void az_audio_prepare(az_audio *a, const az_clock *clock, const az_audio_params *p, int *channels, double *rate);
// Fills `count` samples per channel, always, with silence where needed.
void az_audio_render(az_audio *a, float **out, int channels, int count);

const char *az_audio_error(const az_audio *a);
const char *az_audio_warning(const az_audio *a);
const char *az_audio_summary(az_audio *a);
void az_audio_get_info(const az_audio *a, az_audio_info *info);

#ifdef __cplusplus
}
#endif
