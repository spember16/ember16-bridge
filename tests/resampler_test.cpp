// EMBERLINE Bridge: bridge::PolyphaseResampler vs juce::LagrangeInterpolator vs juce::WindowedSincInterpolator
// quality (THD+N of resampled sines), CPU (40 ch x 128 frames), drop-in semantics, no clicks
#include <JuceHeader.h>
#include "../Source/PolyphaseResampler.h"
#include <chrono>
#include <cstdio>
#include <functional>

static int failures = 0;
static void check (bool ok, const char* what)
{
    std::printf ("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (! ok) ++failures;
}

// ratio for block b: nominal * (1 + correction), correction a slow +-ppm sine (period ~ 3 s of 128-frame blocks)
using RatioFn = std::function<double (int block)>;

struct RunResult { double thdn = 0, maxErr = 0; std::vector<int> used; std::vector<float> out; };

// Runs one interpolator over a sine at freq (Hz, input rate fsIn), amplitude amp, nBlocks blocks of blockOut
// outputs. The read position of each output is tracked exactly the way the interpolators advance it (JUCE's loop),
// then A sin + B cos (+ DC) at the input frequency is least-squares fitted against the output in input-sample time.
// That absorbs any constant latency and gain, so the residual is the THD+N.
template <typename Interp>
static RunResult run (Interp& ip, double freq, double fsIn, double amp, const RatioFn& ratioFor, int nBlocks, int blockOut,
                   int skip = 4096)
{
    ip.reset();
    const double w = 2.0 * juce::MathConstants<double>::pi * freq / fsIn;
    RunResult r;
    std::vector<float> in ((size_t) blockOut * 4 + 64), out ((size_t) blockOut);
    long long inPos = 0;             // index of the next input sample to feed
    double pos = 1.0;                // mirror of the interpolator's subSamplePos
    long long pushed = 0;            // mirror of the samples it has pushed
    std::vector<double> tk;          // read position (input-sample time) of each output
    for (int b = 0; b < nBlocks; ++b)
    {
        const double ratio = ratioFor (b);
        const int need = (int) std::ceil (ratio * blockOut) + 8;
        for (int i = 0; i < need; ++i) in[(size_t) i] = (float) (amp * std::sin (w * (double) (inPos + i)));
        const int used = ip.process (ratio, in.data(), out.data(), blockOut);
        r.used.push_back (used);
        for (int i = 0; i < blockOut; ++i)
        {
            while (pos >= 1.0) { ++pushed; pos -= 1.0; }
            tk.push_back ((double) pushed + pos);
            pos += ratio;
            r.out.push_back (out[(size_t) i]);
        }
        inPos += used;
    }
    // least squares: y ~ a sin (w t) + b cos (w t) + c
    double S[3][3] = {}, v[3] = {};
    const size_t n = r.out.size();
    for (size_t i = (size_t) skip; i < n; ++i)
    {
        const double f[3] = { std::sin (w * tk[i]), std::cos (w * tk[i]), 1.0 };
        for (int x = 0; x < 3; ++x) { v[x] += f[x] * r.out[i]; for (int y = 0; y < 3; ++y) S[x][y] += f[x] * f[y]; }
    }
    // solve 3x3 (Cramer)
    auto det3 = [] (double m[3][3]) { return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]); };
    const double D = det3 (S);
    double coef[3];
    for (int c = 0; c < 3; ++c)
    {
        double M[3][3];
        for (int x = 0; x < 3; ++x) for (int y = 0; y < 3; ++y) M[x][y] = y == c ? v[x] : S[x][y];
        coef[c] = det3 (M) / D;
    }
    double es = 0, ss = 0;
    for (size_t i = (size_t) skip; i < n; ++i)
    {
        const double ideal = coef[0] * std::sin (w * tk[i]) + coef[1] * std::cos (w * tk[i]) + coef[2];
        const double e = r.out[i] - ideal;
        es += e * e; ss += ideal * ideal;
        r.maxErr = std::max (r.maxErr, std::abs (e));
    }
    r.thdn = 10.0 * std::log10 (es / ss + 1e-30);
    return r;
}

static double dbfs (double x) { return 20.0 * std::log10 (x + 1e-30); }

