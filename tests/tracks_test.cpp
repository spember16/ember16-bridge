// EMBERLINE Bridge: TRACKS (four 8-channel streams + the master) from one SP-16, with the master arriving later than the tracks, as EMBER16 sends it.
// Over this computer's own network, in real time. Before 0.2.2 the master ran dry and crackled. usage: tracks_test (built by tests/tracks_test.sh)
#include <JuceHeader.h>
#include <cstdio>
#include <cmath>
#include RECEIVER_H
static std::vector<uint8_t> packet (const char* name, int samples, int ch, uint32_t frame, double& ph)
{
    std::vector<uint8_t> p ((size_t) (28 + samples * ch * 3)); std::memcpy (p.data(), "VBAN", 4);
    p[4] = 16; p[5] = (uint8_t) (samples - 1); p[6] = (uint8_t) (ch - 1); p[7] = 2; std::memcpy (p.data() + 8, name, std::strlen (name)); std::memcpy (p.data() + 24, &frame, 4);
    auto* d = p.data() + 28;
    for (int i = 0; i < samples; ++i, ph += 0.05) { const int v = (int) (0.4 * std::sin (ph) * 8388607.0); for (int c = 0; c < ch; ++c) { *d++ = (uint8_t) v; *d++ = (uint8_t) (v >> 8); *d++ = (uint8_t) (v >> 16); } }
    return p;
}
int main()
{
    juce::ScopedJuceInitialiser_GUI init; int bad = 0;
    for (double late : { 0.0, 4.0, 8.0, 14.0 })
    {
        bridge::Receiver rx (16981); juce::DatagramSocket q (false); q.bindToPort (0);
        const char* names[5] = { "SP16-T01-04", "SP16-T05-08", "SP16-T09-12", "SP16-T13-16", "SP16-MASTER" };
        double ph[5] {}, next[5] { 0, 0, 0, 0, late * 0.001 }; uint32_t fr[5] {};
        std::vector<std::vector<float>> o (34, std::vector<float> (256)); std::vector<float*> out; for (auto& v : o) out.push_back (v.data());
        const double t0 = juce::Time::getMillisecondCounterHiRes(); double nextOut = 0.05; int base = -1;
        for (;;)
        {
            const double t = (juce::Time::getMillisecondCounterHiRes() - t0) * 0.001; if (t > 7.0) break;
            for (int s = 0; s < 5; ++s) while (next[s] <= t) { const int n = s < 4 ? 48 : 224; auto p = packet (names[s], n, s < 4 ? 8 : 2, fr[s]++, ph[s]); q.write ("127.0.0.1", 16981, p.data(), (int) p.size()); next[s] += n / 44100.0; }
            while (nextOut <= t) { for (auto& v : o) std::fill (v.begin(), v.end(), 0.0f); rx.render (out.data(), 34, 256, 48000.0, 10.0); nextOut += 256.0 / 48000.0; }
            if (t > 2.0 && base < 0) { base = 0; for (auto& s : rx.streams()) base += s->underruns.load(); }
            juce::Thread::sleep (1);
        }
        int un = 0, n = 0; for (auto& s : rx.streams()) { un += s->underruns.load(); ++n; }
        std::printf ("master %4.1f ms late: %d streams, %d dropouts in 5 s\n", late, n, un - base); if (n != 5 || un - base > 1) ++bad;
    }
    std::printf ("tracks_test: %s\n", bad ? "FAILED" : "all passed"); return bad != 0;
}
