// EMBER16 Bridge: the receiver core with a simulated SP-16 (VBAN 8 ch, 24-bit, 44.1 kHz) whose clock runs fast or
// slow against a 48 kHz device: the buffer settles at the target, no dropouts, the tone stays clean; packet loss.
#include <JuceHeader.h>
#include <cstdio>
#include <cmath>
#include "../Source/Receiver.h"

static int fails = 0;
static void check (bool ok, const char* what) { std::printf ("%s %s\n", ok ? "ok  " : "FAIL", what); if (! ok) ++fails; }

static std::vector<uint8_t> packet (int frames, int ch, uint32_t frame, double& phase, double inc)
{
    std::vector<uint8_t> p ((size_t) (28 + frames * ch * 3));
    p[0] = 'V'; p[1] = 'B'; p[2] = 'A'; p[3] = 'N'; p[4] = 16; p[5] = (uint8_t) (frames - 1); p[6] = (uint8_t) (ch - 1); p[7] = 2;
    std::memcpy (p.data() + 8, "SP16-OUTS\0\0\0\0\0\0\0", 16);
    p[24] = (uint8_t) frame; p[25] = (uint8_t) (frame >> 8); p[26] = (uint8_t) (frame >> 16); p[27] = (uint8_t) (frame >> 24);
    uint8_t* d = p.data() + 28;
    for (int i = 0; i < frames; ++i, phase += inc)
        for (int c = 0; c < ch; ++c, d += 3)
        {
            const int32_t v = (int32_t) std::lrint (0.5 * std::sin (phase) * 8388607.0);
            d[0] = (uint8_t) v; d[1] = (uint8_t) (v >> 8); d[2] = (uint8_t) (v >> 16);
        }
    return p;
}

// sender clock off by ppm; 60 s; device 48 kHz in 256-frame blocks; target 10 ms. drop = lose every 500th packet
static void run (double ppm, bool drop, const char* label)
{
    bridge::Stream s ("SP16-OUTS", "10.0.0.2", 8, 44100);
    const double sendRate = 44100.0 * (1.0 + ppm * 1e-6), outRate = 48000.0, f = 440.0;
    double phase = 0.0, sendT = 0.0; uint32_t frame = 0;
    std::vector<float> o (256), prev;
    float* out[8] {}; out[0] = o.data();
    double t = 0.0, worstJump = 0.0, minFill = 1e9, maxFill = 0.0;
    for (int b = 0; b < (int) (60.0 * outRate / 256); ++b)
    {
        t += 256.0 / outRate;
        while (sendT <= t)                                              // packets due by now, on the sender's clock
        {
            auto p = packet (48, 8, frame, phase, 2.0 * juce::MathConstants<double>::pi * f / 44100.0);
            bridge::PacketInfo pi;
            const bool keep = ! drop || frame % 500 != 499;
            if (bridge::parse (p.data(), (int) p.size(), pi) && keep) s.push (pi);
            ++frame; sendT += 48.0 / sendRate;
        }
        std::fill (o.begin(), o.end(), 0.0f);
        s.pull (out, 8, 256, outRate, 10.0);
        if (t > 20.0)                                                   // after settling
        {
            minFill = std::min (minFill, (double) s.fillMs.load()); maxFill = std::max (maxFill, (double) s.fillMs.load());
            for (int i = 1; i < 256; ++i) worstJump = std::max (worstJump, (double) std::abs (o[(size_t) i] - o[(size_t) i - 1]));
        }
    }
    const double maxStep = 0.5 * 2.0 * juce::MathConstants<double>::pi * f / outRate * 1.05;   // a 440 Hz sine's biggest step at 48 kHz
    char b1[200];
    std::snprintf (b1, sizeof b1, "%s: buffer %.1f-%.1f ms (target 10), %d underruns, ratio %+.0f ppm", label, minFill, maxFill, s.underruns.load(), (double) s.ratioPpm.load());
    check (minFill > 7.0 && maxFill < 13.0, b1);
    if (! drop) check (std::abs (s.ratioPpm.load() - ppm) < 25.0, (juce::String (label) + ": the steering settles on the true drift").toRawUTF8());
    check (s.underruns.load() <= 1, (juce::String (label) + ": no dropouts after the first fill").toRawUTF8());
    if (! drop) check (worstJump < maxStep, (juce::String (label) + ": the tone stays clean (no clicks)").toRawUTF8());
    else check (s.lost.load() > 100, (juce::String (label) + ": lost packets counted and filled with silence").toRawUTF8());
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    {
        uint8_t bad[30] {};
        bridge::PacketInfo p;
        check (! bridge::parse (bad, 30, p), "not VBAN: refused");
        double ph = 0;
        auto ok = packet (48, 8, 7, ph, 0.01);
        check (bridge::parse (ok.data(), (int) ok.size(), p) && p.rate == 44100 && p.samples == 48 && p.channels == 8 && p.frame == 7
               && juce::String (p.name) == "SP16-OUTS", "a VBAN packet from EMBER16 reads back (44.1 kHz, 48 x 8, frame 7)");
        ok[7] = 0x12;   // a codec: not PCM
        check (! bridge::parse (ok.data(), (int) ok.size(), p), "a packet with a codec: refused");
    }
    run (0.0, false, "same clock");
    run (+100.0, false, "SP-16 100 ppm fast");
    run (-100.0, false, "SP-16 100 ppm slow");
    run (+50.0, true, "packet loss");
    {   // audio arriving before the device starts: playback starts at the target, not seconds late
        bridge::Stream s ("SP16-OUTS", "10.0.0.2", 8, 44100);
        double ph = 0;
        for (uint32_t f = 0; f < 200; ++f) { auto p = packet (48, 8, f, ph, 0.01); bridge::PacketInfo pi; bridge::parse (p.data(), (int) p.size(), pi); s.push (pi); }
        std::vector<float> o (256); float* out[8] {}; out[0] = o.data();
        s.pull (out, 8, 256, 48000.0, 10.0);
        char b[120]; std::snprintf (b, sizeof b, "a backlog (218 ms queued) is skipped: plays at %.1f ms", (double) s.fillMs.load());
        check (s.fillMs.load() < 12.0, b);
    }
    std::printf ("bridge_test: %s\n", fails ? (juce::String (fails) + " failed").toRawUTF8() : "all passed");
    return fails ? 1 : 0;
}
