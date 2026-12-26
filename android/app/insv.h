#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Insta360 X6 (VR180 mod) `.insv` support: container trailer parser + active
// clip state shared by the startup path, the GL renderer and the stabilizer.
//
// The `.insv` is a normal MP4 (two HEVC tracks + AAC) followed by Insta360's
// proprietary trailer (factory lens calibration, IMU, per-frame exposure
// stamps). This module reads the trailer up front (identity only is enough
// for dewarp / colour; motion data is read lazily by the stabilizer).

struct InsvLensParams {
    // Unified Camera Model + even radial polynomial + tangential + thin-prism,
    // all already expressed in stream pixels (the 3840x3840 encoded frame).
    float xi = 2.455430f;
    float fx = 0.f, fy = 0.f;
    float cx = 0.f, cy = 0.f;  // principal point, stream pixels, y down
    float radial[5] = {0.f, 0.f, 0.f, 0.f, 0.f};  // k1..k5 (k5 = tail[0])
    float tang[4] = {0.f, 0.f, 0.f, 0.f};         // A, B, C, E
    float prism[4] = {0.f, 0.f, 0.f, 0.f};        // s1, s2, s3, s4
};

struct InsvRecordLoc {
    uint16_t id = 0;
    uint64_t offset = 0;  // absolute payload offset in the file
    uint64_t size = 0;
};

struct InsvInfo {
    bool valid = false;
    bool lensValid = false;
    bool ilog = false;
    std::string model;
    std::string firmware;
    std::string serial;
    std::string gammaMode;
    std::string calibString;

    uint32_t streamW = 0, streamH = 0;
    float fps = 0.f;
    // [0] = left eye  (stream 1, calibration entry 1)
    // [1] = right eye (stream 0, calibration entry 2 on the X6)
    InsvLensParams lens[2];

    float readoutMs = 15.36f;
    float gyroOffsetMs = 1.1f;
    float accLsbPerG = 1024.f;
    float gyroLsbPerDps = 16.384f;

    // Trailer record locations for the stabilizer (0 size = absent).
    uint64_t imuOffset = 0, imuSize = 0;
    // Right eye (stream 0) uses 0x000c when present; 0x0004 is the first sensor.
    uint64_t stampsAOffset = 0, stampsASize = 0;  // stream 0 (right eye)
    uint64_t stampsBOffset = 0, stampsBSize = 0;  // stream 1 (left eye, 0x0004)
    uint32_t stampsACount = 0;
    uint32_t stampsBCount = 0;
    std::vector<InsvRecordLoc> records;
};

/** Stream pixel size (from the MP4 track), needed to map the native factory
 *  calibration onto the encoded frame. Safe to call repeatedly. */
void InsvSetStreamSize(uint32_t w, uint32_t h);

/** Load `.insv` metadata from `fd` (preferred) or `path`. Returns true when the
 *  file carries an Insta360 trailer. Replaces any previously active clip. */
bool InsvLoad(const char* path, int fd);
void InsvClear();

bool InsvIsActive();
const InsvInfo& InsvActive();

/** pread on the kept duplicate fd; thread-safe. Returns bytes read or <0. */
int InsvReadAt(uint64_t offset, void* dst, size_t len);
uint64_t InsvFileLength();

/** Container video-sample PTS table (microseconds), used to map playback time
 *  to the exact image frame index when frames were dropped by the camera. */
void InsvSetFramePts(std::vector<int64_t> pts);
std::vector<int64_t> InsvFramePts();
/** Nearest video frame index for a presentation timestamp, -1 when unknown. */
int InsvFrameIndexForUs(int64_t ptsUs);

/** Parsed motion records (used by the stabilizer). */
struct InsvImuSample {
    uint64_t tUs = 0;
    float accG[3] = {0.f, 0.f, 0.f};
    float gyrDps[3] = {0.f, 0.f, 0.f};
};
struct InsvFrameStamp {
    uint64_t tUs = 0;
    double exposureS = 0.0;
};

bool InsvReadImu(std::vector<InsvImuSample>& out);
bool InsvReadStamps(uint64_t offset, uint64_t size, std::vector<InsvFrameStamp>& out);
