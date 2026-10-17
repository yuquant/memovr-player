#include "player.h"
#include "pch.h"
#include "common.h"
#include "osv_stab.h"
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <chrono>
#include <algorithm>
#include <cstring>
#include <string>
#include <mutex>
#include <vector>

static std::mutex gStillMu;
static std::vector<uint8_t> gStillRgba;
static int gStillW = 0;
static int gStillH = 0;
static bool gStillPending = false;

void EnqueueStillImage(int w, int h, const uint8_t* rgba, size_t bytes) {
    if (!rgba || w <= 0 || h <= 0 || bytes < (size_t)w * (size_t)h * 4u) return;
    std::lock_guard<std::mutex> lock(gStillMu);
    gStillRgba.assign(rgba, rgba + (size_t)w * (size_t)h * 4u);
    gStillW = w;
    gStillH = h;
    gStillPending = true;
}

bool TakePendingStillImage(std::vector<uint8_t>& rgba, int& w, int& h) {
    std::lock_guard<std::mutex> lock(gStillMu);
    if (!gStillPending) return false;
    rgba.swap(gStillRgba);
    w = gStillW;
    h = gStillH;
    gStillPending = false;
    gStillRgba.clear();
    return w > 0 && h > 0 && rgba.size() >= (size_t)w * (size_t)h * 4u;
}

static std::atomic<CPlayer*> gLivePlayer{nullptr};
static JavaVM* gBufVm = nullptr;
static jobject gBufActivity = nullptr;
static jmethodID gPollHold = nullptr;

extern "C" JNIEXPORT void JNICALL
Java_com_vrcam_osvplayer_VrActivity_nativeBindBufferClock(JNIEnv* env, jobject thiz) {
    env->GetJavaVM(&gBufVm);
    if (gBufActivity) env->DeleteGlobalRef(gBufActivity);
    gBufActivity = env->NewGlobalRef(thiz);
    jclass cls = env->GetObjectClass(thiz);
    gPollHold = cls ? env->GetMethodID(cls, "pollBufferHold", "(J)Z") : nullptr;
    if (cls) env->DeleteLocalRef(cls);
}

static bool PollBufferHold(int64_t positionUs) {
    if (!gBufVm || !gBufActivity || !gPollHold) return false;
    JNIEnv* env = nullptr;
    if (gBufVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (gBufVm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
    }
    jboolean hold = env->CallBooleanMethod(gBufActivity, gPollHold, (jlong)positionUs);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    return hold == JNI_TRUE;
}

static int64_t NowUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

CPlayer::CPlayer()
    : mProbeExtractor(nullptr),
      mFd(-1),
      mOffset(0),
      mLength(-1),
      mOwnFd(false),
      mStarted(false),
      mStop(false),
      mClockT0Us(0),
      mClockOn(false),
      mDurationUs(0),
      mPositionUs(0),
      mSeekTargetUs(-1),
      mPaused(false),
      mRate(1.0f),
      mVolume(1.0f),
      mSync(nullptr),
      mAudioTrack(-1),
      mHevcCount(0) {
    mHevcTrack[0] = -1;
    mHevcTrack[1] = -1;
}

static bool IsHttpUrl(const char* source) {
    return source && (strncmp(source, "http://", 7) == 0 || strncmp(source, "https://", 8) == 0);
}

CPlayer::~CPlayer() {
    stop();
    if (mProbeExtractor) {
        AMediaExtractor_delete(mProbeExtractor);
        mProbeExtractor = nullptr;
    }
    if (mOwnFd && mFd >= 0) close(mFd);
}

bool CPlayer::setDataSource(const char* source, int32_t& videoWidth, int32_t& videoHeight) {
    if (!source || !source[0]) return false;
    if (IsHttpUrl(source)) {
        return openExtractorUrl(source, videoWidth, videoHeight);
    }
    struct stat st {};
    if (stat(source, &st) < 0) {
        Log::Write(Log::Level::Error, Fmt("stat(%s) failed errno=%d", source, errno));
        return false;
    }
    mUrl.clear();
    if (mFd >= 0 && mOwnFd) close(mFd);
    mFd = open(source, O_RDONLY);
    mOwnFd = true;
    if (mFd < 0) {
        Log::Write(Log::Level::Error, Fmt("open(%s) failed errno=%d", source, errno));
        return false;
    }
    return openExtractor(mFd, 0, st.st_size, videoWidth, videoHeight);
}

bool CPlayer::setDataSourceFd(int fd, int64_t offset, int64_t length, int32_t& videoWidth, int32_t& videoHeight) {
    mUrl.clear();
    mFd = dup(fd);
    mOwnFd = true;
    if (mFd < 0) {
        mFd = fd;
        mOwnFd = false;
    }
    if (length <= 0) {
        length = lseek(mFd, 0, SEEK_END);
        lseek(mFd, 0, SEEK_SET);
    }
    return openExtractor(mFd, offset, length, videoWidth, videoHeight);
}

bool CPlayer::openExtractorUrl(const char* url, int32_t& videoWidth, int32_t& videoHeight) {
    mUrl = url ? url : "";
    if (mFd >= 0 && mOwnFd) {
        close(mFd);
        mFd = -1;
    }
    mOwnFd = false;
    mOffset = 0;
    mLength = -1;
    if (!mProbeExtractor) mProbeExtractor = AMediaExtractor_new();
    Log::Write(Log::Level::Info, Fmt("open osv from url=%s", mUrl.c_str()));
    if (AMediaExtractor_setDataSource(mProbeExtractor, mUrl.c_str()) != AMEDIA_OK) {
        Log::Write(Log::Level::Error, "AMediaExtractor_setDataSource(url) failed");
        return false;
    }
    return scanTracks(videoWidth, videoHeight);
}

bool CPlayer::openExtractor(int fd, int64_t offset, int64_t length, int32_t& videoWidth, int32_t& videoHeight) {
    mOffset = offset;
    mLength = length;
    if (!mProbeExtractor) mProbeExtractor = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(mProbeExtractor, fd, offset, length) != AMEDIA_OK) return false;
    return scanTracks(videoWidth, videoHeight);
}

