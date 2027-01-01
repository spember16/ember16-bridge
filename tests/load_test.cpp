// EMBERLINE Bridge: how much of one processor core the receiver takes with everything on (TRACKS 32 ch, BUSES 8 ch, MASTER 2 ch).
// Found in a user's log (2026-12-31): an older Mac could not keep up and crackled. usage: load_test (built by tests/load_test.sh)
#include <JuceHeader.h>
#include <cstdio>
#include <cmath>
#include RECEIVER_H
int main()
{
    juce::ScopedJuceInitialiser_GUI init; int bad = 0;
    for (int outRate : { 44100, 48000, 96000 })
    {
        std::vector<std::shared_ptr<bridge::Stream>> st; const int ch[6] { 8, 8, 8, 8, 8, 2 };
        for (int i = 0; i < 6; ++i) { st.push_back (std::make_shared<bridge::Stream> ("S" + juce::String (i), "1", ch[i], 44100)); if (i) { st[(size_t) i]->leader = st[0].get(); st[(size_t) i]->leaderHold = st[0]; } }
        std::vector<std::vector<float>> o (64, std::vector<float> (1024)); std::vector<float*> out; for (auto& v : o) out.push_back (v.data());
        std::vector<int16_t> data (48 * 8); juce::Random r (1); for (auto& v : data) v = (int16_t) r.nextInt (juce::Range<int> (-9000, 9000));
        uint32_t frame = 0; double in = 0, cost = 0; const int blocks = 400;
        for (int b = 0; b < blocks; ++b)
        {
            in += 1024.0 * 44100 / outRate; while (frame * 48.0 < in + 3000) { for (int i = 0; i < 6; ++i) { bridge::PacketInfo p {}; p.channels = ch[i]; p.rate = 44100; p.samples = 48; p.frame = frame; p.type = 1; p.data = (const uint8_t*) data.data(); st[(size_t) i]->push (p); } ++frame; }
            const double t = juce::Time::getMillisecondCounterHiRes(); for (auto& s : st) s->pull (out.data(), 64, 1024, outRate, 10.0); cost += juce::Time::getMillisecondCounterHiRes() - t;
        }
        const double pc = 100.0 * cost / (blocks * 1024000.0 / outRate);
        std::printf ("out %d Hz: %.1f %% of a core\n", outRate, pc); if (pc > 8.0) ++bad;
    }
    std::printf ("load_test: %s\n", bad ? "FAILED" : "all passed"); return bad != 0;
}
