#include "player.h"
#include "pch.h"
#include "common.h"
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <chrono>
#include <cstring>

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
      mSync(nullptr),
      mAudioTrack(-1),
      mHevcCount(0) {
    mHevcTrack[0] = -1;
    mHevcTrack[1] = -1;
}

CPlayer::~CPlayer() {
    stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (mProbeExtractor) {
        AMediaExtractor_delete(mProbeExtractor);
        mProbeExtractor = nullptr;
    }
    if (mOwnFd && mFd >= 0) close(mFd);
}

bool CPlayer::setDataSource(const char* source, int32_t& videoWidth, int32_t& videoHeight) {
    struct stat st {};
    if (!source || stat(source, &st) < 0) return false;
    if (mFd >= 0 && mOwnFd) close(mFd);
    mFd = open(source, O_RDONLY);
    mOwnFd = true;
    if (mFd < 0) return false;
    return openExtractor(mFd, 0, st.st_size, videoWidth, videoHeight);
}

bool CPlayer::setDataSourceFd(int fd, int64_t offset, int64_t length, int32_t& videoWidth, int32_t& videoHeight) {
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

bool CPlayer::openExtractor(int fd, int64_t offset, int64_t length, int32_t& videoWidth, int32_t& videoHeight) {
    mOffset = offset;
    mLength = length;
    if (!mProbeExtractor) mProbeExtractor = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(mProbeExtractor, fd, offset, length) != AMEDIA_OK) return false;

    mHevcCount = 0;
    mAudioTrack = -1;
    videoWidth = videoHeight = 0;
    size_t n = AMediaExtractor_getTrackCount(mProbeExtractor);
    Log::Write(Log::Level::Info, Fmt("extractor tracks=%zu", n));
    for (size_t i = 0; i < n; i++) {
        AMediaFormat* format = AMediaExtractor_getTrackFormat(mProbeExtractor, i);
        const char* mime = nullptr;
        AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &mime);
        Log::Write(Log::Level::Info, Fmt("track %zu mime=%s", i, mime ? mime : "null"));
        if (mime && (strstr(mime, "video/hevc") || strstr(mime, "video/h265")) && mHevcCount < 2) {
            mHevcTrack[mHevcCount] = (int32_t)i;
            if (mHevcCount == 0) {
                AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &videoWidth);
                AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &videoHeight);
            }
            mHevcCount++;
        } else if (mime && strstr(mime, "audio/") && mAudioTrack < 0) {
            mAudioTrack = (int32_t)i;
        }
        AMediaFormat_delete(format);
    }
    Log::Write(Log::Level::Info, Fmt("hevcCount=%d tracks=%d,%d audio=%d", mHevcCount, mHevcTrack[0], mHevcTrack[1], mAudioTrack));
    return mHevcCount > 0;
}

bool CPlayer::start(ANativeWindow* leftWin, ANativeWindow* rightWin, VideoSurfaceSync* sync) {
    if (mStarted.exchange(true)) return true;
    if (!leftWin && !rightWin) return false;
    mSync = sync;
    mStop = false;
    mClockOn = false;
    if (mProbeExtractor) {
        AMediaExtractor_delete(mProbeExtractor);
        mProbeExtractor = nullptr;
    }
    std::thread([this, leftWin, rightWin]() { runStereo(leftWin, rightWin); }).detach();
    return true;
}

bool CPlayer::stop() {
    mStop = true;
    return true;
}