bool CPlayer::scanTracks(int32_t& videoWidth, int32_t& videoHeight) {
    mHevcCount = 0;
    mAudioTrack = -1;
    mDurationUs = 0;
    videoWidth = videoHeight = 0;
    struct Cand {
        int32_t index;
        int32_t w;
        int32_t h;
        std::string mime;
        int64_t dur;
    };
    std::vector<Cand> videos;
    size_t n = AMediaExtractor_getTrackCount(mProbeExtractor);
    Log::Write(Log::Level::Error, Fmt("extractor tracks=%zu", n));
    for (size_t i = 0; i < n; i++) {
        AMediaFormat* format = AMediaExtractor_getTrackFormat(mProbeExtractor, i);
        const char* mime = nullptr;
        AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &mime);
        int32_t w = 0, h = 0;
        int64_t dur = 0;
        AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &w);
        AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &h);
        AMediaFormat_getInt64(format, AMEDIAFORMAT_KEY_DURATION, &dur);
        Log::Write(Log::Level::Error,
                   Fmt("track %zu mime=%s %dx%d", i, mime ? mime : "null", w, h));
        if (mime && strncmp(mime, "video/", 6) == 0) {
            // Skip still-image "video" attachments (cover art) — they deadlock stereo pairing.
            const bool still = strstr(mime, "image") != nullptr
                    || strcmp(mime, "video/mjpeg") == 0
                    || strcmp(mime, "video/unknown") == 0;
            if (!still) {
                Cand c;
                c.index = (int32_t)i;
                c.w = w;
                c.h = h;
                c.mime = mime;
                c.dur = dur;
                videos.push_back(std::move(c));
            } else {
                Log::Write(Log::Level::Error, Fmt("skip still video track %zu mime=%s", i, mime));
            }
        } else if (mime && strstr(mime, "audio/") && mAudioTrack < 0) {
            mAudioTrack = (int32_t)i;
            if (dur > 0) mDurationUs = dur;
        }
        AMediaFormat_delete(format);
    }
    // Prefer the largest real bitstream. Dual-track only when a second stream looks like
    // a stereo mate (Osmo .osv): similar pixel count, not a tiny secondary.
    int best = -1;
    int64_t bestArea = -1;
    for (int i = 0; i < (int)videos.size(); i++) {
        int64_t area = (int64_t)std::max(1, videos[i].w) * (int64_t)std::max(1, videos[i].h);
        if (area > bestArea) {
            bestArea = area;
            best = i;
        }
    }
    if (best >= 0) {
        mHevcTrack[0] = videos[best].index;
        mVideoMime[0] = videos[best].mime;
        videoWidth = videos[best].w;
        videoHeight = videos[best].h;
        if (videos[best].dur > 0) mDurationUs = videos[best].dur;
        mHevcCount = 1;
        int mate = -1;
        for (int i = 0; i < (int)videos.size(); i++) {
            if (i == best) continue;
            int64_t area = (int64_t)std::max(1, videos[i].w) * (int64_t)std::max(1, videos[i].h);
            // Stereo mates are near-equal (e.g. dual 4K fisheye). Cover/logo tracks are tiny.
            if (area * 5 < bestArea || bestArea * 5 < area) continue;
            if (videos[i].mime != videos[best].mime) continue;
            mate = i;
            break;
        }
        if (mate >= 0) {
            mHevcTrack[1] = videos[mate].index;
            mVideoMime[1] = videos[mate].mime;
            mHevcCount = 2;
        }
    }
    Log::Write(Log::Level::Error, Fmt("hevcCount=%d tracks=%d,%d audio=%d size=%dx%d durationUs=%lld",
                                      mHevcCount, mHevcTrack[0], mHevcTrack[1], mAudioTrack,
                                      videoWidth, videoHeight, (long long)mDurationUs.load()));
    return mHevcCount > 0;
}

void CPlayer::setVolume(float v) {
    if (v < 0.f) v = 0.f;
    if (v > 1.f) v = 1.f;
    mVolume.store(v);
}

void CPlayer::seekToUs(int64_t us) {
    if (us < 0) us = 0;
    const int64_t dur = mDurationUs.load();
    if (dur > 0 && us > dur) us = dur;
    mSeekTargetUs.store(us);
}

