// EMBERLINE Bridge: TRACKS (four 8-channel streams + the master) after the computer's audio stood still, and after the first stream went away.
// Found in a user's log (2026-12-31): one stream was back at its target, the others stayed 1.5 s behind with a full buffer, dropping packets all the time.
// usage: stall_test (built by tests/stall_test.sh)
#include <JuceHeader.h>
#include <cstdio>
#include <cmath>
#include RECEIVER_H
static std::vector<uint8_t> packet (const char* name, int samples, int ch, uint32_t frame)
{   // every channel carries its own sample index as a ramp, so the output shows which moment each stream plays
    std::vector<uint8_t> p ((size_t) (28 + samples * ch * 3)); std::memcpy (p.data(), "VBAN", 4);
    p[4] = 16; p[5] = (uint8_t) (samples - 1); p[6] = (uint8_t) (ch - 1); p[7] = 2; std::memcpy (p.data() + 8, name, std::strlen (name)); std::memcpy (p.data() + 24, &frame, 4);
    auto* d = p.data() + 28;
    for (int i = 0; i < samples; ++i) { const int v = (int) (((juce::int64) frame * samples + i) % 4000000); for (int c = 0; c < ch; ++c) { *d++ = (uint8_t) v; *d++ = (uint8_t) (v >> 8); *d++ = (uint8_t) (v >> 16); } }
    return p;
}
enum What { steady, stallShort, stallLong, firstGone, firstOff, offOn };
static const char* const kWhat[] = { "nothing happens", "audio stands still 0.5 s", "audio stands still 3 s", "the first stream goes away", "the first stream is switched off", "a stream is off for 3 s" };
int main()
{
    juce::ScopedJuceInitialiser_GUI init; int bad = 0;
    for (int what = steady; what <= offOn; ++what)
    {
        bridge::Receiver rx (16982); juce::DatagramSocket q (false); q.bindToPort (0);
        const char* names[5] = { "SP16-T01-04", "SP16-T05-08", "SP16-T09-12", "SP16-T13-16", "SP16-MASTER" };
        double next[5] { 0, 0, 0, 0, 0.004 }; uint32_t fr[5] {};
        std::vector<std::vector<float>> o (34, std::vector<float> (1024)); std::vector<float*> out; for (auto& v : o) out.push_back (v.data());
        const double t0 = juce::Time::getMillisecondCounterHiRes(); double nextOut = 0.05; bool placed = false, offDone = false, onDone = false;
        const double from = 2.0, settle = 7.0, end = 11.0; int over = -1, under = 0; double worstSpread = 0, worstFill = 0; int jumps = 0; float prev[5] {}; bool have = false; int dead = 0;
        auto sum = [&] (bool o2) { int k = 0; for (auto& s : rx.streams()) if (s->enabled.load() && s->alive()) k += o2 ? s->overruns.load() : s->underruns.load(); return k; };
        for (;;)
        {
            const double t = (juce::Time::getMillisecondCounterHiRes() - t0) * 0.001; if (t > end) break;
            for (int s = 0; s < 5; ++s) while (next[s] <= t)
            {
                const int n = s < 4 ? 48 : 224; const bool gone = what == firstGone && s == 0 && t > from;
                if (! gone) { auto p = packet (names[s], n, s < 4 ? 8 : 2, fr[s]); q.write ("127.0.0.1", 16982, p.data(), (int) p.size()); }
                ++fr[s]; next[s] += n / 44100.0;
            }
            if (! placed && rx.streams().size() == 5) { placed = true; for (auto& s : rx.streams()) for (int i = 0; i < 5; ++i) if (s->name == names[i]) s->outFirst.store (i * 8); }
            auto set = [&] (const char* nm, bool on) { for (auto& s : rx.streams()) if (s->name == nm) s->enabled.store (on); };
            if (! offDone && t > from) { offDone = true; if (what == firstOff) set (names[0], false); if (what == offOn) set (names[2], false); }
            if (! onDone && t > from + 3.0) { onDone = true; if (what == offOn) set (names[2], true); }
            const double hold = what == stallShort ? 0.5 : what == stallLong ? 3.0 : 0.0;
            if (t > from && t < from + hold) { nextOut = t; juce::Thread::sleep (1); continue; }
            while (nextOut <= t)
            {
                for (auto& v : o) std::fill (v.begin(), v.end(), 0.0f);
                rx.render (out.data(), 34, 1024, 44100.0, 11.0); nextOut += 1024.0 / 44100.0;
                if (t < settle) continue;
                if (over < 0) { over = sum (true); under = sum (false); }
                float lo = 1e9f, hi = -1e9f;
                for (int i = 0; i < 5; ++i)
                {
                    if ((what == firstGone || what == firstOff) && i == 0) continue;
                    auto& v = o[(size_t) (i * 8)];
                    if (v[512] == 0.0f) { ++dead; continue; }
                    lo = juce::jmin (lo, v[512]); hi = juce::jmax (hi, v[512]);
                    if (have && std::abs ((v[0] - prev[i]) * 8388608.0f) > 20.0f) ++jumps;
                    for (int k = 1; k < 1024; ++k) if (std::abs ((v[(size_t) k] - v[(size_t) k - 1]) * 8388608.0f) > 20.0f) { ++jumps; break; }
                    prev[i] = v[1023];
                }
                have = true; worstSpread = juce::jmax (worstSpread, (double) (hi - lo) * 8388608.0 / 44.1);
                for (auto& s : rx.streams()) if (s->alive() && s->enabled.load()) worstFill = juce::jmax (worstFill, (double) s->fillMs.load());
            }
            juce::Thread::sleep (1);
        }
        over = sum (true) - over; under = sum (false) - under;
        const bool ok = over == 0 && under == 0 && jumps == 0 && dead == 0 && worstSpread < 1.0 && worstFill < 200.0;
        std::printf ("%-34s %s  in 4 s: clicks %d, packets thrown away %d, empty %d, silent %d; streams apart %.1f ms; fullest buffer %.0f ms\n", kWhat[what], ok ? "ok  " : "FAIL", jumps, over, under, dead, worstSpread, worstFill);
        std::fflush (stdout); if (! ok) ++bad;
    }
    std::printf ("stall_test: %s\n", bad ? "FAILED" : "all passed"); return bad != 0;
}
