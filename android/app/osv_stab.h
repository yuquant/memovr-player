#pragma once

#include <cstdint>
#include <jni.h>

/** Background DJI `.osv` stabilization (djmd). Safe to call if never started. */
void OsvStabStart(JavaVM* vm, jobject activity, int64_t durationUs);
void OsvStabStop();

/** Playback clock from the render thread. Drives which IMU samples are fetched next. */
void OsvStabNoteTiming(int64_t positionUs, int64_t durationUs);

/**
 * First picture the player will actually show (after the startup seek).
 * The opening IMU window is built around this timestamp.
 */
void OsvStabAnchor(int64_t positionUs);

/**
 * False while the opening window is still being read.
 * True when it is published, stab is idle, or the clip has no djmd.
 */
bool OsvStabOpeningReady();

/**
 * Column-major 4×4 for the frame at `positionUs`.
 * False → leave the picture unstabilized (identity).
 */
bool OsvStabMatrix(int64_t positionUs, float colMajor16[16]);

/**
 * Per-channel variant for sources whose two eyes expose on separate
 * timelines (Insta360 X6 `.insv`). `eyeChannel` is the OES channel index the
 * matrix will be drawn with: 0 = stream 1 / lens B (left), 1 = stream 0 /
 * lens A (right). Falls back to the single timeline for .osv/.mp4.
 */
bool OsvStabMatrixEye(int64_t positionUs, int eyeChannel, float colMajor16[16]);
