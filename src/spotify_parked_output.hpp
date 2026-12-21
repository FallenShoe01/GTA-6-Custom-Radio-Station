#pragma once

#include "game_audio.hpp"
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <new>

namespace fm {

// Worker-owned output for the time the game has no active Custom decoder.
// The feed owns the parked cursor and all handoffs. Never flush or seek it here.
class SpotifyParkedOutput {
    static constexpr unsigned frames = 480;   // 10 ms of stereo at 48 kHz
    static constexpr unsigned cold_attack = 7680; // 160 ms at 48 kHz
    static constexpr unsigned exit_attack = 1920; // 40 ms over the first four blocks
    struct Block {
        WAVEHDR hdr{};
        int16_t pcm[frames * 2]{};
        bool prepared = false, pending = false;
        bool busy() {
            // WinMM updates dwFlags after waveOutWrite returns.
            const volatile WAVEHDR& status = hdr;
            if (pending && (status.dwFlags & WHDR_DONE)) pending = false;
            return pending;
        }
    };
    using Queue = std::array<Block, 4>;
    std::unique_ptr<Queue> blocks_;
    HWAVEOUT device_ = nullptr;
    enum class State { closed, standby, playing };
    State state_ = State::closed;
    ULONGLONG last_write_ = 0;
    unsigned ramp_ = 0, attack_ = cold_attack, queue_drains_ = 0;
    bool queued_ = false, empty_ = true;
    float prior_ = 0.f;

    bool pending() {
        for (auto& b : *blocks_) if (b.busy()) return true;
        return false;
    }
    static float smooth(float x) { return x * x * (3.f - 2.f * x); }
    void apply(int16_t* pcm, size_t count, float target) {
        // Music volume, per-car offset and boost were applied by the producer.
        if (!ramp_) prior_ = target;
        for (size_t i = 0; i < count; ++i) {
            const float t = smooth(float(i + 1) / float(count));
            float gain = prior_ + (target - prior_) * t;
            if (ramp_ < attack_) gain *= smooth(float(ramp_++) / float(attack_ - 1));
            for (size_t c = 0; c < 2; ++c)
                pcm[2*i+c] = int16_t(std::lround(pcm[2*i+c] * gain));
        }
        prior_ = target;
    }
    bool fail() { close(); return false; }

public:
    SpotifyParkedOutput() = default;
    SpotifyParkedOutput(const SpotifyParkedOutput&) = delete;
    SpotifyParkedOutput& operator=(const SpotifyParkedOutput&) = delete;
    ~SpotifyParkedOutput() {
        close();
        // A broken driver can reject even reset + unprepare. Never free
        // memory it still owns. Normal and transient failures reclaim it.
        if (device_ && blocks_)
            for (auto& b : *blocks_) if (b.prepared) { (void)blocks_.release(); break; }
    }
    bool prepared() const { return state_ != State::closed; }
    bool active() const { return state_ == State::playing; }

    // Reserve the device and headers during native playback. Nothing is
    // read from the ring or sent to waveOut until open() and the first pump.
    bool prepare() {
        if (prepared()) return true;
        if (device_) close();
        if (device_) return false;
        blocks_.reset(new (std::nothrow) Queue{});
        if (!blocks_) return false;
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_PCM;
        fmt.nChannels = 2;
        fmt.nSamplesPerSec = 48000;
        fmt.wBitsPerSample = 16;
        fmt.nBlockAlign = 4;
        fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
        HWAVEOUT dev = nullptr;
        if (waveOutOpen(&dev, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !dev) {
            blocks_.reset();
            return false;
        }
        device_ = dev;
        for (auto& b : *blocks_) {
            b.hdr.lpData = reinterpret_cast<LPSTR>(b.pcm);
            b.hdr.dwBufferLength = sizeof(b.pcm);
            if (waveOutPrepareHeader(device_, &b.hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
                return fail();
            b.prepared = true;
        }
        state_ = State::standby;
        return true;
    }

    enum class Start { fresh, from_car };
    unsigned fade_ms() const { return attack_ / 48; }
    bool submitted() const { return queued_; }
    unsigned queue_drains() const { return queue_drains_; }

    bool open(Start start = Start::fresh) {
        if (active()) return true;
        // Only a device already on standby taking over a playing car gets
        // the short attack. Preparing at ignition never implies a handoff.
        const bool warm = prepared() && start == Start::from_car;
        if (!prepare()) return false;
        attack_ = warm ? exit_attack : cold_attack;
        queued_ = false;
        queue_drains_ = 0;
        ramp_ = 0;
        prior_ = 0.f;
        last_write_ = GetTickCount64();
        state_ = State::playing;
        return true;
    }

    // Called every 5-8 ms. Each call submits at most four blocks, with no
    // silence inserted on a short read. A dry ring or stuck device times out.
    bool pump(float envelope) {
        if (!active()) return false;
        const float target = std::isfinite(envelope) ? std::clamp(envelope, 0.f, 1.f) : 0.f;
        // Count only transitions to empty before a refill, never normal
        // shutdown/drain. A drained software queue is not proof of a dropout.
        if (queued_ && !empty_ && !pending()) {
            ++queue_drains_;
            empty_ = true;
        }
        for (auto& b : *blocks_) {
            if (b.busy()) continue;
            const size_t count = game_feed_read_parked(b.pcm, frames);
            if (!count) break;
            if (count > frames) return fail();
            apply(b.pcm, count, target);
            b.hdr.dwBufferLength = DWORD(count * 2 * sizeof(int16_t));
            b.hdr.dwFlags &= ~WHDR_DONE;
            if (waveOutWrite(device_, &b.hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
                return fail();
            b.pending = queued_ = true;
            empty_ = false;
            last_write_ = GetTickCount64();
            if (count < frames) break;
        }
        if (GetTickCount64() - last_write_ >= 500) return fail();
        return true;
    }

    void close(bool drain = false) {
        state_ = State::closed;
        if (!device_) return;
        if (drain) {
            const auto start = GetTickCount64();
            while (pending() && GetTickCount64() - start < 80) Sleep(1);
        }
        // Do not sleep on pause, shutdown or write failure. If a driver
        // refuses to return a header, keep its storage for the next close.
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            if (pending()) waveOutReset(device_);
            bool held = false;
            for (auto& b : *blocks_) {
                if (!b.prepared) continue;
                const MMRESULT rc = waveOutUnprepareHeader(device_, &b.hdr, sizeof(WAVEHDR));
                if (rc == MMSYSERR_NOERROR || rc == MMSYSERR_INVALHANDLE)
                    b.prepared = b.pending = false;
                else held = true;
            }
            if (held) continue;
            const MMRESULT rc = waveOutClose(device_);
            if (rc == MMSYSERR_NOERROR || rc == MMSYSERR_INVALHANDLE) {
                device_ = nullptr;
                blocks_.reset();
                return;
            }
        }
    }
};
} // namespace fm