void CPlayer::seekRelativeUs(int64_t deltaUs) {
    seekToUs(mPositionUs.load() + deltaUs);
}

void CPlayer::snapClockToPosition() {
    if (!mClockOn.load()) return;
    double r = (double)mRate.load();
    if (r < 0.01) r = 0.01;
    mClockT0Us.store(NowUs() - (int64_t)((double)mPositionUs.load() / r));
}

extern "C" JNIEXPORT void JNICALL
Java_com_vrcam_osvplayer_VrActivity_nativeSubmitStillImage(JNIEnv* env, jclass, jint w, jint h, jobject buffer) {
    if (!buffer || w <= 0 || h <= 0) return;
    void* ptr = env->GetDirectBufferAddress(buffer);
    jlong cap = env->GetDirectBufferCapacity(buffer);
    if (!ptr || cap <= 0) return;
    EnqueueStillImage((int)w, (int)h, static_cast<const uint8_t*>(ptr), (size_t)cap);
}

extern "C" JNIEXPORT void JNICALL
Java_com_vrcam_osvplayer_VrActivity_nativeSnapPlaybackClock(JNIEnv*, jclass) {
    CPlayer* player = gLivePlayer.load();
    if (player) player->snapClockToPosition();
}

void CPlayer::togglePause() {
    mPaused.store(!mPaused.load());
    if (!mPaused.load()) {
        if (mClockOn.load()) {
            double r = (double)mRate.load();
            if (r < 0.01) r = 0.01;
            mClockT0Us.store(NowUs() - (int64_t)((double)mPositionUs.load() / r));
        }
    }
}

void CPlayer::toggleSlowMotion() {
    const float next = isSlowMotion() ? 1.0f : 0.2f;
    mRate.store(next);
    if (mClockOn.load()) {
        double r = (double)next;
        if (r < 0.01) r = 0.01;
        mClockT0Us.store(NowUs() - (int64_t)((double)mPositionUs.load() / r));
    }
    Log::Write(Log::Level::Info, Fmt("playback rate=%.2f", next));
}

bool CPlayer::start(ANativeWindow* leftWin, ANativeWindow* rightWin, VideoSurfaceSync* sync) {
    if (mStarted.exchange(true)) return true;
    if (!leftWin && !rightWin) {
        mStarted = false;
        return false;
    }
    if (mWorker.joinable()) {
        mStop = true;
        mWorker.join();
    }
    mSync = sync;
    mStop = false;
    mClockOn = false;
    if (mProbeExtractor) {
        AMediaExtractor_delete(mProbeExtractor);
        mProbeExtractor = nullptr;
    }
    // Must be joinable: Quest cannot open a second HEVC pair until this thread
    // has stopped and deleted both decoders.
    mWorker = std::thread([this, leftWin, rightWin]() { runStereo(leftWin, rightWin); });
    return true;
}

bool CPlayer::stop() {
    mStop = true;
    oboe::AudioStream* audio = mActiveAudioStream.exchange(nullptr);
    if (audio) {
        audio->pause();
        audio->flush();
        audio->stop();
    }
    if (mWorker.joinable()) {
        mWorker.join();
    }
    mStarted.store(false);
    return true;
}

