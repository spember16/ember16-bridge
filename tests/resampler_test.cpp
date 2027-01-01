// EMBERLINE Bridge: the resampler's sound. A pure tone goes in; what is left after taking the tone out again is the error. Compared with
// JUCE's WindowedSincInterpolator, which the Bridge used up to 0.2.2. usage: resampler_test (built by tests/resampler_test.sh)
#include <JuceHeader.h>
#include <cstdio>
#include "../Source/Resampler.h"
struct Res { double level, error; };
static Res measure (const std::vector<float>& y, double w)
{   // least squares fit of the tone (double precision), level and residue in dB
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0; const int a = 4096, b = (int) y.size();
    for (int i = a; i < b; ++i) { const double s = std::sin (w * i), c = std::cos (w * i); ss += s * s; cc += c * c; sc += s * c; ys += y[(size_t) i] * s; yc += y[(size_t) i] * c; }
    const double det = ss * cc - sc * sc, A = (ys * cc - yc * sc) / det, B = (yc * ss - ys * sc) / det; double e = 0;
    for (int i = a; i < b; ++i) { const double d = y[(size_t) i] - A * std::sin (w * i) - B * std::cos (w * i); e += d * d; }
    return { 20 * std::log10 (std::sqrt (A * A + B * B) / 0.5), 20 * std::log10 (std::sqrt (2 * e / (b - a)) / 0.5 + 1e-12) };
}
int main()
{
    int bad = 0; const double pi = juce::MathConstants<double>::pi;
    for (double ratio : { 1.0003, 44100.0 / 48000.0 * 1.0001, 44100.0 / 96000.0 })
        for (double hz : { 50.0, 1000.0, 10000.0, 16000.0, 19000.0 })
        {
            const int block = 512, blocks = 120; bridge::Resampler mine; mine.prepare (1, 4096); juce::WindowedSincInterpolator juceOne;
            std::vector<float> ym, yj; juce::int64 im = 0, ij = 0; auto tone = [&] (juce::int64 i) { return (float) (0.5 * std::sin (2 * pi * hz / 44100.0 * (double) i)); };
            for (int b = 0; b < blocks; ++b)
            {
                const int need = (int) std::ceil (ratio * block) + 8; std::vector<float> o ((size_t) block), in ((size_t) need); float* to[1] { o.data() };
                for (int i = 0; i < need; ++i) mine.input (0)[i] = tone (im + i);
                im += mine.process (ratio, to, block); ym.insert (ym.end(), o.begin(), o.end());
                for (int i = 0; i < need; ++i) in[(size_t) i] = tone (ij + i);
                ij += juceOne.process (ratio, in.data(), o.data(), block); yj.insert (yj.end(), o.begin(), o.end());
            }
            const double w = 2 * pi * hz / 44100.0 * ratio; const auto m = measure (ym, w), j = measure (yj, w);
            const bool ok = std::abs (m.level) < 0.1 && m.error < -90.0; if (! ok) ++bad;
            std::printf ("ratio %.4f  %5.0f Hz: level %+.3f dB, error %.0f dB   (before: %+.3f dB, %.0f dB) %s\n", ratio, hz, m.level, m.error, j.level, j.error, ok ? "" : "FAIL");
        }
    std::printf ("resampler_test: %s\n", bad ? "FAILED" : "all passed"); return bad != 0;
}
