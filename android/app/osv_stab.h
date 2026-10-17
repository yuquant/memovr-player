#pragma once

#include <cstdint>
#include <jni.h>

/** Background DJI `.osv` stabilization (djmd). Safe to call if never started. */
void OsvStabStart(JavaVM* vm, jobject activity, int64_t durationUs);
void OsvStabStop();

/** Playback clock from the render thread. Drives which IMU samples are fetched next. */
void OsvStabNoteTiming(int64_t positionUs, int64_t durationUs);

/**
 * Column-major 4×4 for the frame at `positionUs`.
 * False → leave the picture unstabilized (identity).
 */
bool OsvStabMatrix(int64_t positionUs, float colMajor16[16]);