void CPlayer::runStereo(ANativeWindow* leftWin, ANativeWindow* rightWin) {
    gLivePlayer.store(this);
    struct ClearLive {
        ~ClearLive() { gLivePlayer.store(nullptr); }
    } clearLive;
    if (leftWin) ANativeWindow_acquire(leftWin);
    if (rightWin) ANativeWindow_acquire(rightWin);

    ANativeWindow* win[2] = {leftWin, rightWin};
    // 0:v:0 = Right, 0:v:1 = Left
    int hevcToEye[2] = {1, 0};
    if (mHevcCount == 1) hevcToEye[0] = 0;

    AMediaExtractor* ex = AMediaExtractor_new();
    media_status_t openSt = AMEDIA_ERROR_UNKNOWN;
    if (!mUrl.empty()) {
        openSt = AMediaExtractor_setDataSource(ex, mUrl.c_str());
    } else {
        openSt = AMediaExtractor_setDataSourceFd(ex, mFd, mOffset, mLength);
    }
    if (openSt != AMEDIA_OK) {
        Log::Write(Log::Level::Error, Fmt("stereo extractor failed status=%d url=%s", openSt, mUrl.c_str()));
        if (leftWin) ANativeWindow_release(leftWin);
        if (rightWin) ANativeWindow_release(rightWin);
        return;
    }
    for (int i = 0; i < mHevcCount; i++) {
        AMediaExtractor_selectTrack(ex, mHevcTrack[i]);
    }

    AMediaCodec* audioCodec = nullptr;
    std::shared_ptr<oboe::AudioStream> audioStream;
    int32_t audioCh = 0, audioRate = 0;
    if (mAudioTrack >= 0) {
        AMediaExtractor_selectTrack(ex, mAudioTrack);
        AMediaFormat* af = AMediaExtractor_getTrackFormat(ex, mAudioTrack);
        const char* amime = nullptr;
        AMediaFormat_getString(af, AMEDIAFORMAT_KEY_MIME, &amime);
        AMediaFormat_getInt32(af, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &audioCh);
        AMediaFormat_getInt32(af, AMEDIAFORMAT_KEY_SAMPLE_RATE, &audioRate);
        // Some containers omit these until first decode — Oboe rejects 0.
        if (audioCh <= 0) audioCh = 2;
        if (audioRate <= 0) audioRate = 48000;
        audioCodec = AMediaCodec_createDecoderByType(amime ? amime : "audio/mp4a-latm");
        if (!audioCodec) {
            Log::Write(Log::Level::Error, Fmt("audio decoder create failed mime=%s", amime ? amime : "?"));
            AMediaFormat_delete(af);
        } else {
            media_status_t acfg = AMediaCodec_configure(audioCodec, af, nullptr, nullptr, 0);
            AMediaFormat_delete(af);
            if (acfg != AMEDIA_OK) {
                Log::Write(Log::Level::Error, Fmt("audio codec configure failed %d", acfg));
                AMediaCodec_delete(audioCodec);
                audioCodec = nullptr;
            } else {
                AMediaCodec_start(audioCodec);
                oboe::AudioStreamBuilder b;
                b.setDirection(oboe::Direction::Output);
                b.setUsage(oboe::Usage::Media);
                b.setContentType(oboe::ContentType::Movie);
                b.setPerformanceMode(oboe::PerformanceMode::LowLatency);
                b.setSharingMode(oboe::SharingMode::Shared);
                b.setFormat(oboe::AudioFormat::I16);
                b.setChannelCount(audioCh);
                b.setSampleRate(audioRate);
                oboe::Result ar = b.openStream(audioStream);
                if (ar != oboe::Result::OK) {
                    Log::Write(Log::Level::Error,
                               Fmt("oboe LowLatency open failed (%s), retry None",
                                   oboe::convertToText(ar)));
                    b.setPerformanceMode(oboe::PerformanceMode::None);
                    ar = b.openStream(audioStream);
                }
                if (ar == oboe::Result::OK) {
                    mActiveAudioStream.store(audioStream.get());
                    audioStream->start();
                    Log::Write(Log::Level::Error,
                               Fmt("audio ready track=%d ch=%d rate=%d mime=%s",
                                   mAudioTrack, audioCh, audioRate, amime ? amime : "?"));
                } else {
                    Log::Write(Log::Level::Error,
                               Fmt("oboe open failed (%s) — silent. track=%d ch=%d rate=%d",
                                   oboe::convertToText(ar), mAudioTrack, audioCh, audioRate));
                    audioStream.reset();
                }
            }
        }
    } else {
        Log::Write(Log::Level::Error, "no audio track in container");
    }

    AMediaCodec* codecs[2] = {nullptr, nullptr};
    for (int i = 0; i < mHevcCount; i++) {
        const int eye = hevcToEye[i];
        ANativeWindow* w = win[eye] ? win[eye] : win[0];
        if (!w) continue;
        AMediaFormat* vf = AMediaExtractor_getTrackFormat(ex, mHevcTrack[i]);
        const char* vmime = mVideoMime[i].empty() ? "video/hevc" : mVideoMime[i].c_str();
        AMediaCodec* codec = AMediaCodec_createDecoderByType(vmime);
        if (!codec) {
            Log::Write(Log::Level::Error, Fmt("eye %d no decoder for %s", eye, vmime));
            AMediaFormat_delete(vf);
            continue;
        }
        media_status_t st = AMediaCodec_configure(codec, vf, w, nullptr, 0);
        AMediaFormat_delete(vf);
        if (st != AMEDIA_OK) {
            Log::Write(Log::Level::Error, Fmt("eye %d codec configure %d mime=%s track %d", eye, st, vmime, mHevcTrack[i]));
            AMediaCodec_delete(codec);
            continue;
        }
        AMediaCodec_start(codec);
        codecs[eye] = codec;
        Log::Write(Log::Level::Info, Fmt("eye %d decoder started track=%d", eye, mHevcTrack[i]));
    }
    // Second 4K session sometimes fails if started in the same instant; retry once.
    for (int i = 0; i < mHevcCount; i++) {
        const int eye = hevcToEye[i];
        if (codecs[eye]) continue;
        ANativeWindow* w = win[eye] ? win[eye] : win[0];
        if (!w) continue;
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        AMediaFormat* vf = AMediaExtractor_getTrackFormat(ex, mHevcTrack[i]);
        const char* vmime = mVideoMime[i].empty() ? "video/hevc" : mVideoMime[i].c_str();
        AMediaCodec* codec = AMediaCodec_createDecoderByType(vmime);
        if (!codec) {
            AMediaFormat_delete(vf);
            continue;
        }
        media_status_t st = AMediaCodec_configure(codec, vf, w, nullptr, 0);
        AMediaFormat_delete(vf);
        if (st != AMEDIA_OK) {
            Log::Write(Log::Level::Error, Fmt("eye %d codec retry failed %d", eye, st));
            AMediaCodec_delete(codec);
            continue;
        }
        AMediaCodec_start(codec);
        codecs[eye] = codec;
        Log::Write(Log::Level::Info, Fmt("eye %d decoder retry started track=%d", eye, mHevcTrack[i]));
    }

    ssize_t pendingIdx[2] = {-1, -1};
    int64_t pendingPts[2] = {0, 0};
    // 50fps frame is 20ms; 20ms slack can pair frame N with N+1.
    constexpr int64_t kPairSlackUs = 4000;

    auto dropPending = [&](int eye) {
        if (eye < 0 || eye > 1 || pendingIdx[eye] < 0 || !codecs[eye]) return;
        AMediaCodec_releaseOutputBuffer(codecs[eye], pendingIdx[eye], false);
        pendingIdx[eye] = -1;
    };

    auto pullEye = [&](int eye) {
        if (eye < 0 || eye > 1 || !codecs[eye]) return;
        while (pendingIdx[eye] < 0) {
            AMediaCodecBufferInfo info{};
            ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(codecs[eye], &info, 0);
            if (outIdx < 0) {
                if (outIdx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                    Log::Write(Log::Level::Info, Fmt("eye %d buffers changed", eye));
                    continue;
                } else if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                    Log::Write(Log::Level::Info, Fmt("eye %d format changed", eye));
                    continue;
                } else if (outIdx == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                    break;
                }
                break;
            }
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
                Log::Write(Log::Level::Info, Fmt("eye %d EOS in output buffer", eye));
                break;
            }
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
                AMediaCodec_releaseOutputBuffer(codecs[eye], outIdx, false);
                continue;
            }
            pendingIdx[eye] = outIdx;
            pendingPts[eye] = info.presentationTimeUs;
            break;
        }
    };

    auto havePairedFrame = [&]() {
        if (!codecs[0] || !codecs[1] || pendingIdx[0] < 0 || pendingIdx[1] < 0) return false;
        int64_t d = pendingPts[0] - pendingPts[1];
        return d <= kPairSlackUs && d >= -kPairSlackUs;
    };

    auto rateSafe = [&]() -> double {
        double r = (double)mRate.load();
        return r < 0.01 ? 0.01 : r;
    };
    auto clockT0ForPts = [&](int64_t pts) -> int64_t {
        return NowUs() - (int64_t)((double)pts / rateSafe());
    };
    auto mediaNowUs = [&]() -> int64_t {
        return (int64_t)((double)(NowUs() - mClockT0Us.load()) * rateSafe());
    };

    // Returns true when a frame was released to the surface (visible update).
    auto presentPaired = [&](bool forcePresent) -> bool {
        const bool dual = codecs[0] && codecs[1];
        if (dual && havePairedFrame()) {
            // Already paired! Just wait for render.
        } else {
            pullEye(0);
            pullEye(1);
            if (dual) {
                for (int i = 0; i < 12; i++) {
                    if (pendingIdx[0] < 0 || pendingIdx[1] < 0) break;
                    int64_t d = pendingPts[0] - pendingPts[1];
                    int64_t slack = mClockOn.load() ? kPairSlackUs : 60000;
                    if (d <= slack && d >= -slack) break;
                    if (d > 0) {
                        dropPending(1);
                        pullEye(1);
                    } else {
                        dropPending(0);
                        pullEye(0);
                    }
                }
            }
        }

        if (dual) {
            if (!havePairedFrame()) return false;
            // Pico draws left then right; do not push N+1 until both eyes sampled N.
            // Scrub-while-paused must still push a frame even during stereo render.
            if (!forcePresent && mSync && mSync->inStereoRender.load() && mClockOn.load()) return false;

            const int64_t pairPts = (pendingPts[0] < pendingPts[1]) ? pendingPts[1] : pendingPts[0];
            if (!mClockOn.load()) {
                mClockT0Us = clockT0ForPts(pairPts);
                mClockOn = true;
                Log::Write(Log::Level::Info, Fmt("stereo clock on. pairPts=%lld", (long long)pairPts));
            }
            const int64_t late = mediaNowUs() - pairPts;
            if (!forcePresent && late < -8000) return false;
            
            // Drop heavily late frames on sync check (keep presenting while scrubbing)
            if (!forcePresent && late > 80000) {
                dropPending(0);
                dropPending(1);
                mPositionUs = pairPts;
                mClockT0Us = clockT0ForPts(pairPts); // reset clock T0 to recover smoothly
                return false;
            }

            AMediaCodec_releaseOutputBuffer(codecs[0], pendingIdx[0], true);
            AMediaCodec_releaseOutputBuffer(codecs[1], pendingIdx[1], true);
            pendingIdx[0] = pendingIdx[1] = -1;
            mPositionUs = pairPts;
            return true;
        }

        const int eye = codecs[0] ? 0 : 1;
        if (pendingIdx[eye] < 0) return false;
        // Single-plane / mono: SurfaceTexture is latched once per frame in UpdateVideoTextures,
        // so blocking presents on inStereoRender only delays the first picture.
        if (!forcePresent && mSync && mSync->inStereoRender.load() && mClockOn.load()
            && codecs[0] && codecs[1]) {
            return false;
        }
        if (!mClockOn.load()) {
            mClockT0Us = clockT0ForPts(pendingPts[eye]);
            mClockOn = true;
            Log::Write(Log::Level::Info, Fmt("mono clock on. eye=%d pts=%lld", eye, (long long)pendingPts[eye]));
        }
        const int64_t late = mediaNowUs() - pendingPts[eye];
        if (!forcePresent && late < -8000) return false;
        
        // Drop heavily late frames
        if (!forcePresent && late > 80000) {
            dropPending(eye);
            mPositionUs = pendingPts[eye];
            mClockT0Us = clockT0ForPts(pendingPts[eye]); // reset clock T0
            return false;
        }

        AMediaCodec_releaseOutputBuffer(codecs[eye], pendingIdx[eye], true);
        mPositionUs = pendingPts[eye];
        pendingIdx[eye] = -1;
        return true;
    };

    bool fedSample = false;
    int64_t eosSinceUs = 0;
    // After seek while paused, keep decoding until one frame is shown on the surface.
    bool scrubPreview = false;
    int64_t scrubPreviewSinceUs = 0;
    // Startup / seek: decode the picture at the new position even while SMB is
    // still filling the 10s cushion, then freeze on that frame until playback may run.
    bool previewPending = true;
    bool shownDuringHold = false;
    // Report the bar position while the seek picture is held, so the keyframe's
    // earlier PTS is not treated as a second seek.
    int64_t holdReportUs = -1;
    int previewFed[2] = {0, 0};
    // AVC often needs several NALs (SPS already in CSD + IDR slices) before the first picture.
    int previewBudget = (mHevcCount <= 1) ? 8 : 1;
    int previewWait = 0;
    int64_t waitSamplesSinceUs = NowUs();
    // Hold the first picture until the opening IMU window is smoothed, but
    // never longer than this after that picture is on screen.
    bool stabGate = true;
    bool stabAnchored = false;
    int64_t stabHoldSinceUs = 0;
    auto stabHold = [&]() -> bool {
        if (!stabGate || OsvStabOpeningReady()) return false;
        if (stabHoldSinceUs == 0) stabHoldSinceUs = NowUs();
        return NowUs() - stabHoldSinceUs < 2000000;
    };

    int stallRecoverCount = 0;
    // Not static: a previous clip must not leave this thread believing it is still held.
    int64_t lastPollUs = 0;
    bool bufferHold = false;
    auto applySeek = [&](int64_t targetUs) {
        dropPending(0);
        dropPending(1);
        if (codecs[0]) AMediaCodec_flush(codecs[0]);
        if (codecs[1]) AMediaCodec_flush(codecs[1]);
        if (audioCodec) AMediaCodec_flush(audioCodec);
        if (mSync) {
            mSync->drain = false;
            mSync->inStereoRender = false;
        }
        mClockOn = false;
        mPositionUs = targetUs;
        fedSample = false;
        eosSinceUs = 0;
        stallRecoverCount = 0; // reset stall counter
        lastPollUs = NowUs();
        holdReportUs = targetUs;
        // Startup calls seek(0) while the resume position is already queued.
        // Reading 0 here would learn the wrong byte correction.
        if (mSeekTargetUs.load() >= 0) {
            bufferHold = true;
            previewPending = true;
            shownDuringHold = false;
            previewFed[0] = previewFed[1] = 0;
            previewBudget = (mHevcCount <= 1) ? 8 : 1;
            previewWait = 0;
            pendingIdx[0] = -1;
            pendingIdx[1] = -1;
            Log::Write(Log::Level::Info, Fmt("seek to %lld us (deferred)", (long long)targetUs));
            return;
        }
        // Retarget SMB before the extractor reads, so the keyframe is not stuck
        // behind a 10s download of the old or estimated offset.
        bufferHold = PollBufferHold(targetUs);
        AMediaExtractor_seekTo(ex, targetUs, AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
        previewPending = true;
        shownDuringHold = false;
        previewFed[0] = previewFed[1] = 0;
        previewBudget = (mHevcCount <= 1) ? 8 : 1;
        previewWait = 0;
        Log::Write(Log::Level::Info, Fmt("seek to %lld us", (long long)targetUs));
        // clear internal queue states manually since MediaCodec_flush doesn't clear our custom pending buffer refs if they were somehow missed
        pendingIdx[0] = -1;
        pendingIdx[1] = -1;
    };

    applySeek(0);
    // Don't redefine fedSample here, it is set inside applySeek

    while (!mStop) {
        const int64_t seekTarget = mSeekTargetUs.exchange(-1);
        if (seekTarget >= 0) {
            applySeek(seekTarget);
            // Paused scrub: still decode+present one frame so the picture follows the bar.
            scrubPreview = mPaused.load();
            scrubPreviewSinceUs = scrubPreview ? NowUs() : 0;
            continue;
        }

        if (!stabAnchored) {
            OsvStabAnchor(mPositionUs.load());
            stabAnchored = true;
        }

        if (mPaused.load() && !scrubPreview && !previewPending) {
            if (mClockOn.load()) {
                mClockT0Us.store(clockT0ForPts(mPositionUs.load())); // keep clock frozen at current pos
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // Give up scrub preview after 20s so a bad seek cannot spin forever.
        // A slow SMB keyframe still has time to land and be shown.
        if (scrubPreview && scrubPreviewSinceUs > 0 && NowUs() - scrubPreviewSinceUs > 20000000) {
            Log::Write(Log::Level::Info, "scrub preview timed out");
            scrubPreview = false;
            scrubPreviewSinceUs = 0;
            previewPending = false;
            continue;
        }

        // SMB: poll often enough that a keyframe cannot cross the cache edge between checks.
        {
            const int64_t nowUs = NowUs();
            if (bufferHold || previewPending || nowUs - lastPollUs > 20000) {
                int64_t report = mPositionUs.load();
                if (holdReportUs >= 0 && (previewPending || shownDuringHold)) report = holdReportUs;
                bufferHold = PollBufferHold(report);
                lastPollUs = nowUs;
            }
        }

        // First picture of this seek is already on screen. Keep it until the
        // SMB cushion is ready and the opening stabilization window is in,
        // so playback does not run into an empty cache or an unstabilized start.
        if (shownDuringHold) {
            const bool waitingStab = stabHold();
            if (!bufferHold && !waitingStab) {
                shownDuringHold = false;
                holdReportUs = -1;
                stabGate = false;
            } else {
                if (mClockOn.load()) {
                    mClockT0Us.store(clockT0ForPts(mPositionUs.load()));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                continue;
            }
        }

        const bool forcePreview = previewPending || scrubPreview;
        const bool presented = presentPaired(forcePreview);
        if (presented && previewPending) {
            previewPending = false;
            if (mClockOn.load()) {
                mClockT0Us.store(clockT0ForPts(mPositionUs.load()));
            }
            Log::Write(Log::Level::Info,
                       Fmt("preview frame pts=%lld hold=%d stab=%d", (long long)mPositionUs.load(), bufferHold ? 1 : 0,
                           (stabGate && !OsvStabOpeningReady()) ? 1 : 0));
            const bool wantStab = stabGate && !OsvStabOpeningReady();
            if ((bufferHold || wantStab) && !scrubPreview) shownDuringHold = true;
            else {
                holdReportUs = -1;
                if (!scrubPreview) stabGate = false;
            }
        }
        if (scrubPreview && presented) {
            scrubPreview = false;
            scrubPreviewSinceUs = 0;
            shownDuringHold = false;
            holdReportUs = -1;
            if (mClockOn.load()) {
                mClockT0Us.store(clockT0ForPts(mPositionUs.load()));
            }
            // Stay paused: do not advance further until the next seek/unpause.
            continue;
        }
        if (shownDuringHold) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            continue;
        }

        // Hold skips further reads. Already-decoded frames still present above; the clock
        // freezes once those frames are gone, until 10s is buffered ahead of the demuxer.
        // previewPending bypasses this so the current picture can be read and shown first.
        if (!scrubPreview && bufferHold && !previewPending) {
            const bool noFrame = pendingIdx[0] < 0 && pendingIdx[1] < 0;
            if (!presented && noFrame && mClockOn.load()) {
                mClockT0Us.store(clockT0ForPts(mPositionUs.load()));
            }
            if (!presented) {
                std::this_thread::sleep_for(std::chrono::milliseconds(noFrame ? 15 : 2));
            }
            continue;
        }

        if (!mPaused.load() && mClockOn.load() && mPositionUs.load() > 0 && fedSample && stallRecoverCount < 5) {
            const int64_t diff = mediaNowUs() - mPositionUs.load();
            if (diff > 5000000) {
                // SMB underrun: freeze clock and let the cushion refill — a re-seek
                // restarts the 10s download and makes mid-clip hitching much worse.
                bufferHold = PollBufferHold(mPositionUs.load());
                if (bufferHold) {
                    mClockT0Us.store(clockT0ForPts(mPositionUs.load()));
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    continue;
                }
                // Local / non-SMB: force a re-seek to unstick MediaCodec.
                Log::Write(Log::Level::Info, Fmt("Stall detected, auto recover %d. pos=%lld diff=%lld", stallRecoverCount, (long long)mPositionUs.load(), (long long)diff));
                stallRecoverCount++;
                applySeek(mPositionUs.load());
                continue;
            }
        }

        // Mute audio while slow-mo (no pitch-preserving stretch).
        const bool playAudio = mRate.load() >= 0.99f;
        if (!mPaused.load() && audioCodec && audioStream) {
            // Drain several audio buffers per loop so SMB/video stalls don't starve PCM.
            for (int ai = 0; ai < 8; ai++) {
                AMediaCodecBufferInfo ainfo{};
                ssize_t aout = AMediaCodec_dequeueOutputBuffer(audioCodec, &ainfo, 0);
                if (aout == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                    AMediaFormat* of = AMediaCodec_getOutputFormat(audioCodec);
                    int32_t ch = 0, rate = 0;
                    if (of) {
                        AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &ch);
                        AMediaFormat_getInt32(of, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate);
                        AMediaFormat_delete(of);
                        if (ch > 0) audioCh = ch;
                        if (rate > 0) audioRate = rate;
                        Log::Write(Log::Level::Error, Fmt("audio out format ch=%d rate=%d", audioCh, audioRate));
                    }
                    continue;
                }
                if (aout < 0) break;
                uint8_t* data = AMediaCodec_getOutputBuffer(audioCodec, aout, nullptr);
                const int ch = audioCh > 0 ? audioCh : 2;
                uint32_t samples = (ainfo.size > 0) ? (uint32_t)(ainfo.size / (ch * 2)) : 0;
                // Always play PCM — do not wait for video clock. Waiting caused
                // permanent silence when SMB stalls keep resetting the clock.
                if (playAudio && data && samples > 0) {
                    const float vol = mVolume.load();
                    if (vol < 0.999f) {
                        int16_t* pcm = reinterpret_cast<int16_t*>(data);
                        const size_t n = (size_t)samples * (size_t)ch;
                        for (size_t i = 0; i < n; i++) {
                            pcm[i] = (int16_t)(pcm[i] * vol);
                        }
                    }
                    audioStream->write(data, (int32_t)samples, 20 * 1000000);  // 20ms
                }
                AMediaCodec_releaseOutputBuffer(audioCodec, aout, false);
            }
        }

        int32_t index = AMediaExtractor_getSampleTrackIndex(ex);
        int64_t pts = AMediaExtractor_getSampleTime(ex);
        if (index < 0) {
            // Extractor idle: either true EOF, or a transient SMB/cache hole.
            // Never loop to 0 unless we are actually near the end — mid-file -1
            // used to reset the progress bar after ~800ms of underrun.
            if (!fedSample) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (eosSinceUs == 0) eosSinceUs = NowUs();
            const int64_t idleUs = NowUs() - eosSinceUs;
            const int64_t pos = mPositionUs.load();
            const int64_t dur = mDurationUs.load();
            const bool nearEnd = dur > 1'000'000 && pos >= dur - 2'000'000;

            if (!nearEnd) {
                bufferHold = PollBufferHold(pos);
                if (mClockOn.load()) {
                    mClockT0Us.store(clockT0ForPts(pos));
                }
                if (idleUs < 3'000'000) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    continue;
                }
                if (stallRecoverCount < 5) {
                    Log::Write(Log::Level::Info,
                               Fmt("extractor idle mid-file, recover at pos=%lld dur=%lld idleMs=%lld",
                                   (long long)pos, (long long)dur, (long long)(idleUs / 1000)));
                    stallRecoverCount++;
                    applySeek(pos);
                    continue;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                continue;
            }

            if (idleUs < 800000) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            Log::Write(Log::Level::Info, Fmt("EOS near end, loop to 0. pos=%lld dur=%lld",
                                             (long long)pos, (long long)dur));
            applySeek(0);
            if (scrubPreview) scrubPreviewSinceUs = NowUs();
            continue;
        }
        eosSinceUs = 0;

        AMediaCodec* target = nullptr;
        int previewEye = -1;
        if (index == mHevcTrack[0]) {
            target = codecs[hevcToEye[0]];
            previewEye = hevcToEye[0];
        } else if (mHevcCount > 1 && index == mHevcTrack[1]) {
            target = codecs[hevcToEye[1]];
            previewEye = hevcToEye[1];
        } else if (index == mAudioTrack) {
            // Skip audio while showing the first picture / scrubbing / slow-mo.
            if (scrubPreview || previewPending || mRate.load() < 0.99f) {
                AMediaExtractor_advance(ex);
                continue;
            }
            target = audioCodec;
        }
        if (!target) {
            AMediaExtractor_advance(ex);
            continue;
        }

        // One keyframe per eye is enough to show the seek picture. Reading further
        // ate the cushion and started a second 10s prefetch before playback.
        if (previewPending && previewEye >= 0 && previewFed[previewEye] >= previewBudget) {
            const int budgetCap = (mHevcCount <= 1) ? 24 : 3;
            if (++previewWait > 10 && previewBudget < budgetCap) {
                previewBudget++;
                previewWait = 0;
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
        }

        if (!fedSample && NowUs() - waitSamplesSinceUs > 2000000) {
            Log::Write(Log::Level::Error,
                       Fmt("waiting for first sample (extractor idle). tracks=%d hold=%d",
                           mHevcCount, bufferHold ? 1 : 0));
            waitSamplesSinceUs = NowUs();
        }

        ssize_t inIdx = AMediaCodec_dequeueInputBuffer(target, 0);
        if (inIdx >= 0) {
            size_t cap = 0;
            uint8_t* buf = AMediaCodec_getInputBuffer(target, inIdx, &cap);
            ssize_t sz = AMediaExtractor_readSampleData(ex, buf, cap);
            if (sz < 0) {
                // Should not happen if index >= 0, but if it does, don't crash
                sz = 0;
            }
            AMediaCodec_queueInputBuffer(target, inIdx, 0, sz, pts, 0);
            AMediaExtractor_advance(ex);
            fedSample = true;
            if (previewPending && previewEye >= 0 && previewEye < 2) {
                previewFed[previewEye]++;
                previewWait = 0;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    dropPending(0);
    dropPending(1);
    for (int eye = 0; eye < 2; eye++) {
        if (!codecs[eye]) continue;
        AMediaCodec_stop(codecs[eye]);
        AMediaCodec_delete(codecs[eye]);
    }
    if (audioCodec) {
        AMediaCodec_stop(audioCodec);
        AMediaCodec_delete(audioCodec);
    }
    if (audioStream) {
        mActiveAudioStream.store(nullptr);
        audioStream->stop();
        audioStream->close();
    }
    AMediaExtractor_delete(ex);
    if (leftWin) ANativeWindow_release(leftWin);
    if (rightWin) ANativeWindow_release(rightWin);
}
