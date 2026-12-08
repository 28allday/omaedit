#pragma once

#include <QList>
#include <QVariantMap>

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

// EBU R128 / ITU-R BS.1770-4 loudness meter, in-process, sample-rate
// agnostic. Feed it interleaved audio as it plays (push) or as one offline
// pass; read momentary / short-term / integrated LUFS, loudness range (LU)
// and true peak (dBTP) any time. No dependency beyond the standard library.
//
// Maths (the parts an operator can check against a reference meter):
// - K-weighting = the spec's two biquads (high shelf +4 dB @ 1681 Hz, then
//   a 38 Hz high-pass), coefficients derived for the given rate the way
//   libebur128 does it, so 44.1/48/96 kHz all measure alike.
// - Momentary = 400 ms window, short-term = 3 s, both stepped every 100 ms.
// - Integrated = mean power of the 400 ms blocks above −70 LUFS absolute
//   and then above (that mean − 10 LU) relative.
// - LRA = 95th − 10th percentile of the short-term values above −70 LUFS
//   absolute and (mean − 20 LU) relative (EBU Tech 3342).
// - True peak = the spec's 4× oversampling polyphase FIR on the unweighted
//   signal; sample peak kept beside it.
// EBU Tech 3341's reference holds: a 997 Hz sine at −23 dBFS on both
// channels reads −23.0 LUFS (the K-weighting's gain at 1 kHz and the
// spec's −0.691 offset cancel).
class LoudnessMeter {
public:
    LoudnessMeter();

    // Start over for a given signal. channels 1..8; the surround weights
    // (1.41 for Ls/Rs in a 5.x layout) follow the BS.1770 channel order.
    void reset(int sampleRate = 48000, int channels = 2);
    int sampleRate() const { return m_rate; }
    int channels() const { return m_channels; }

    // Interleaved samples, `frames` sample frames per channel.
    void push(const float *interleaved, int frames);
    void push(const int16_t *interleaved, int frames);

    // Readings. -HUGE_VAL-ish silence is reported as −100 (the meters'
    // convention in this app), never as −inf.
    double momentary() const;   // LUFS, last 400 ms
    double shortTerm() const;   // LUFS, last 3 s
    double integrated() const;  // LUFS, gated, whole programme so far
    double range() const;       // LU
    double truePeak() const;    // dBTP, max so far
    double samplePeak() const;  // dBFS, max so far
    double momentaryMax() const { return m_momentaryMax; }
    double shortTermMax() const { return m_shortTermMax; }
    // Seconds of audio measured so far, and completed 100 ms hops.
    double seconds() const;
    qint64 hopCount() const { return m_hopCount; }
    // Momentary values, one per 100 ms hop, oldest first (capped — the
    // last `historyLimit` hops are kept).
    QList<float> history() const;
    void setHistoryLimit(int hops) { m_historyLimit = hops; }

    // Everything above as one map — what the UI binds to.
    QVariantMap snapshot() const;

    // dB of gain that would bring `integrated` onto `targetLufs`.
    double gainToTarget(double targetLufs) const;

    static double silence() { return -100.0; }

private:
    struct Biquad {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double z1 = 0, z2 = 0;
        inline double run(double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    void designFilters();
    void endHop();
    static double toLufs(double power);

    static constexpr int kShortTermHops = 30; // 3 s at 100 ms hops
    static constexpr int kTpTaps = 12;

    int m_rate = 48000;
    int m_channels = 2;
    std::vector<double> m_weights;          // per channel (1 or 1.41)
    std::vector<Biquad> m_shelf, m_highpass; // per channel
    // Running 100 ms hop accumulation of z_i (mean square of weighted signal).
    int m_hopFrames = 4800;
    int m_hopFill = 0;
    std::vector<double> m_hopSum;           // per channel
    // Fixed ring of the last 30 hop powers (3 s window).
    std::array<double, kShortTermHops> m_hopRing{};
    qint64 m_hopCount = 0;
    // Blocks passing the -70 LUFS absolute gate: momentary power for
    // integrated LUFS, short-term LUFS for loudness range.
    std::vector<double> m_momentaryBlocks;
    std::vector<double> m_shortTermLufs;
    double m_momentaryAbsSum = 0.0;
    double m_shortTermAbsSum = 0.0;
    double m_lastMomentary = -100.0;
    double m_lastShortTerm = -100.0;
    mutable double m_cachedIntegrated = -100.0;
    mutable double m_cachedRange = 0.0;
    mutable bool m_integratedDirty = false;
    mutable bool m_rangeDirty = false;
    std::deque<float> m_history;
    int m_historyLimit = 3000;
    double m_momentaryMax = -100.0;
    double m_shortTermMax = -100.0;
    // Peaks.
    double m_samplePeak = 0.0;
    double m_truePeak = 0.0;
    std::vector<std::array<float, 2 * kTpTaps>> m_tpHistory; // double-buffered per-channel 12-tap ring
    int m_tpPos = 0;
    std::vector<float> m_intScratch;
};
