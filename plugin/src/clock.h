// SPDX-License-Identifier: MIT
// What the AZ10 Movie In TOP tells the AZ10 Audio In CHOP once per cook. The
// two are separate DLLs, so this struct only ever grows at the end.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct az_clock {
    uint32_t size;         // sizeof(az_clock), set by the caller
    uint32_t cooks;        // goes up by one each time the TOP cooks
    const char *path;      // movie to have ready, UTF-8, valid until the TOP cooks again
    double position;       // playhead in seconds from the first picture
    double velocity;       // movie seconds per timeline second, 0 while held
    double speed;          // velocity to expect once playback starts
    double duration;       // seconds of picture, 0 while unknown
    double timeline_rate;  // timeline frames per second
    double tolerance;      // seconds the sound may drift before it is realigned
    int32_t loop;
    int32_t wait;          // rendering to disk: wait for data rather than skip it
} az_clock;

// Exported by AZ10MovieInTOP.dll as AZ10GetClock. `top` is the operator
// instance TouchDesigner hands to other custom operators. Nonzero on success.
typedef int (*az_get_clock_fn)(void *top, az_clock *out);

// The same by TouchDesigner's operator ID, exported as AZ10GetClockById. Used
// when the DLL runs inside a CPlusPlus TOP, which hides the instance.
typedef int (*az_get_clock_by_id_fn)(uint32_t op_id, az_clock *out);

#ifdef __cplusplus
}
#endif
