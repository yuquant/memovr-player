#include "pch.h"
#include "common.h"
#include "logger.h"
#include "insv.h"

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {

constexpr uint8_t kMagic[32] = {'8', 'd', 'b', '4', '2', 'd', '6', '9', '4', 'c', 'c', 'c',
                                '4', '1', '8', '7', '9', '0', 'e', 'd', 'f', 'f', '4', '3',
                                '9', 'f', 'e', '0', '2', '6', 'b', 'f'};
constexpr uint64_t kFooterLen = 78;
constexpr uint64_t kRecordHeaderLen = 10;

constexpr uint16_t kRecIdentity = 0x0101;
constexpr uint16_t kRecImu = 0x0003;
constexpr uint16_t kRecStamps = 0x0004;
constexpr uint16_t kRecStampsB = 0x000c;

struct ParsedLens {
    float xi = 0.f, fx = 0.f, fy = 0.f, cx = 0.f, cy = 0.f;
    float yaw = 0.f, pitch = 0.f, roll = 0.f;
    float extra[3] = {0.f, 0.f, 0.f};
    float radial[4] = {0.f, 0.f, 0.f, 0.f};
    float tail[9] = {0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
    uint32_t sensorW = 0, sensorH = 0, tag = 0;
};

struct WindowCrop {
    uint32_t srcW = 7744, srcH = 7744;
    uint32_t dstW = 7680, dstH = 7680;
    int32_t offX = 0, offY = 0;
    bool valid = false;
};

struct Geometry {
    double sx = 0.5, sy = 0.5;
    double ox = 32.0, oy = 32.0;
    bool cropped = false;
};

struct CalibState {
    bool have = false;
    std::vector<ParsedLens> parsed;
    WindowCrop win;
    int trackReversed = 1;
    std::string calibString;
};

std::mutex gMu;
int gFd = -1;
uint64_t gFileLen = 0;
InsvInfo gInfo;
CalibState gCalib;
std::vector<int64_t> gFramePts;

int preadFull(int fd, uint64_t offset, void* dst, size_t len) {
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, p + got, len - got, (off_t)(offset + got));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    return (int)got;
}

uint16_t u16le(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t u32le(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint64_t u64le(const uint8_t* p) {
    return (uint64_t)u32le(p) | ((uint64_t)u32le(p + 4) << 32);
}
double f64le(const uint8_t* p) {
    uint64_t v = u64le(p);
    double d;
    std::memcpy(&d, &v, sizeof(d));
    return d;
}

// --- protobuf (minimal) -----------------------------------------------------
struct PbField {
    uint32_t num;
    int wire;
    uint64_t varint;
    double f64;
    const uint8_t* data;
    size_t len;
};

bool readVarint(const uint8_t* b, size_t n, size_t& c, uint64_t& v) {
    int shift = 0;
    v = 0;
    while (c < n) {
        uint8_t x = b[c++];
        v |= (uint64_t)(x & 0x7F) << shift;
        if (!(x & 0x80)) return true;
        shift += 7;
        if (shift >= 64) return false;
    }
    return false;
}

std::vector<PbField> pbFields(const uint8_t* b, size_t n) {
    std::vector<PbField> out;
    size_t c = 0;
    while (c < n) {
        uint64_t tag = 0;
        if (!readVarint(b, n, c, tag)) break;
        const uint32_t num = (uint32_t)(tag >> 3);
        const int wire = (int)(tag & 7);
        if (num == 0) break;
        if (wire == 0) {
            uint64_t v = 0;
            if (!readVarint(b, n, c, v)) break;
            out.push_back({num, wire, v, 0.0, nullptr, 0});
        } else if (wire == 1) {
            if (c + 8 > n) break;
            out.push_back({num, wire, 0, f64le(b + c), nullptr, 0});
            c += 8;
        } else if (wire == 2) {
            uint64_t l = 0;
            if (!readVarint(b, n, c, l)) break;
            if (l > n - c) break;
            out.push_back({num, wire, 0, 0.0, b + c, (size_t)l});
            c += (size_t)l;
        } else if (wire == 5) {
            if (c + 4 > n) break;
            c += 4;
            out.push_back({num, 5, 0, 0.0, nullptr, 0});
        } else {
            break;
        }
    }
    return out;
}

// Cheap varint-only map for small embedded messages.
bool pbSubVarints(const uint8_t* b, size_t n, uint64_t v[8]) {
    for (int i = 0; i < 8; i++) v[i] = 0;
    for (const auto& f : pbFields(b, n)) {
        if (f.wire == 0 && f.num < 8) v[f.num] = f.varint;
    }
    return true;
}

std::string pbString(const PbField& f) {
    if (!f.data || f.len == 0) return std::string();
    for (size_t i = 0; i < f.len; i++) {
        uint8_t c = f.data[i];
        if (c < 0x20 || c == 0x7F) return std::string();
    }
    return std::string(reinterpret_cast<const char*>(f.data), f.len);
}

// --- calibration string -----------------------------------------------------
bool isTokenByte(uint8_t b) {
    return (b >= '0' && b <= '9') || b == '_' || b == '.' || b == '-' || b == 'e' || b == 'E';
}

bool parseCalibString(const std::string& s, std::vector<ParsedLens>& out) {
    out.clear();
    std::vector<std::string> tok;
    size_t start = 0;
    while (true) {
        size_t p = s.find('_', start);
        if (p == std::string::npos) {
            tok.push_back(s.substr(start));
            break;
        }
        tok.push_back(s.substr(start, p - start));
        start = p + 1;
    }
    if (tok.size() < 1 + 27) return false;
    const bool single = tok[0] == "1";
    if (!single && tok[0] != "2") return false;
    size_t idx = 1;
    auto pf = [&](size_t k, float& v) -> bool {
        try {
            size_t pos = 0;
            v = std::stof(tok[idx + k], &pos);
            return pos == tok[idx + k].size();
        } catch (...) {
            return false;
        }
    };
    while (idx + 27 <= tok.size() && !(single && !out.empty())) {
        auto f = [&](size_t k, float& v) { return pf(k, v); };
        ParsedLens l;
        if (!f(0, l.xi) || !f(1, l.fx) || !f(2, l.fy) || !f(3, l.cx) || !f(4, l.cy) || !f(5, l.yaw) ||
            !f(6, l.pitch) || !f(7, l.roll) || !f(8, l.extra[0]) || !f(9, l.extra[1]) ||
            !f(10, l.extra[2]) || !f(11, l.radial[0]) || !f(12, l.radial[1]) || !f(13, l.radial[2]) ||
            !f(14, l.radial[3])) {
            return false;
        }
        for (int k = 0; k < 9; k++) {
            if (!f(15 + k, l.tail[k])) return false;
        }
        float sw = 0, sh = 0, tg = 0;
        if (!f(24, sw) || !f(25, sh) || !f(26, tg)) return false;
        l.sensorW = (uint32_t)std::lround(sw);
        l.sensorH = (uint32_t)std::lround(sh);
        l.tag = (uint32_t)std::lround(tg);
        if (!(l.fx > 0.f) || !(l.xi > 0.f) || l.sensorW == 0 || l.sensorH == 0) return false;
        out.push_back(l);
        idx += 27;
    }
    return !out.empty();
}

bool findCalibString(const std::vector<uint8_t>& b, std::string& run, std::vector<ParsedLens>& lenses) {
    const size_t n = b.size();
    size_t i = 0;
    while (i + 2 < n) {
        bool starts = (b[i] == '2' || b[i] == '1') && b[i + 1] == '_' && (i == 0 || !isTokenByte(b[i - 1]));
        if (!starts) {
            i++;
            continue;
        }
        size_t j = i;
        while (j < n && isTokenByte(b[j])) j++;
        std::string s(reinterpret_cast<const char*>(b.data() + i), j - i);
        if (parseCalibString(s, lenses)) {
            run = s;
            return true;
        }
        i = (j > i) ? j : i + 1;
    }
    return false;
}

bool usableWindow(const WindowCrop& w) {
    return w.valid && w.srcW > 0 && w.srcH > 0 && w.dstW > 0 && w.dstH > 0;
}

Geometry scaledWindow(const WindowCrop& w, uint32_t sw, uint32_t sh) {
    Geometry g;
    g.sx = sw / (double)std::max<uint32_t>(1, w.dstW);
    g.sy = sh / (double)std::max<uint32_t>(1, w.dstH);
    g.ox = ((double)w.srcW - (double)w.dstW) * 0.5 + (double)w.offX;
    g.oy = ((double)w.srcH - (double)w.dstH) * 0.5 + (double)w.offY;
    g.cropped = false;
    return g;
}

Geometry nativeCrop(uint32_t srcW, uint32_t srcH, int32_t offX, int32_t offY, uint32_t sw, uint32_t sh) {
    Geometry g;
    g.sx = 1.0;
    g.sy = 1.0;
    g.ox = ((double)srcW - (double)sw) * 0.5 + offX;
    g.oy = ((double)srcH - (double)sh) * 0.5 + offY;
    g.cropped = true;
    return g;
}

enum class X6Mode { Stock, Wide7K4, Crop7K4, Wide10K, Crop10K, Crop7K6, Unconfirmed7K4, Unknown };

X6Mode classifyMode(const WindowCrop* w, uint32_t sw, uint32_t sh) {
    const bool haveDst = w != nullptr;
    const uint32_t dw = haveDst ? w->dstW : 0, dh = haveDst ? w->dstH : 0;
    if (sw == 3712 && sh == 3712) {
        if (haveDst && dw == 7680 && dh == 7680) return X6Mode::Wide7K4;
        if (haveDst && dw == 4912 && dh == 3968) return X6Mode::Crop7K4;
        return X6Mode::Unconfirmed7K4;
    }
    if (sw == 4864 && sh == 4864) return X6Mode::Wide10K;
    if (sw == 4912 && sh == 4912) return X6Mode::Crop10K;
    if (sw == 3808 && sh == 3808) return X6Mode::Crop7K6;
    if (sw == 4928 && sh == 4928) return X6Mode::Unknown;
    if (!haveDst || (dw == 7680 && dh == 7680)) return X6Mode::Stock;
    return X6Mode::Unknown;
}

// Mirrors vr180-fisheye::InsvStreamGeometry::resolve (choice = Auto) for the
// modes the X6 writes. `win` is the file's window_crop_info, possibly absent.
Geometry streamGeometry(const WindowCrop& win, uint32_t sw, uint32_t sh) {
    const WindowCrop* wp = usableWindow(win) ? &win : nullptr;
    const X6Mode detected = classifyMode(wp, sw, sh);
    // Auto choice: an unconfirmed 3712 clip renders as the wide mode.
    const X6Mode mode = (detected == X6Mode::Unconfirmed7K4) ? X6Mode::Wide7K4 : detected;
    const uint32_t srcW = wp ? wp->srcW : 7744;
    const uint32_t srcH = wp ? wp->srcH : 7744;
    const WindowCrop kDefault{7744, 7744, 7680, 7680, 0, 0, true};
    const WindowCrop k10K{7744, 7744, 7912, 7912, 4, 0, true};
    // The record contributes to a mode only when it carries that mode's own
    // signature (same dst); otherwise the mode's canonical window is used.
    auto signedFor = [&](uint32_t dstW, uint32_t dstH) -> const WindowCrop* {
        return (wp && wp->dstW == dstW && wp->dstH == dstH) ? wp : nullptr;
    };
    switch (mode) {
        case X6Mode::Crop7K4: {
            const WindowCrop* w = signedFor(4912, 3968);
            return nativeCrop(srcW, srcH, w ? w->offX : 0, w ? w->offY : 0, sw, sh);
        }
        case X6Mode::Crop7K6: {
            const WindowCrop* w = signedFor(4912, 3968);
            return nativeCrop(srcW, srcH, w ? w->offX : 0, w ? w->offY : 0, sw, sh);
        }
        case X6Mode::Crop10K: {
            const WindowCrop* w = signedFor(sw, sh);
            return nativeCrop(srcW, srcH, w ? w->offX : 0, w ? w->offY : 0, sw, sh);
        }
        case X6Mode::Wide10K: {
            const WindowCrop* w = signedFor(7912, 7912);
            return scaledWindow(w ? *w : k10K, sw, sh);
        }
        case X6Mode::Wide7K4: {
            const WindowCrop* w = signedFor(7680, 7680);
            return scaledWindow(w ? *w : kDefault, sw, sh);
        }
        case X6Mode::Stock:
        case X6Mode::Unknown:
        default:
            return scaledWindow(wp ? *wp : kDefault, sw, sh);
    }
}

InsvLensParams buildLensParams(const ParsedLens& e, const Geometry& g) {
    InsvLensParams o;
    o.xi = e.xi;
    o.fx = (float)(e.fx * g.sx);
    o.fy = (float)(e.fy * g.sy);
    float half = (float)e.sensorH;
    float originX = (half > 0.f && e.cx >= half) ? std::floor(e.cx / half) * half : 0.f;
    o.cx = (float)((e.cx - originX - g.ox) * g.sx);
    o.cy = (float)((e.cy - g.oy) * g.sy);
    o.radial[0] = e.radial[0];
    o.radial[1] = e.radial[1];
    o.radial[2] = e.radial[2];
    o.radial[3] = e.radial[3];
    o.radial[4] = e.tail[0];
    o.tang[0] = e.tail[1];
    o.tang[1] = e.tail[2];
    o.tang[2] = e.tail[3];
    o.tang[3] = e.tail[4];
    // String stores s1, s3, s2, s4; shader wants x: s1,s2; y: s3,s4.
    o.prism[0] = e.tail[5];
    o.prism[1] = e.tail[7];
    o.prism[2] = e.tail[6];
    o.prism[3] = e.tail[8];
    return o;
}

void parseIdentity(const std::vector<uint8_t>& bytes, InsvInfo& info, CalibState& calib) {
    std::vector<ParsedLens> parsed;
    std::string calibStr;
    bool haveCalib = findCalibString(bytes, calibStr, parsed);
    WindowCrop win;
    int trackOrder = 0, streamType = 0;
    int trackReversed = 1;
    for (const auto& f : pbFields(bytes.data(), bytes.size())) {
        if (f.wire == 2) {
            if (f.num == 1) info.serial = pbString(f);
            else if (f.num == 2) info.model = pbString(f);
            else if (f.num == 3) info.firmware = pbString(f);
            else if (f.num == 22) {
                info.gammaMode = pbString(f);
                if (!info.gammaMode.empty()) {
                    std::string g = info.gammaMode;
                    for (char& c : g) c = (char)std::tolower((unsigned char)c);
                    info.ilog = (g == "i_log" || g == "ilog" || g == "i-log");
                }
            } else if (f.num == 27 && f.data) {
                uint64_t v[8];
                pbSubVarints(f.data, f.len, v);
                if (v[1] > 0 && v[3] > 0) {
                    win.srcW = (uint32_t)v[1];
                    win.srcH = (uint32_t)v[2];
                    win.dstW = (uint32_t)v[3];
                    win.dstH = (uint32_t)v[4];
                    win.offX = (int32_t)(int64_t)v[5];
                    win.offY = (int32_t)(int64_t)v[6];
                    win.valid = true;
                }
            } else if (f.num == 65 && f.data) {
                uint64_t v[8];
                pbSubVarints(f.data, f.len, v);
                if (v[1] > 0) info.accLsbPerG = 32768.f / (float)v[1];
                if (v[2] > 0) info.gyroLsbPerDps = 32768.f / (float)v[2];
            }
        } else if (f.wire == 0) {
            if (f.num == 20 && f.varint > 0) info.fps = (float)f.varint;
            else if (f.num == 80) trackOrder = (int)f.varint;
            else if (f.num == 131) streamType = (int)f.varint;
        } else if (f.wire == 1) {
            if (f.num == 25 && f.f64 > 0.0 && std::isfinite(f.f64)) info.readoutMs = (float)f.f64;
            else if (f.num == 28 && std::isfinite(f.f64)) info.gyroOffsetMs = (float)f.f64;
        }
    }
    // Track order: pano_record_multi_track_order wins over stream_type; the
    // X6 records both lenses on their own tracks with track 0 = entry 2.
    if (trackOrder == 1) trackReversed = 1;
    else if (trackOrder == 2) trackReversed = 0;
    else if (streamType == 4) trackReversed = 1;
    else if (streamType == 3) trackReversed = 0;
    else trackReversed = 1;
    calib = CalibState{};
    calib.have = haveCalib;
    calib.parsed = std::move(parsed);
    calib.win = win;
    calib.trackReversed = trackReversed;
    calib.calibString = calibStr;
    if (haveCalib) {
        info.calibString = calibStr;
    } else {
        Log::Write(Log::Level::Warning, "insv: identity has no usable lens calibration string");
    }
}

// Map the factory (native sensor) calibration onto the encoded stream size.
void applyCalib(const CalibState& calib, InsvInfo& info) {
    if (!calib.have || calib.parsed.empty() || info.streamW == 0 || info.streamH == 0) return;
    const Geometry g = streamGeometry(calib.win, info.streamW, info.streamH);
    // entries: [0] = screen-side lens (entry 1), [1] = back lens (entry 2).
    // Stream 0 = right eye = entry 2 (when reversed), stream 1 = left eye = entry 1.
    const ParsedLens* rightEntry = nullptr;
    const ParsedLens* leftEntry = nullptr;
    if (calib.parsed.size() >= 2) {
        const ParsedLens& e0 = calib.parsed[0];
        const ParsedLens& e1 = calib.parsed[1];
        if (calib.trackReversed) {
            rightEntry = &e1;
            leftEntry = &e0;
        } else {
            rightEntry = &e0;
            leftEntry = &e1;
        }
    } else {
        rightEntry = &calib.parsed[0];
        leftEntry = &calib.parsed[0];
    }
    info.lens[1] = buildLensParams(*rightEntry, g);
    info.lens[0] = buildLensParams(*leftEntry, g);
    info.lensValid = true;
    Log::Write(Log::Level::Info,
               Fmt("insv calib: %zu lens entries, reversed=%d stream=%ux%u geom scale=%.4f origin=(%.2f,%.2f)%s "
                   "win=%s src=%u dst=%u off=(%d,%d)",
                   calib.parsed.size(), calib.trackReversed, info.streamW, info.streamH, g.sx, g.ox, g.oy,
                   g.cropped ? " crop" : "", usableWindow(calib.win) ? "yes" : "no", calib.win.srcW, calib.win.dstW,
                   calib.win.offX, calib.win.offY));
    Log::Write(Log::Level::Info,
               Fmt("insv lens: L(fx=%.2f fy=%.2f cx=%.2f cy=%.2f) R(fx=%.2f fy=%.2f cx=%.2f cy=%.2f) xi=%.4f",
                   info.lens[0].fx, info.lens[0].fy, info.lens[0].cx, info.lens[0].cy, info.lens[1].fx, info.lens[1].fy,
                   info.lens[1].cx, info.lens[1].cy, info.lens[0].xi));
}

}  // namespace

void InsvSetStreamSize(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return;
    std::lock_guard<std::mutex> lk(gMu);
    if (!gInfo.valid || (gInfo.streamW == w && gInfo.streamH == h)) return;
    gInfo.streamW = w;
    gInfo.streamH = h;
    applyCalib(gCalib, gInfo);
}

int InsvReadAt(uint64_t offset, void* dst, size_t len) {
    std::lock_guard<std::mutex> lk(gMu);
    if (gFd < 0) return -1;
    if (offset >= gFileLen) return 0;
    if (offset + len > gFileLen) len = (size_t)(gFileLen - offset);
    return preadFull(gFd, offset, dst, len);
}

uint64_t InsvFileLength() {
    std::lock_guard<std::mutex> lk(gMu);
    return gFileLen;
}

void InsvClear() {
    std::lock_guard<std::mutex> lk(gMu);
    if (gFd >= 0) close(gFd);
    gFd = -1;
    gFileLen = 0;
    gInfo = InsvInfo{};
    gCalib = CalibState{};
    gFramePts.clear();
}

bool InsvLoad(const char* path, int fd) {
    int myFd = -1;
    if (fd >= 0) {
        myFd = dup(fd);
    } else if (path && path[0]) {
        myFd = open(path, O_RDONLY | O_CLOEXEC);
    }
    if (myFd < 0) return false;
    struct stat st {};
    if (fstat(myFd, &st) != 0 || st.st_size < (off_t)(kFooterLen + kRecordHeaderLen + 32)) {
        close(myFd);
        return false;
    }
    const uint64_t fileLen = (uint64_t)st.st_size;
    uint8_t magic[32];
    if (preadFull(myFd, fileLen - 32, magic, 32) != 32 || std::memcmp(magic, kMagic, 32) != 0) {
        close(myFd);
        return false;
    }

    uint8_t foot[kFooterLen];
    if (preadFull(myFd, fileLen - kFooterLen, foot, kFooterLen) != (int)kFooterLen) {
        close(myFd);
        return false;
    }
    const uint64_t dirLen = u32le(foot + 2);
    const uint64_t trailerLen = u32le(foot + 38);
    if (trailerLen + kRecordHeaderLen > fileLen || dirLen == 0 || (dirLen % 10) != 0 || dirLen > (1u << 20)) {
        close(myFd);
        return false;
    }
    const uint64_t base = fileLen - trailerLen - kRecordHeaderLen;
    const uint64_t dirEnd = fileLen - kFooterLen;
    if (dirLen > dirEnd || dirEnd - dirLen < base) {
        close(myFd);
        return false;
    }
    const uint64_t dirStart = dirEnd - dirLen;
    std::vector<uint8_t> dir((size_t)dirLen);
    if (preadFull(myFd, dirStart, dir.data(), (size_t)dirLen) != (int)dirLen) {
        close(myFd);
        return false;
    }

    InsvInfo info;
    info.valid = true;
    for (uint64_t i = 0; i + 10 <= dirLen; i += 10) {
        const uint16_t id = u16le(&dir[(size_t)i]);
        const uint32_t sz = u32le(&dir[(size_t)i + 2]);
        const uint32_t off = u32le(&dir[(size_t)i + 6]);
        if (id == 0 && sz == 0 && off == 0) continue;
        const uint64_t payload = base + (uint64_t)off + kRecordHeaderLen;
        if (sz == 0 || payload + sz > dirStart) continue;
        bool merged = false;
        for (auto& e : info.records) {
            if (e.id == id) {
                if (sz > e.size) {
                    e.offset = payload;
                    e.size = sz;
                }
                merged = true;
                break;
            }
        }
        if (!merged) info.records.push_back(InsvRecordLoc{id, payload, sz});
    }
    auto findRec = [&](uint16_t id) -> const InsvRecordLoc* {
        for (const auto& e : info.records)
            if (e.id == id) return &e;
        return nullptr;
    };

    const InsvRecordLoc* idRec = findRec(kRecIdentity);
    if (!idRec || idRec->size > 16u * 1024 * 1024) {
        close(myFd);
        return false;
    }
    std::vector<uint8_t> idBytes((size_t)idRec->size);
    if (preadFull(myFd, idRec->offset, idBytes.data(), (size_t)idRec->size) != (int)idRec->size) {
        close(myFd);
        return false;
    }
    CalibState calib;
    parseIdentity(idBytes, info, calib);
    applyCalib(calib, info);
    if (info.model.empty() && info.calibString.empty() && !idRec) {
        close(myFd);
        return false;
    }

    // Record layout for motion / stamps.
    if (const InsvRecordLoc* r = findRec(kRecImu)) {
        info.imuOffset = r->offset;
        info.imuSize = r->size;
    }
    const InsvRecordLoc* st4 = findRec(kRecStamps);
    const InsvRecordLoc* stC = findRec(kRecStampsB);
    if (st4) {
        info.stampsBOffset = st4->offset;
        info.stampsBSize = st4->size;
        info.stampsBCount = (uint32_t)(st4->size / 16);
        info.stampsAOffset = st4->offset;
        info.stampsASize = st4->size;
        info.stampsACount = info.stampsBCount;
    }
    if (stC) {
        // Stream 0 (right eye / lens A) is the second sensor: 0x000c.
        info.stampsAOffset = stC->offset;
        info.stampsASize = stC->size;
        info.stampsACount = (uint32_t)(stC->size / 16);
    }

    Log::Write(Log::Level::Info,
               Fmt("insv meta: model=%s fw=%s gamma=%s ilog=%d records=%zu imu=%lluB frames=%u/%u readoutMs=%.2f gyroMs=%.2f fps=%.0f",
                   info.model.c_str(), info.firmware.c_str(), info.gammaMode.c_str(), info.ilog ? 1 : 0,
                   info.records.size(), (unsigned long long)info.imuSize, info.stampsACount, info.stampsBCount,
                   info.readoutMs, info.gyroOffsetMs, info.fps));

    // Per-frame timeline from the capture stamps (0x000c = stream 0 / right
    // eye, first frame normalized to 0). The container PTS grid follows the
    // same capture timeline including in-camera drop gaps (verified within
    // ~0.15 ms on X6 clips); reading the sample table through MediaExtractor
    // would instead decode-fetch every sample — over an SMB proxy FD that
    // streams the whole clip before playback can start.
    {
        auto buildPts = [&](uint64_t off, uint32_t sz, std::vector<int64_t>& out) -> bool {
            out.clear();
            if (sz < 32 || sz > 64u * 1024 * 1024) return false;
            std::vector<uint8_t> sb((size_t)sz);
            if (preadFull(myFd, off, sb.data(), (size_t)sz) != (int)sz) return false;
            const size_t cnt = (size_t)sz / 16;
            out.reserve(cnt);
            int64_t t0 = (int64_t)u64le(&sb[0]);
            int64_t prev = 0;
            for (size_t i = 0; i < cnt; i++) {
                int64_t t = (int64_t)u64le(&sb[i * 16]) - t0;
                if (t < prev) t = prev;  // guard against any non-monotonic jitter
                out.push_back(t);
                prev = t;
            }
            return out.size() >= 2;
        };
        std::vector<int64_t> pts;
        if (!buildPts(info.stampsAOffset, info.stampsASize, pts)) {
            buildPts(info.stampsBOffset, info.stampsBSize, pts);
        }
        std::lock_guard<std::mutex> lk(gMu);
        if (gFd >= 0) close(gFd);
        gFd = myFd;
        gFileLen = fileLen;
        gInfo = info;
        gCalib = calib;
        gFramePts = std::move(pts);
        Log::Write(Log::Level::Info, Fmt("insv frame pts=%zu (from stamps)", gFramePts.size()));
    }
    return true;
}

bool InsvIsActive() {
    std::lock_guard<std::mutex> lk(gMu);
    return gInfo.valid;
}

const InsvInfo& InsvActive() {
    // Small race-free-enough snapshot accessor: callers use it after InsvLoad
    // completed; never mutated concurrently except InsvClear between clips.
    return gInfo;
}

void InsvSetFramePts(std::vector<int64_t> pts) {
    std::lock_guard<std::mutex> lk(gMu);
    gFramePts = std::move(pts);
}

std::vector<int64_t> InsvFramePts() {
    std::lock_guard<std::mutex> lk(gMu);
    return gFramePts;
}

int InsvFrameIndexForUs(int64_t ptsUs) {
    std::lock_guard<std::mutex> lk(gMu);
    if (gFramePts.empty()) return -1;
    // Presentation order: the frame on screen at ptsUs is the last one whose
    // PTS has been reached (the decoder holds it until the next arrives).
    const int64_t bias = 2000;  // tolerate clock/PTS rounding
    auto it = std::upper_bound(gFramePts.begin(), gFramePts.end(), ptsUs + bias);
    if (it == gFramePts.begin()) return 0;
    int idx = (int)(it - gFramePts.begin()) - 1;
    if (idx >= (int)gFramePts.size()) idx = (int)gFramePts.size() - 1;
    return idx;
}

bool InsvReadImu(std::vector<InsvImuSample>& out) {
    out.clear();
    InsvInfo info;
    int fd = -1;
    uint64_t len = 0;
    {
        std::lock_guard<std::mutex> lk(gMu);
        info = gInfo;
        fd = gFd;
        len = gFileLen;
    }
    if (fd < 0 || info.imuSize < 20 || info.imuOffset >= len) return false;
    uint64_t size = std::min<uint64_t>(info.imuSize, len - info.imuOffset);
    size -= size % 20;
    if (size < 20 * 16) return false;
    std::vector<uint8_t> buf((size_t)size);
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (gFd < 0) return false;
        if (preadFull(gFd, info.imuOffset, buf.data(), (size_t)size) != (int)size) return false;
    }
    const float accScale = 1.f / (info.accLsbPerG > 0.f ? info.accLsbPerG : 1024.f);
    const float gyrScale = 1.f / (info.gyroLsbPerDps > 0.f ? info.gyroLsbPerDps : 16.384f);
    out.reserve(size / 20);
    uint64_t lastT = 0;
    for (size_t i = 0; i + 20 <= buf.size(); i += 20) {
        const uint64_t t = u64le(buf.data() + i);
        if (t == 0 || (lastT != 0 && t <= lastT)) break;
        lastT = t;
        InsvImuSample s;
        s.tUs = t;
        for (int k = 0; k < 3; k++) {
            int raw = (int)u16le(buf.data() + i + 8 + 2 * k) - 32768;
            s.accG[k] = (float)raw * accScale;
        }
        for (int k = 0; k < 3; k++) {
            int raw = (int)u16le(buf.data() + i + 14 + 2 * k) - 32768;
            s.gyrDps[k] = (float)raw * gyrScale;
        }
        out.push_back(s);
    }
    return !out.empty();
}

bool InsvReadStamps(uint64_t offset, uint64_t size, std::vector<InsvFrameStamp>& out) {
    out.clear();
    if (size < 16) return false;
    uint64_t len = InsvFileLength();
    if (len == 0 || offset >= len) return false;
    uint64_t n = std::min<uint64_t>(size, len - offset);
    n -= n % 16;
    if (n < 16) return false;
    std::vector<uint8_t> buf((size_t)n);
    if (InsvReadAt(offset, buf.data(), (size_t)n) != (int)n) return false;
    out.reserve(n / 16);
    for (size_t i = 0; i + 16 <= buf.size(); i += 16) {
        uint64_t t = u64le(buf.data() + i);
        if (t == 0) break;
        out.push_back(InsvFrameStamp{t, f64le(buf.data() + i + 8)});
    }
    return !out.empty();
}
