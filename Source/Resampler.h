#pragma once
// EMBERLINE Bridge: the resampler between the SP-16's clock and the computer's. Every channel of a stream is at the same position, so the
// filter is worked out once per output frame and used for all of them (one interpolator per channel took a third of a fast Mac's core with
// all tracks on; older computers could not keep up and crackled). Windowed sinc, 96 points, Kaiser window, 1024 steps with interpolation.
#include <JuceHeader.h>
#include <cmath>
#include <cstring>
#include <vector>
#if defined (__aarch64__) || defined (_M_ARM64)
 #include <arm_neon.h>
 #define BRIDGE_NEON 1
#elif defined (__x86_64__) || defined (_M_X64) || defined (__SSE2__)
 #include <emmintrin.h>
 #define BRIDGE_SSE 1
#endif

namespace bridge
{
class Resampler
{
public:
    static constexpr int kTaps = 96, kSteps = 1024;
    static constexpr int kLatency = kTaps / 2;                // input frames

    void prepare (int channels, int maxIn)
    {
        table();                                              // built here, never on the audio thread
        line.assign ((size_t) channels, std::vector<float> ((size_t) (kTaps + maxIn), 0.0f));
        pos = 0.0;
    }
    void reset() { pos = 0.0; for (auto& l : line) std::fill (l.begin(), l.begin() + kTaps, 0.0f); }

    // where channel c's next input goes (write `available` frames there, then process)
    float* input (int c) { return line[(size_t) c].data() + kTaps; }

    // n output frames; ratio = input frames per output frame; channels with out[c] == nullptr only keep their history.
    // needs ceil (ratio * n) + 1 input frames. Returns the input frames used
    int process (double ratio, float* const* out, int n)
    {
        const float* const tab = table();
        const int ch = (int) line.size();
        alignas (16) float h[kTaps];
        double p = pos;
        for (int i = 0; i < n; ++i, p += ratio)
        {
            const int at = (int) p;
            const double f = (p - at) * kSteps;
            const int step = (int) f;
            mix (h, tab + step * kTaps, tab + (step + 1) * kTaps, (float) (f - step));
            for (int c = 0; c < ch; ++c) if (out[c] != nullptr) out[c][i] = dot (line[(size_t) c].data() + at, h);
        }
        const int used = (int) p;
        pos = p - used;
        for (auto& l : line) std::memmove (l.data(), l.data() + used, sizeof (float) * (size_t) kTaps);
        return used;
    }

private:
    std::vector<std::vector<float>> line;                     // kTaps of history, then the new input
    double pos = 0.0;

    static const float* table()
    {
        static const std::vector<float> t = []
        {
            auto bessel = [] (double x) { double s = 1.0, k = 1.0; for (int i = 1; i < 60; ++i) { k *= (x / (2.0 * i)) * (x / (2.0 * i)); s += k; } return s; };
            const double beta = 10.0, half = kTaps / 2, pi = 3.14159265358979323846;
            std::vector<float> v ((size_t) ((kSteps + 1) * kTaps));
            for (int s = 0; s <= kSteps; ++s)
            {
                double w[kTaps], sum = 0.0;
                for (int k = 0; k < kTaps; ++k)
                {
                    const double x = k - (half - 1) - (double) s / kSteps, r = x / half;
                    w[k] = (std::abs (x) < 1e-12 ? 1.0 : std::sin (pi * x) / (pi * x)) * (std::abs (r) >= 1.0 ? 0.0 : bessel (beta * std::sqrt (1.0 - r * r)) / bessel (beta));
                    sum += w[k];
                }
                for (int k = 0; k < kTaps; ++k) v[(size_t) (s * kTaps + k)] = (float) (w[k] / sum);
            }
            return v;
        }();
        return t.data();
    }
   #if BRIDGE_NEON
    static void mix (float* h, const float* a, const float* b, float f)
    { for (int k = 0; k < kTaps; k += 4) { const auto x = vld1q_f32 (a + k); vst1q_f32 (h + k, vfmaq_n_f32 (x, vsubq_f32 (vld1q_f32 (b + k), x), f)); } }
    static float dot (const float* x, const float* h)
    {
        auto s0 = vdupq_n_f32 (0), s1 = s0, s2 = s0, s3 = s0;
        for (int k = 0; k < kTaps; k += 16)
        {
            s0 = vfmaq_f32 (s0, vld1q_f32 (x + k), vld1q_f32 (h + k));          s1 = vfmaq_f32 (s1, vld1q_f32 (x + k + 4), vld1q_f32 (h + k + 4));
            s2 = vfmaq_f32 (s2, vld1q_f32 (x + k + 8), vld1q_f32 (h + k + 8));  s3 = vfmaq_f32 (s3, vld1q_f32 (x + k + 12), vld1q_f32 (h + k + 12));
        }
        return vaddvq_f32 (vaddq_f32 (vaddq_f32 (s0, s1), vaddq_f32 (s2, s3)));
    }
   #elif BRIDGE_SSE
    static void mix (float* h, const float* a, const float* b, float f)
    { const auto g = _mm_set1_ps (f); for (int k = 0; k < kTaps; k += 4) { const auto x = _mm_loadu_ps (a + k); _mm_store_ps (h + k, _mm_add_ps (x, _mm_mul_ps (_mm_sub_ps (_mm_loadu_ps (b + k), x), g))); } }
    static float dot (const float* x, const float* h)
    {
        auto s0 = _mm_setzero_ps(), s1 = s0, s2 = s0, s3 = s0;
        for (int k = 0; k < kTaps; k += 16)
        {
            s0 = _mm_add_ps (s0, _mm_mul_ps (_mm_loadu_ps (x + k), _mm_load_ps (h + k)));          s1 = _mm_add_ps (s1, _mm_mul_ps (_mm_loadu_ps (x + k + 4), _mm_load_ps (h + k + 4)));
            s2 = _mm_add_ps (s2, _mm_mul_ps (_mm_loadu_ps (x + k + 8), _mm_load_ps (h + k + 8)));  s3 = _mm_add_ps (s3, _mm_mul_ps (_mm_loadu_ps (x + k + 12), _mm_load_ps (h + k + 12)));
        }
        alignas (16) float r[4]; _mm_store_ps (r, _mm_add_ps (_mm_add_ps (s0, s1), _mm_add_ps (s2, s3)));
        return r[0] + r[1] + r[2] + r[3];
    }
   #else
    static void mix (float* h, const float* a, const float* b, float f) { for (int k = 0; k < kTaps; ++k) h[k] = a[k] + f * (b[k] - a[k]); }
    static float dot (const float* x, const float* h) { float s = 0; for (int k = 0; k < kTaps; ++k) s += x[k] * h[k]; return s; }
   #endif
};
}