template <typename Interp>
static double timeBlocks (double ratio, int reps)
{
    constexpr int kCh = 40, kOut = 128;
    std::vector<Interp> ip ((size_t) kCh);
    std::vector<std::vector<float>> in ((size_t) kCh, std::vector<float> (kOut * 2 + 64)), out ((size_t) kCh, std::vector<float> (kOut));
    juce::Random rnd (1234);
    for (auto& v : in) for (auto& x : v) x = rnd.nextFloat() * 2.0f - 1.0f;
    double sink = 0;
    auto once = [&]
    {
        for (int c = 0; c < kCh; ++c) ip[(size_t) c].process (ratio, in[(size_t) c].data(), out[(size_t) c].data(), kOut);
        for (int c = 0; c < kCh; ++c) sink += out[(size_t) c][(size_t) (c % kOut)];
    };
    for (int i = 0; i < 200; ++i) once();
    double best = 1e30;
    for (int run = 0; run < 5; ++run)
    {
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < reps; ++i) once();
        const double us = std::chrono::duration<double, std::micro> (std::chrono::steady_clock::now() - t0).count() / reps;
        best = std::min (best, us);
    }
    if (sink == 12345.678) std::printf ("."); // keep the work
    return best;
}

int main()
{
    using Poly = bridge::PolyphaseResampler;
    const double fsIn = 44100.0, amp = 0.5;   // -6 dBFS
    const int nBlocks = 1200, blockOut = 128;

    std::printf ("PolyphaseResampler: %d taps, %d phases, latency %.0f input samples\n\n", Poly::kTaps, Poly::kPhases, (double) Poly::getBaseLatency());

    struct Case { const char* name; double nominal; double ppm; };
    const Case cases[] = {
        { "44.1k->48k fixed    ", 44100.0 / 48000.0, 0 },
        { "44.1k->48k +-1000ppm", 44100.0 / 48000.0, 1000 },
        { "48k->44.1k fixed    ", 48000.0 / 44100.0, 0 },
        { "48k->44.1k +-1000ppm", 48000.0 / 44100.0, 1000 },
        { "44.1k->44.1k +-1000ppm", 1.0, 1000 },
    };
    const double tones[] = { 1000.0, 10000.0, 18000.0, 20000.0 };

    std::printf ("THD+N (dB re the fitted sine), max |error| (dBFS)\n");
    std::printf ("%-24s %7s  %18s %18s %18s\n", "case", "tone", "Lagrange", "WindowedSinc", "Polyphase");
    for (const auto& cs : cases)
    {
        const RatioFn rf = [cs] (int b) { return cs.nominal * (1.0 + cs.ppm * 1e-6 * std::sin (2.0 * juce::MathConstants<double>::pi * b / 300.0)); };
        for (double tone : tones)
        {
            // for downsampling 48k->44.1k "fsIn" is 48k and the test tones stay below the output Nyquist
            const double fin = cs.nominal > 1.05 ? 48000.0 : fsIn;
            juce::LagrangeInterpolator lg; juce::WindowedSincInterpolator ws; Poly pp;
            const auto a = run (lg, tone, fin, amp, rf, nBlocks, blockOut);
            const auto b = run (ws, tone, fin, amp, rf, nBlocks, blockOut);
            const auto c = run (pp, tone, fin, amp, rf, nBlocks, blockOut);
            std::printf ("%-24s %6.0fk  %8.1f (%6.1f) %8.1f (%6.1f) %8.1f (%6.1f)\n", cs.name, tone / 1000.0,
                         a.thdn, dbfs (a.maxErr), b.thdn, dbfs (b.maxErr), c.thdn, dbfs (c.maxErr));
            if (tone == 10000.0)
            {
                char msg[160];
                const double lim = cs.ppm == 0 ? -90.0 : -80.0;
                std::snprintf (msg, sizeof msg, "%s 10 kHz THD+N %.1f dB <= %.0f dB", cs.name, c.thdn, lim);
                check (c.thdn <= lim, msg);
            }
            if (tone == 1000.0)
            {
                char msg[160];
                std::snprintf (msg, sizeof msg, "%s 1 kHz THD+N %.1f dB <= -100 dB", cs.name, c.thdn);
                check (c.thdn <= -100.0, msg);
            }
        }
    }

    // ---- drop-in semantics: returned counts identical to JUCE's for the same ratio sequence -------------------
    std::printf ("\nDrop-in semantics\n");
    {
        bool same = true;
        const RatioFn rf = [] (int b) { return 44100.0 / 48000.0 * (1.0 + 0.005 * std::sin (b * 0.37)) + (b % 50 == 0 ? 0.004 : 0.0); };
        juce::LagrangeInterpolator lg; Poly pp;
        const auto a = run (lg, 1000.0, fsIn, amp, rf, 600, 128, 0);
        const auto c = run (pp, 1000.0, fsIn, amp, rf, 600, 128, 0);
        same = a.used == c.used;
        check (same, "input samples used per block == juce::LagrangeInterpolator (ratio jumping +-0.5 %)");
        const RatioFn rf2 = [] (int) { return 48000.0 / 44100.0 * 1.004; };
        juce::WindowedSincInterpolator ws; Poly pp2;
        check (run (ws, 1000.0, 48000.0, amp, rf2, 300, 1024, 0).used == run (pp2, 1000.0, 48000.0, amp, rf2, 300, 1024, 0).used,
               "input samples used per block == juce::WindowedSincInterpolator (downsampling, 1024-frame blocks)");
    }
    {
        // block-size independence: 32 / 128 / 1024-frame blocks give the same output (state carried across blocks)
        const double ratio = 44100.0 / 48000.0 * 1.0003;
        const RatioFn rf = [ratio] (int) { return ratio; };
        Poly p1, p2, p3;
        const auto a = run (p1, 7000.0, fsIn, amp, rf, 32 * 32, 32, 0);
        const auto b = run (p2, 7000.0, fsIn, amp, rf, 8 * 32, 128, 0);
        const auto c = run (p3, 7000.0, fsIn, amp, rf, 32, 1024, 0);
        double md = 0;
        for (size_t i = 0; i < a.out.size(); ++i) md = std::max ({ md, (double) std::abs (a.out[i] - b.out[i]), (double) std::abs (a.out[i] - c.out[i]) });
        char msg[160]; std::snprintf (msg, sizeof msg, "output identical for 32 / 128 / 1024-frame blocks (max diff %.2g)", md);
        check (md < 1e-6, msg);
    }
    {
        // latency: impulse at input 100, ratio 1 -> the output peaks at index 100 + latency
        Poly p; std::vector<float> in (400, 0.0f), out (300);
        in[100] = 1.0f;
        p.process (1.0, in.data(), out.data(), 300);
        int pk = (int) (std::max_element (out.begin(), out.end(), [] (float x, float y) { return std::abs (x) < std::abs (y); }) - out.begin());
        // output k at ratio 1 reads input at (k) - Taps/2 (+ pos 0): the first output already pushed sample 0
        char msg[160]; std::snprintf (msg, sizeof msg, "impulse at input 100 peaks at output %d (latency %d samples, expected %d)", pk, pk - 100, Poly::kTaps / 2);
        check (pk - 100 == Poly::kTaps / 2, msg);
    }

    // ---- clicks: error stays bounded across block boundaries and ratio jumps -------------------------------
    std::printf ("\nNo clicks (max |error| vs the ideal sine, 5 kHz -6 dBFS)\n");
    {
        struct J { const char* name; RatioFn rf; int block; };
        const J js[] = {
            { "44.1->48, ratio steps +-0.5 % every 7 blocks, 128", [] (int b) { return 44100.0 / 48000.0 * (1.0 + ((b / 7) % 2 ? 0.005 : -0.005)); }, 128 },
            { "44.1->44.1, ratio crossing 1.0 (+-1000 ppm), 32", [] (int b) { return 1.0 + 0.001 * std::sin (b * 0.05); }, 32 },
            { "44.1->44.1, ratio steps 1.0 <-> 1.005, 128", [] (int b) { return (b / 5) % 2 ? 1.005 : 0.995; }, 128 },
            { "44.1->96, +-0.5 % random per block, 1024", [] (int b) { return 44100.0 / 96000.0 * (1.0 + 0.005 * std::sin (b * 12.9898)); }, 1024 },
        };
        for (const auto& j : js)
        {
            Poly p;
            const auto r = run (p, 5000.0, fsIn, amp, j.rf, 200000 / j.block, j.block);
            char msg[200]; std::snprintf (msg, sizeof msg, "%s: max err %.1f dBFS (<= -95), THD+N %.1f dB", j.name, dbfs (r.maxErr), r.thdn);
            check (dbfs (r.maxErr) <= -95.0, msg);
        }
    }

    // ---- CPU -------------------------------------------------------------------------------------------------
    std::printf ("\nCPU: 40 channels x 128 output frames, 44.1k->48k (best of 5 x 2000 blocks)\n");
    const double r48 = 44100.0 / 48000.0;
    const double tl = timeBlocks<juce::LagrangeInterpolator> (r48, 2000);
    const double tw = timeBlocks<juce::WindowedSincInterpolator> (r48, 200);
    const double tp = timeBlocks<Poly> (r48, 2000);
    std::printf ("  Lagrange      %8.1f us\n  WindowedSinc  %8.1f us\n  Polyphase     %8.1f us  (%.2fx Lagrange, %.1fx faster than WindowedSinc)\n",
                 tl, tw, tp, tp / tl, tw / tp);
    const double tpd = timeBlocks<Poly> (48000.0 / 44100.0, 2000);
    std::printf ("  Polyphase 48k->44.1k %8.1f us\n", tpd);
    char msg[160]; std::snprintf (msg, sizeof msg, "Polyphase CPU %.2fx Lagrange <= 6x", tp / tl);
    check (tp <= 6.0 * tl, msg);

    std::printf ("\n%s (%d failure%s)\n", failures == 0 ? "ALL PASS" : "FAILED", failures, failures == 1 ? "" : "s");
    return failures == 0 ? 0 : 1;
}