void CPlayer::runStereo(ANativeWindow* leftWin, ANativeWindow* rightWin) {
    if (leftWin) ANativeWindow_acquire(leftWin);
    if (rightWin) ANativeWindow_acquire(rightWin);

    ANativeWindow* win[2] = {leftWin, rightWin};
    // 0:v:0 = Right, 0:v:1 = Left
    int hevcToEye[2] = {1, 0};
    if (mHevcCount == 1) hevcToEye[0] = 0;

    AMediaExtractor* ex = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(ex, mFd, mOffset, mLength) != AMEDIA_OK) {
        Log::Write(Log::Level::Error, "stereo extractor failed");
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
        audioCodec = AMediaCodec_createDecoderByType(amime ? amime : "audio/mp4a-latm");
        AMediaCodec_configure(audioCodec, af, nullptr, nullptr, 0);
        AMediaCodec_start(audioCodec);
        AMediaFormat_delete(af);
        oboe::AudioStreamBuilder b;
        b.setDirection(oboe::Direction::Output);
        b.setPerformanceMode(oboe::PerformanceMode::LowLatency);
        b.setSharingMode(oboe::SharingMode::Shared);
        b.setFormat(oboe::AudioFormat::I16);
        b.setChannelCount(oboe::ChannelCount(audioCh));
        b.setSampleRate(audioRate);
        if (b.openStream(audioStream) == oboe::Result::OK) {
            audioStream->start();
        }
    }

    AMediaCodec* codecs[2] = {nullptr, nullptr};
    for (int i = 0; i < mHevcCount; i++) {
        const int eye = hevcToEye[i];
        ANativeWindow* w = win[eye] ? win[eye] : win[0];
        if (!w) continue;
        AMediaFormat* vf = AMediaExtractor_getTrackFormat(ex, mHevcTrack[i]);
        AMediaCodec* codec = AMediaCodec_createDecoderByType("video/hevc");
        media_status_t st = AMediaCodec_configure(codec, vf, w, nullptr, 0);
        AMediaFormat_delete(vf);
        if (st != AMEDIA_OK) {
            Log::Write(Log::Level::Error, Fmt("eye %d codec configure %d (hevc track %d)", eye, st, mHevcTrack[i]));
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
        AMediaCodec* codec = AMediaCodec_createDecoderByType("video/hevc");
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

    auto pullEye = [&](int eye, bool keepPending) {
        if (eye < 0 || eye > 1 || !codecs[eye]) return;
        for (int n = 0; n < 8; n++) {
            AMediaCodecBufferInfo info{};
            ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(codecs[eye], &info, 0);
            if (outIdx < 0) break;
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
                AMediaCodec_releaseOutputBuffer(codecs[eye], outIdx, false);
                continue;
            }
            if (keepPending && pendingIdx[eye] >= 0) {
                AMediaCodec_releaseOutputBuffer(codecs[eye], outIdx, false);
                continue;
            }
            if (pendingIdx[eye] >= 0) {
                AMediaCodec_releaseOutputBuffer(codecs[eye], pendingIdx[eye], false);
            }
            pendingIdx[eye] = outIdx;
            pendingPts[eye] = info.presentationTimeUs;
        }
    };

    auto havePairedFrame = [&]() {
        if (!codecs[0] || !codecs[1] || pendingIdx[0] < 0 || pendingIdx[1] < 0) return false;
        int64_t d = pendingPts[0] - pendingPts[1];
        return d <= kPairSlackUs && d >= -kPairSlackUs;
    };

    auto presentPaired = [&]() {
        const bool dual = codecs[0] && codecs[1];
        if (dual && havePairedFrame()) {
            pullEye(0, true);
            pullEye(1, true);
        } else {
            pullEye(0, false);
            pullEye(1, false);
            if (dual) {
                for (int i = 0; i < 12; i++) {
                    if (pendingIdx[0] < 0 || pendingIdx[1] < 0) break;
                    int64_t d = pendingPts[0] - pendingPts[1];
                    if (d <= kPairSlackUs && d >= -kPairSlackUs) break;
                    if (d > 0) {
                        dropPending(1);
                        pullEye(1, false);
                    } else {
                        dropPending(0);
                        pullEye(0, false);
                    }
                }
            }
        }

        if (dual) {
            if (!havePairedFrame()) return;
            // Pico draws left then right; do not push N+1 until both eyes sampled N.
            if (mSync && mSync->inStereoRender.load() && mClockOn.load()) return;

            const int64_t pairPts = (pendingPts[0] < pendingPts[1]) ? pendingPts[1] : pendingPts[0];
            if (!mClockOn.load()) {
                mClockT0Us = NowUs() - pairPts;
                mClockOn = true;
            }
            const int64_t late = (NowUs() - mClockT0Us.load()) - pairPts;
            if (late < -8000) return;
            AMediaCodec_releaseOutputBuffer(codecs[0], pendingIdx[0], true);
            AMediaCodec_releaseOutputBuffer(codecs[1], pendingIdx[1], true);
            pendingIdx[0] = pendingIdx[1] = -1;
            return;
        }

        const int eye = codecs[0] ? 0 : 1;
        if (pendingIdx[eye] < 0) return;
        if (mSync && mSync->inStereoRender.load() && mClockOn.load()) return;
        if (!mClockOn.load()) {
            mClockT0Us = NowUs() - pendingPts[eye];
            mClockOn = true;
        }
        const int64_t late = (NowUs() - mClockT0Us.load()) - pendingPts[eye];
        if (late < -8000) return;
        AMediaCodec_releaseOutputBuffer(codecs[eye], pendingIdx[eye], true);
        pendingIdx[eye] = -1;
    };

    while (!mStop) {
        presentPaired();

        if (audioCodec && audioStream) {
            AMediaCodecBufferInfo ainfo{};
            ssize_t aout = AMediaCodec_dequeueOutputBuffer(audioCodec, &ainfo, 0);
            if (aout >= 0) {
                uint8_t* data = AMediaCodec_getOutputBuffer(audioCodec, aout, nullptr);
                uint32_t samples = audioCh > 0 ? (uint32_t)(ainfo.size / (audioCh * 2)) : 0;
                if (data && samples) {
                    audioStream->write(data, (int32_t)samples, 0);
                }
                AMediaCodec_releaseOutputBuffer(audioCodec, aout, false);
            }
        }

        int32_t index = AMediaExtractor_getSampleTrackIndex(ex);
        int64_t pts = AMediaExtractor_getSampleTime(ex);
        if (index < 0) {
            dropPending(0);
            dropPending(1);
            if (codecs[0]) AMediaCodec_flush(codecs[0]);
            if (codecs[1]) AMediaCodec_flush(codecs[1]);
            if (audioCodec) AMediaCodec_flush(audioCodec);
            if (mSync) {
                mSync->drain = false;
                mSync->inStereoRender = false;
            }
            AMediaExtractor_seekTo(ex, 0, AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC);
            mClockOn = false;
            continue;
        }

        AMediaCodec* target = nullptr;
        if (index == mHevcTrack[0]) {
            target = codecs[hevcToEye[0]];
        } else if (mHevcCount > 1 && index == mHevcTrack[1]) {
            target = codecs[hevcToEye[1]];
        } else if (index == mAudioTrack) {
            target = audioCodec;
        }
        if (!target) {
            AMediaExtractor_advance(ex);
            continue;
        }

        ssize_t inIdx = AMediaCodec_dequeueInputBuffer(target, 0);
        if (inIdx >= 0) {
            size_t cap = 0;
            uint8_t* buf = AMediaCodec_getInputBuffer(target, inIdx, &cap);
            ssize_t sz = AMediaExtractor_readSampleData(ex, buf, cap);
            if (sz < 0) sz = 0;
            AMediaCodec_queueInputBuffer(target, inIdx, 0, sz, pts, 0);
            AMediaExtractor_advance(ex);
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
        audioStream->stop();
        audioStream->close();
    }
    AMediaExtractor_delete(ex);
    if (leftWin) ANativeWindow_release(leftWin);
    if (rightWin) ANativeWindow_release(rightWin);
}
