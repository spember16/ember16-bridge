// EMBERLINE Bridge: polyphase windowed-sinc resampler
//
// A drop-in replacement for juce::WindowedSincInterpolator / juce::LagrangeInterpolator as Receiver.h uses them:
//   int  process (double speedRatio, const float* in, float* out, int numOut)   -> number of input samples used
//   void reset()
// The read-position bookkeeping is copied from juce::GenericInterpolator, so the number of input samples consumed
// for any sequence of ratios is exactly the same as JUCE's (subSamplePos starts at 1.0; per output sample:
// "while (pos >= 1) push one input; out = f(pos); pos += ratio").
//
// Filter: Kaiser-windowed sinc (default 48 taps x 512 phases, see the alias at the bottom), kTaps taps, kPhases sub-sample phases (+1 so the next phase never wraps), linear
// interpolation between adjacent phases. Every phase is normalised to unity DC gain. The cutoff sits a bit below
// the input Nyquist; when downsampling (ratio clearly > 1) it is scaled by 1 / ratio. The table for a cutoff class
// is built once and shared by all instances (40 channels share one table).
//
// Ratio classes: everything up to kUnityMax (1.02) uses the unity table, which is built at static-init / first
// construction, never on the audio thread. Receiver's ratio is inRate / outRate * (1 +- 0.5 %), i.e. <= ~1.005 for a
// 44.1 kHz stream into a 44.1 / 48 / 96 kHz device, so in the Bridge only the unity table is ever used. A larger
// ratio (real downsampling) picks a table whose cutoff is quantised in 1/64 steps with hysteresis; that table is
// built lazily, once, under a mutex (the first block at that ratio pays for it, or call prepare() beforehand).
//
// Latency: kTaps / 2 input samples (24 at 48 taps = 0.54 ms at 44.1 kHz; JUCE's WindowedSinc reports 100). Output sample k is the input signal at
// (index of the newest pushed input sample) - kTaps / 2 + pos.
//
// Plain C++17, no intrinsics: builds for 32-bit x86 / ARM. The inner loop is written as 8 independent lanes so the
// compiler vectorises it (SSE / NEON) without -ffast-math.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace bridge
{

template <int Taps = 48, int Phases = 512, int RolloffPermille = 950, int BetaTenths = 100>
class PolyphaseResamplerT
{
    static_assert (Taps % 8 == 0, "Taps must be a multiple of 8 (the inner loop runs 8 lanes)");
    static_assert (Phases >= 16, "too few phases");

public:
    static constexpr int kTaps = Taps;
    static constexpr int kPhases = Phases;
    static constexpr double kUnityMax = 1.02;   // ratios up to this use the full-band (unity) table
    static constexpr double kRolloff = RolloffPermille / 1000.0;   // cutoff (-6 dB) as a fraction of the lower Nyquist
    static constexpr double kBeta = BetaTenths / 10.0;           // Kaiser beta (10 = ~100 dB stopband)

    /** Algorithmic latency in input samples (JUCE's getBaseLatency() equivalent). */
    static constexpr float getBaseLatency() noexcept { return (float) (Taps / 2); }

    PolyphaseResamplerT() : table (getTable (unityKey)), tableKey (unityKey) { reset(); }
    PolyphaseResamplerT (PolyphaseResamplerT&&) noexcept = default;
    PolyphaseResamplerT& operator= (PolyphaseResamplerT&&) noexcept = default;
    PolyphaseResamplerT (const PolyphaseResamplerT&) = default;
    PolyphaseResamplerT& operator= (const PolyphaseResamplerT&) = default;

    /** Clears the history (call on a break in the input). Keeps the filter table. */
    void reset() noexcept
    {
        std::fill (std::begin (hist), std::end (hist), 0.0f);
        writePos = 0;
        subSamplePos = 1.0;
    }

    /** Builds (if needed) and selects the table for this ratio now, e.g. from a non-audio thread. Optional. */
    void prepare (double speedRatio) { selectTable (speedRatio); }

    /** Resamples: speedRatio = input samples per output sample. Returns the number of input samples used.
        inputSamples must hold at least ceil (speedRatio * numOut) + 1 samples (same contract as JUCE). */
    int process (double speedRatio, const float* inputSamples, float* outputSamples, int numOutputSamplesToProduce) noexcept
    {
        selectTable (speedRatio);
        const float* const tab = table->coeffs.data();

        int numUsed = 0;
        double pos = subSamplePos;
        for (int i = 0; i < numOutputSamplesToProduce; ++i)
        {
            while (pos >= 1.0)
            {
                push (inputSamples[numUsed++]);
                pos -= 1.0;
            }
            outputSamples[i] = valueAt (tab, (float) pos);
            pos += speedRatio;
        }
        subSamplePos = pos;
        return numUsed;
    }

private:
    // ---- shared tables ----------------------------------------------------------------------------------------
    struct Table
    {
        // (Phases + 1) rows of Taps coefficients, then Phases rows of (next row - this row) for the lerp,
        // interleaved per phase as [c(p) | d(p)] so one phase is 2 * Taps contiguous floats
        std::vector<float> coeffs;
    };

    static constexpr double kPi = 3.14159265358979323846;
    static constexpr int unityKey = 64;   // cutoff scale in 1/64 steps; 64 = full band

    static double besselI0 (double x)
    {
        double sum = 1.0, term = 1.0;
        const double q = x * x * 0.25;
        for (int k = 1; k < 200; ++k)
        {
            term *= q / ((double) k * (double) k);
            sum += term;
            if (term < sum * 1e-17) break;
        }
        return sum;
    }

    static std::shared_ptr<const Table> buildTable (int key)
    {
        const double fc = 0.5 * kRolloff * (double) key / 64.0;     // cutoff in cycles per input sample
        const double half = Taps / 2.0;
        const double i0b = besselI0 (kBeta);
        std::vector<double> rows ((size_t) (Phases + 1) * Taps);

        for (int p = 0; p <= Phases; ++p)
        {
            const double frac = (double) p / Phases;
            double sum = 0.0;
            for (int k = 0; k < Taps; ++k)
            {
                // tap k (0 = oldest) sits at distance d from the output instant (newest - Taps/2 + frac)
                const double d = (double) k - (half - 1.0) - frac;          // in [-half, half]
                const double x = 2.0 * fc * d;
                const double sinc = std::abs (x) < 1e-12 ? 1.0 : std::sin (kPi * x) / (kPi * x);
                const double r = d / half;
                const double w = std::abs (r) >= 1.0 ? 0.0 : besselI0 (kBeta * std::sqrt (1.0 - r * r)) / i0b;
                const double h = 2.0 * fc * sinc * w;
                rows[(size_t) p * Taps + (size_t) k] = h;
                sum += h;
            }
            for (int k = 0; k < Taps; ++k) rows[(size_t) p * Taps + (size_t) k] /= sum;   // unity DC gain per phase
        }

        auto t = std::make_shared<Table>();
        t->coeffs.resize ((size_t) Phases * 2 * Taps);
        for (int p = 0; p < Phases; ++p)
            for (int k = 0; k < Taps; ++k)
            {
                const double c0 = rows[(size_t) p * Taps + (size_t) k], c1 = rows[(size_t) (p + 1) * Taps + (size_t) k];
                t->coeffs[(size_t) p * 2 * Taps + (size_t) k] = (float) c0;
                t->coeffs[(size_t) p * 2 * Taps + Taps + (size_t) k] = (float) (c1 - c0);
            }
        return t;
    }

    static std::shared_ptr<const Table> getTable (int key)
    {
        static std::mutex m;
        static std::map<int, std::shared_ptr<const Table>> cache;
        std::lock_guard<std::mutex> lock (m);
        auto& t = cache[key];
        if (t == nullptr) t = buildTable (key);
        return t;
    }

    static int keyFor (double ratio) noexcept
    {
        if (ratio <= kUnityMax) return unityKey;
        return std::max (1, (int) std::floor (64.0 / ratio));            // round down: cutoff never above 1/ratio
    }

    void selectTable (double ratio)
    {
        if (tableKey == unityKey)
        {
            if (ratio <= kUnityMax) return;                               // the common case: no work
        }
        else
        {
            // hysteresis: keep the current downsampling table while its cutoff neither aliases noticeably
            // (scale <= 1.02 / ratio; the rolloff leaves a 9 % margin) nor wastes band (scale >= 0.95 / ratio),
            // so a slowly corrected ratio sitting on a class boundary never flips between tables
            const double scale = (double) tableKey / 64.0;
            if (ratio > kUnityMax * 0.99 && scale * ratio <= 1.02 && scale * ratio >= 0.95) return;
        }
        const int want = keyFor (ratio);
        if (want == tableKey) return;
        table = getTable (want);
        tableKey = want;
    }

    // ---- per-channel state --------------------------------------------------------------------------------------
    inline void push (float x) noexcept
    {
        hist[writePos] = x;
        hist[writePos + Taps] = x;
        if (++writePos == Taps) writePos = 0;
    }

    inline float valueAt (const float* tab, float pos) const noexcept
    {
        const float fp = pos * (float) Phases;
        int p = (int) fp;
        if (p >= Phases) p = Phases - 1;                                   // pos is < 1, guard float rounding
        const float f = fp - (float) p;
        const float* c = tab + (size_t) p * 2 * Taps;
        const float* d = c + Taps;
        const float* s = hist + writePos;                                  // oldest .. newest, contiguous

        float acc[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        for (int k = 0; k < Taps; k += 8)
            for (int j = 0; j < 8; ++j)
                acc[j] += (c[k + j] + f * d[k + j]) * s[k + j];
        return ((acc[0] + acc[4]) + (acc[1] + acc[5])) + ((acc[2] + acc[6]) + (acc[3] + acc[7]));
    }

    std::shared_ptr<const Table> table;
    int tableKey = unityKey;
    float hist[2 * Taps];
    int writePos = 0;
    double subSamplePos = 1.0;
};

/** The Bridge's resampler: 48 taps, 512 phases, cutoff 0.95 x Nyquist, Kaiser beta 10 (192 KB shared table per
    cutoff class). Measured (tests/resampler_test.sh, Apple M-series): THD+N <= -102 dB for 1-20 kHz tones at
    44.1->48 / 48->44.1 / 44.1->44.1 with +-1000 ppm drift, ~2.6x the CPU of juce::LagrangeInterpolator, ~22x less than
    juce::WindowedSincInterpolator. Alternatives: 32, 512, 910, 100 = ~1.7x Lagrange, -103 dB up to 18 kHz but only
    -65 dB at 20 kHz (image leak); 64, 512, 970, 110 = ~3.7x Lagrange, <= -110 dB everywhere. */
#ifndef BRIDGE_RESAMPLER_CONFIG
 #define BRIDGE_RESAMPLER_CONFIG 48, 512, 950, 100
#endif
using PolyphaseResampler = PolyphaseResamplerT<BRIDGE_RESAMPLER_CONFIG>;

} // namespace bridge
