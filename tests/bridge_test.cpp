// EMBERLINE Bridge: the receiver core with a simulated SP-16 (VBAN 8 ch, 24-bit, 44.1 kHz) whose clock runs fast or
// slow against a 48 kHz device: the buffer settles at the target, no dropouts, the tone stays clean; packet loss.
#include <JuceHeader.h>
#include <cstdio>
#include <cmath>
#include "../Source/Receiver.h"
#include "../Source/Spante.h"
#include "vban_send.h"
#include "vban_find.h"   // a copy of EMBER16's SEND TO finder (juce/app/NetFind.h)


// [spante] one DriftOS packet: RTP PT 96 (mono layout) or 97 (stereo), L24 big-endian, 48 frames x ch; an impulse at absolute sample `click` on ch 0
static std::vector<uint8_t> spantePacket (int ch, uint16_t seq, uint32_t ts, uint32_t ssrc, uint32_t click, float level = 0.0f, int pt = 96)
{
    std::vector<uint8_t> v (12 + 48 * ch * 3, 0);
    v[0] = 0x80; v[1] = (uint8_t) pt; v[2] = (uint8_t) (seq >> 8); v[3] = (uint8_t) seq;
    for (int i = 0; i < 4; ++i) { v[4 + i] = (uint8_t) (ts >> (24 - 8 * i)); v[8 + i] = (uint8_t) (ssrc >> (24 - 8 * i)); }
    for (int f = 0; f < 48; ++f)
        for (int c = 0; c < ch; ++c)
        {
            float x = level;
            if (c == 0 && ts + (uint32_t) f == click) x = 0.9f;
            const int32_t q = (int32_t) std::lrint (x * 8388607.0f);
            uint8_t* d = v.data() + 12 + (f * ch + c) * 3;
            d[0] = (uint8_t) (q >> 16); d[1] = (uint8_t) (q >> 8); d[2] = (uint8_t) q;
        }
    return v;
}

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
    bridge::steerClock() = [&] { return t; };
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

// [devclock] a device that says 48 kHz but really runs at realRate, pulling `block` frames per callback, `burst`
// callbacks back to back then a pause (1 = steady); 60 s; receive buffer 10 ms. The Bridge measures the real pace and
// the bursts: no dropouts after the start, the buffer stays put (no resyncs), the tone stays clean.
static void runDevice (double realRate, int block, int burst, const char* label)
{
    bridge::Receiver rx (16990);
    double simT = 0.0; rx.testClock = [&] { return simT; }; bridge::steerClock() = [&] { return simT; };
    bridge::Stream s ("SP16-OUTS", "10.0.0.2", 8, 44100);
    const double f = 440.0;
    double phase = 0.0, sendT = 0.0; uint32_t frame = 0;
    std::vector<float> o ((size_t) block);
    float* out[8] {}; out[0] = o.data();
    double worstJump = 0.0, minFill = 1e9, maxFill = 0.0; int underAt20 = -1, resyncAt20 = -1;
    const int callbacks = (int) (60.0 * realRate / block);
    for (int b = 0; b < callbacks; ++b)
    {
        if (b % burst == 0) simT += (double) block * burst / realRate;  // a burst's worth of time, then its callbacks at once
        while (sendT <= simT)
        {
            auto p = packet (48, 8, frame, phase, 2.0 * juce::MathConstants<double>::pi * f / 44100.0);
            bridge::PacketInfo pi;
            if (bridge::parse (p.data(), (int) p.size(), pi)) s.push (pi);
            ++frame; sendT += 48.0 / 44100.0;
        }
        std::fill (o.begin(), o.end(), 0.0f);
        double target = 10.0;
        const double rate = std::getenv ("BRIDGE_OLD_PLAYOUT") ? 48000.0 : rx.playoutRate (block, 48000.0, target);
        s.pull (out, 8, block, rate, target);
        if (simT > 20.0)
        {
            if (underAt20 < 0) { underAt20 = s.underruns.load(); resyncAt20 = s.resyncs.load(); }
            minFill = std::min (minFill, (double) s.fillMs.load()); maxFill = std::max (maxFill, (double) s.fillMs.load());
            for (int i = 1; i < block; ++i) worstJump = std::max (worstJump, (double) std::abs (o[(size_t) i] - o[(size_t) i - 1]));
        }
    }
    const double maxStep = 0.5 * 2.0 * juce::MathConstants<double>::pi * f / realRate * 1.05;
    char b1[260];
    std::snprintf (b1, sizeof b1, "%s: measured %.0f Hz, burst %.1f ms; after 20 s: %d dropouts, %d resyncs, buffer %.1f-%.1f ms",
                   label, rx.devRateNow.load(), rx.devBurstMs.load(), s.underruns.load() - underAt20, s.resyncs.load() - resyncAt20, minFill, maxFill);
    check (std::abs (rx.devRateNow.load() - realRate) < realRate * 0.001 && s.underruns.load() == underAt20 && s.resyncs.load() == resyncAt20
           && maxFill - minFill < 4.0 + 1.3 * rx.devBurstMs.load(), b1);
    check (worstJump < maxStep, (juce::String (label) + ": the tone stays clean (no clicks)").toRawUTF8());
}


// [steer] after SPante's tests (hdslave): a 10 kHz tone at -6 dBFS through the receiver with the sender's clock off by
// ppm, packets arriving in bursts of `burst` with up to jitterUs of random delay, the device pulling 128 frames;
// after the steering settles, the output is fitted with the ideal sine (frequency found by search) and the residual is
// what the receiver added (pitch wobble from the steering, converter noise, clicks), in dB below the tone.
static double toneResidualDb (double ppm, int burst, double jitterUs, int devBurst = 1, double cushionMs = 10.0)
{
    bridge::Stream s ("SP16-OUTS", "10.0.0.2", 8, 44100);
    const double sendRate = 44100.0 * (1.0 + ppm * 1e-6), outRate = 48000.0, f = 10000.0;
    double phase = 0.0; uint32_t frame = 0;
    juce::Random rnd (7);
    std::vector<std::pair<double, std::vector<uint8_t>>> inFlight;   // arrival time, packet
    double nextSend = 0.0, t = 0.0, lastArrive = 0.0;
    double clk = 0.0;
    bridge::steerClock() = [&] { return clk; };                        // the receiver's clock = simulated time
    std::vector<float> o (128), cap;
    float* out[8] {}; out[0] = o.data();
    double pmin = 1e9, pmax = -1e9, emin[3] = { 1e9, 1e9, 1e9 }, emax[3] = { -1e9, -1e9, -1e9 };
    const double step = 2.0 * juce::MathConstants<double>::pi * f / 44100.0;
    for (int b = 0; b < (int) (26.0 * outRate / 128); ++b)
    {
        if (b % devBurst == 0) t += 128.0 * devBurst / outRate;        // the device takes devBurst blocks at once
        while (nextSend <= t)
        {   // the sender makes a packet every 48 samples of its clock; the network delivers it in bursts, jittered
            auto p = packet (48, 8, frame, phase, step);
            for (size_t k = 0; k < p.size(); ++k) (void) k;
            const double burstEnd = (std::floor ((double) frame / burst) + 1.0) * burst * 48.0 / sendRate;
            const double arrive = std::max (lastArrive, burstEnd + rnd.nextDouble() * jitterUs * 1e-6);   // delayed, not reordered
            lastArrive = arrive;
            inFlight.push_back ({ arrive, std::move (p) });
            ++frame; nextSend += 48.0 / sendRate;
        }
        std::sort (inFlight.begin(), inFlight.end(), [] (auto& a, auto& b) { return a.first < b.first; });
        size_t k = 0;
        for (; k < inFlight.size() && inFlight[k].first <= t; ++k)
        { clk = inFlight[k].first; bridge::PacketInfo pi; if (bridge::parse (inFlight[k].second.data(), (int) inFlight[k].second.size(), pi)) s.push (pi); }   // at its own arrival time
        clk = t;
        inFlight.erase (inFlight.begin(), inFlight.begin() + (long) k);
        std::fill (o.begin(), o.end(), 0.0f);
        // (the device's re-measured rate wanders a few Hz, but playoutRate only passes it on beyond 0.2 %: the stream sees
        // the nominal rate, checked by the "measured pace" test below)
        s.pull (out, 8, 128, outRate, cushionMs);
        if (t > 22.0) { cap.insert (cap.end(), o.begin(), o.end()); pmin = std::min (pmin, (double) s.ratioPpm.load()); pmax = std::max (pmax, (double) s.ratioPpm.load());
                          for (int q = 0; q < 3; ++q) { const double v = q == 0 ? s.steerRaw.load() : q == 1 ? s.steerAvg.load() : s.steerSmooth.load(); emin[q] = std::min (emin[q], v); emax[q] = std::max (emax[q], v); } }
    }
    bridge::steerClock() = nullptr;
    if (std::getenv ("STEER_DEBUG")) std::printf ("   [ppm %.0f burst %d jitter %.0f] underruns %d lost %d late %d ratio %.0f..%.0f ppm; err raw %.3f..%.3f avg %.3f..%.3f smooth %.4f..%.4f ms\n", ppm, burst, jitterUs, s.underruns.load(), s.lost.load(), s.late.load(), pmin, pmax, emin[0], emax[0], emin[1], emax[1], emin[2], emax[2]);
    // what you'd hear: each 100 ms window is fitted with its own ideal sine (frequency searched, amplitude and phase
    // fitted), so a slow few-ppm drift of the speed doesn't count but wobble, noise and clicks do; the worst window wins
    const size_t win = 4800;
    double worstDb = -200.0;
    for (size_t w0 = 0; w0 + win <= cap.size(); w0 += win)
    {
        auto residual = [&] (double fo, double& amp)
        {
            double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0;
            const double w = 2.0 * juce::MathConstants<double>::pi * fo / outRate;
            for (size_t i = 0; i < win; ++i) { const double sn = std::sin (w * (double) i), cs = std::cos (w * (double) i), y = cap[w0 + i]; ss += sn * sn; sc += sn * cs; cc += cs * cs; ys += y * sn; yc += y * cs; }
            const double det = ss * cc - sc * sc, A = (ys * cc - yc * sc) / det, B = (yc * ss - ys * sc) / det;
            double e = 0;
            for (size_t i = 0; i < win; ++i) { const double d = cap[w0 + i] - (A * std::sin (w * (double) i) + B * std::cos (w * (double) i)); e += d * d; }
            amp = std::sqrt (A * A + B * B);
            return std::sqrt (e / (double) win);
        };
        double lo = f * (1.0 + ppm * 1e-6) - 2.0, hi = f * (1.0 + ppm * 1e-6) + 2.0, amp = 0;
        for (int it = 0; it < 40; ++it)
        {
            const double m1 = lo + (hi - lo) / 3, m2 = hi - (hi - lo) / 3;
            if (residual (m1, amp) < residual (m2, amp)) hi = m2; else lo = m1;
        }
        const double r = residual (0.5 * (lo + hi), amp);
        worstDb = std::max (worstDb, 20.0 * std::log10 (std::max (1e-12, r / (amp / std::sqrt (2.0)))));
    }
    return worstDb;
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
    runDevice (46000.0, 128, 1, "device says 48 kHz, really runs 46 kHz");
    runDevice (48000.0, 128, 8, "device pulls 8 blocks at once (bursts)");
    runDevice (48000.0, 128, 1, "steady 48 kHz device (unchanged)");
    run (+100.0, false, "SP-16 100 ppm fast");
    run (-100.0, false, "SP-16 100 ppm slow");
    run (+50.0, true, "packet loss");
    {   // one SP-16, two streams (8 ch in 48-sample packets, 2 ch in 224-sample packets), the same tone, 60 s, +100 ppm:
        // the follower plays sample-aligned with the leader all the way (multitrack stems line up)
        auto lead = std::make_shared<bridge::Stream> ("SP16-OUTS", "10.0.0.2", 8, 44100);
        auto fol = std::make_shared<bridge::Stream> ("SP16-MASTER", "10.0.0.2", 2, 44100);
        fol->leader = lead.get(); fol->leaderHold = lead;
        const double sendRate = 44100.0 * 1.0001, outRate = 48000.0;
        double ph8 = 0, ph2 = 0, sendT8 = 0, sendT2 = 0, t = 0; uint32_t f8 = 0, f2 = 0;
        bridge::steerClock() = [&] { return t; };
        const double inc = 2.0 * juce::MathConstants<double>::pi * 300.0 / 44100.0;
        std::vector<float> o8 (256), o2 (256); float* out8[8] {}; out8[0] = o8.data(); float* out2[2] {}; out2[0] = o2.data();
        double worst = 0, liveAt = -1, worstT = 0; int worstI = 0; bool started = false;
        for (int b = 0; b < (int) (60.0 * outRate / 256); ++b)
        {
            t += 256.0 / outRate;
            while (sendT8 <= t) { auto p = packet (48, 8, f8, ph8, inc); bridge::PacketInfo pi; bridge::parse (p.data(), (int) p.size(), pi); lead->push (pi); ++f8; sendT8 += 48.0 / sendRate; }
            while (sendT2 <= t) { auto p = packet (224, 2, f2, ph2, inc); bridge::PacketInfo pi; bridge::parse (p.data(), (int) p.size(), pi); std::memcpy (pi.name, "SP16-MASTER", 12); fol->push (pi); ++f2; sendT2 += 224.0 / sendRate; }
            std::fill (o8.begin(), o8.end(), 0.0f); std::fill (o2.begin(), o2.end(), 0.0f);
            lead->pull (out8, 8, 256, outRate, 10.0);
            fol->pull (out2, 2, 256, outRate, 10.0);
            if (fol->live.load() && liveAt < 0) liveAt = t;
            if (liveAt >= 0 && t > liveAt + 1.0) { started = true; for (int i = 0; i < 256; ++i) { const double d = std::abs (o8[(size_t) i] - o2[(size_t) i]); if (d > worst) { worst = d; worstT = t; worstI = i; } } }
        }
        char b[160]; std::snprintf (b, sizeof b, "two streams from one SP-16 stay sample-aligned for 60 s (largest difference %.5f, positions %lld / %lld)",
                                    worst, (long long) lead->readPos.load(), (long long) fol->readPos.load());
        check (started && worst < 0.01 && std::llabs (lead->readPos.load() - fol->readPos.load()) <= 2, b);
    }
    {   // audio arriving before the device starts: playback starts at the target, not seconds late
        bridge::Stream s ("SP16-OUTS", "10.0.0.2", 8, 44100);
        double ph = 0;
        for (uint32_t f = 0; f < 200; ++f) { auto p = packet (48, 8, f, ph, 0.01); bridge::PacketInfo pi; bridge::parse (p.data(), (int) p.size(), pi); s.push (pi); }
        std::vector<float> o (256); float* out[8] {}; out[0] = o.data();
        s.pull (out, 8, 256, 48000.0, 10.0);
        char b[120]; std::snprintf (b, sizeof b, "a backlog (218 ms queued) is skipped: plays at %.1f ms", (double) s.fillMs.load());
        check (s.fillMs.load() < 12.0, b);
    }
    {   // [aes67] end to end on this machine: EMBER16's sender in RTP mode (unicast to 127.0.0.1:5004, SAP on 9875) ->
        // the Bridge finds the stream by its announcement, joins it and plays it
        bridge::Receiver rx;
        check (rx.rtpListening(), "RTP / SAP listeners bound (5004, 9875)");
        {
            vban::Tap tap (vban::Outputs, "127.0.0.1", vban::kPort, vban::Tap::Rtp);
            float L[64], R[64], o[6][64];
            const float* outs[6] = { o[0], o[1], o[2], o[3], o[4], o[5] };
            std::vector<float> out (256); float* outp[8] {}; outp[0] = out.data();
            double ph = 0; float peakOut = 0;
            for (int b = 0; b < 1400; ++b)                                    // ~2 s
            {
                for (int i = 0; i < 64; ++i, ph += 0.03) { L[i] = R[i] = 0.3f * (float) std::sin (ph); for (int c = 0; c < 6; ++c) o[c][i] = 0.0f; }
                tap.pushBlock (L, R, outs, 6, 64);
                if (b % 4 == 3) { std::fill (out.begin(), out.end(), 0.0f); rx.render (outp, 8, 256, 44100.0, 10.0); for (float v : out) peakOut = std::max (peakOut, std::abs (v)); }
                juce::Thread::sleep (1);
            }
            const auto v = rx.streams();
            bool found = false;
            for (auto& s : v) if (s->name == "SP16-OUTS" && s->channels == 8 && s->inRate == 44100 && s->packets.load() > 100) found = true;
            check (found, "the Bridge found SP16-OUTS (8 ch, 44.1 kHz) from its SAP announcement and receives its RTP");
            char b[100]; std::snprintf (b, sizeof b, "and plays it (peak %.2f of 0.30)", peakOut);
            check (peakOut > 0.25f && peakOut < 0.35f, b);
        }
    }
    {   // EMBER16's SEND TO list: the Bridge answers a VBAN identification ping with its name (as Voicemeeter does)
        bridge::Receiver rx (16980);
        juce::DatagramSocket q (false);
        q.bindToPort (0);
        uint8_t rq[28]; netfind::pingRequest (rq, 7);
        q.write ("127.0.0.1", 16980, rq, 28);
        uint8_t buf[2048]; int n = 0; juce::String ip; int port = 0;
        if (q.waitUntilReady (true, 1000) == 1) n = q.read (buf, (int) sizeof buf, false, ip, port);
        netfind::Finder f;
        f.add ("10.0.0.9", buf, n);
        const auto l = f.list();
        const bool ok = n == 28 + 676 && l.size() == 1 && l[0].apps == "BRIDGE"
                        && l[0].host == juce::SystemStats::getComputerName().toUpperCase();
        char b[200]; std::snprintf (b, sizeof b, "the Bridge answers EMBER16's SEND TO ping: %d bytes, listed as \"%s (%s)\"", n,
                                    l.empty() ? "?" : l[0].host.toRawUTF8(), l.empty() ? "?" : l[0].apps.toRawUTF8());
        check (ok, b);
        // a Voicemeeter-style reply (same layout) is listed as VOICEMEETER, and both on one computer join up
        auto vm = netfind::pingReply (1, "Voicemeeter Banana", "Voicemeeter Banana", "studio-pc");
        f.add ("10.0.0.9", vm.data(), (int) vm.size());
        check (f.list().size() == 1 && f.list()[0].apps == "BRIDGE + VOICEMEETER", "Voicemeeter on the same computer: one entry, BRIDGE + VOICEMEETER");
    }
    {   // [routing] per-track outputs, mute, mono fold (an 8-ch stream = 4 stereo pairs)
        bridge::Stream s ("SP16-T01-04", "10.0.0.2", 8, 44100);
        s.outFirst.store (0);
        s.pairOut[1].store (10);                                    // track 2 -> outputs 11-12
        s.pairGain[2].store (0.0f);                                 // track 3 muted
        s.pairOut[3].store (14); s.pairMono[3].store (true);        // track 4 -> output 15, mono
        double phase = 0.0; uint32_t frame = 0;
        std::vector<std::vector<float>> o (16, std::vector<float> (256));
        float* out[16]; for (int c = 0; c < 16; ++c) out[c] = o[(size_t) c].data();
        float pk[16] {};
        for (int b = 0; b < 400; ++b)
        {
            for (int k = 0; k < 6; ++k) { auto p = packet (48, 8, frame++, phase, 0.06); bridge::PacketInfo pi; if (bridge::parse (p.data(), (int) p.size(), pi)) s.push (pi); }
            for (auto& v : o) std::fill (v.begin(), v.end(), 0.0f);
            s.pull (out, 16, 256, 48000.0, 10.0);
            if (b > 100) for (int c = 0; c < 16; ++c) for (float v : o[(size_t) c]) pk[c] = std::max (pk[c], std::abs (v));
        }
        const bool ok = pk[0] > 0.4f && pk[1] > 0.4f && pk[2] < 1e-6f && pk[3] < 1e-6f && pk[10] > 0.4f && pk[11] > 0.4f
                        && pk[4] < 1e-6f && pk[5] < 1e-6f && pk[6] < 1e-6f && pk[7] < 1e-6f && pk[14] > 0.4f && pk[15] < 1e-6f;
        char b[200]; std::snprintf (b, sizeof b, "routing: track 1 -> 1-2, track 2 -> 11-12, track 3 muted, track 4 mono -> 15 (peaks %.2f %.2f %.2f %.2f %.2f)", pk[0], pk[10], pk[4], pk[14], pk[15]);
        check (ok, b);
    }
    {   // [record] the take gets the raw input (44.1 kHz) and keeps its timeline through a gap
        struct Count final : bridge::Stream::RecSink { long frames = 0; float peak = 0; void write (const float* const* ch, int, int n) override { frames += n; for (int i = 0; i < n; ++i) peak = std::max (peak, std::abs (ch[0][i])); } } sink;
        bridge::Stream s ("SP16-MASTER", "10.0.0.2", 2, 44100);
        s.recNow = &sink;
        double phase = 0.0, sendAcc = 0.0; uint32_t frame = 0;
        std::vector<float> o0 (256), o1 (256); float* out[2] = { o0.data(), o1.data() };
        const int blocks = (int) (10.0 * 48000 / 256);
        for (int b = 0; b < blocks; ++b)
        {
            const bool gap = b > blocks / 2 && b < blocks / 2 + 60;       // ~0.3 s with no packets
            sendAcc += 256.0 * 44100.0 / 48000.0 / 48.0;                   // packets due this block at 44.1 kHz
            for (; sendAcc >= 1.0; sendAcc -= 1.0)
                if (! gap) { auto p = packet (48, 2, frame, phase, 0.06); std::memcpy (p.data() + 8, "SP16-MASTER\0\0\0\0\0", 16); bridge::PacketInfo pi; if (bridge::parse (p.data(), (int) p.size(), pi)) s.push (pi); ++frame; }
                else ++frame;
            s.pull (out, 2, 256, 48000.0, 10.0);
        }
        const double want = blocks * 256.0 * 44100.0 / 48000.0;
        char b[200]; std::snprintf (b, sizeof b, "record: %ld frames written for %.0f expected (44.1 kHz, gap kept as silence), peak %.2f", sink.frames, want, sink.peak);
        check (std::abs ((double) sink.frames - want) < 0.002 * want && sink.peak > 0.4f, b);
    }
    {   // [pick] lock to one SP-16: other senders are heard (for the list) but not played
        bridge::Receiver rx (16981);
        rx.setOnlyFrom ("10.9.9.9");
        juce::DatagramSocket tx (false); tx.bindToPort (0);
        double phase = 0.0;
        for (uint32_t f = 0; f < 20; ++f) { auto p = packet (48, 8, f, phase, 0.06); tx.write ("127.0.0.1", 16981, p.data(), (int) p.size()); juce::Thread::sleep (2); }
        juce::Thread::sleep (100);
        const bool heard = ! rx.senders().empty() && rx.senders()[0].first == "127.0.0.1", none = rx.streams().empty();
        rx.setOnlyFrom ("");
        for (uint32_t f = 20; f < 40; ++f) { auto p = packet (48, 8, f, phase, 0.06); tx.write ("127.0.0.1", 16981, p.data(), (int) p.size()); juce::Thread::sleep (2); }
        juce::Thread::sleep (100);
        check (heard && none && rx.streams().size() == 1, "pick: locked to another SP-16 = not played but listed; any SP-16 = played");
    }

    {   // [spante] alignment: tracks 9-16 start 3 packets late, the mixes 1 packet late; the same click on track 1, track 9
        // and the master must land on the same output sample (shared RTP timeline, flow 1 leads)
        auto tl = std::make_shared<bridge::SharedTimeline>();
        auto lead = std::make_shared<bridge::Stream> ("DRIFTOS-T01-08", "x", 8, 48000, true);
        auto up = std::make_shared<bridge::Stream> ("DRIFTOS-T09-16", "x", 8, 48000, true);
        auto mix = std::make_shared<bridge::Stream> ("DRIFTOS-MIXES", "x", 6, 48000, false);
        for (auto* s : { up.get(), mix.get() }) { s->leader = lead.get(); s->leaderHold = lead; }
        for (auto* s : { lead.get(), up.get(), mix.get() }) s->timeline = tl;
        lead->outFirst.store (2); up->outFirst.store (18); mix->outFirst.store (0); mix->pairOut[1].store (-1); mix->pairOut[2].store (-1);
        const uint32_t ts0 = 0xfffff000u, click = ts0 + 48 * 400 + 17;       // across the 32-bit wrap too
        std::vector<std::vector<float>> out (40, std::vector<float> (48));
        std::vector<float*> ptr (40);
        juce::int64 at[3] = { -1, -1, -1 }; juce::int64 frame = 0;
        double simT = 0.0; bridge::steerClock() = [&] { return simT; };      // 1 ms per packet / block
        for (int k = 0; k < 900; ++k)
        {
            simT += 0.001;
            const uint32_t ts = ts0 + 48u * (uint32_t) k;
            auto a = spantePacket (8, (uint16_t) k, ts, 1, click); lead->pushRtp (ts, a.data() + 12, 48);
            if (k >= 3) { auto b = spantePacket (8, (uint16_t) k, ts, 2, click); up->pushRtp (ts, b.data() + 12, 48); }
            if (k >= 1) { auto c = spantePacket (6, (uint16_t) k, ts, 3, click); mix->pushRtp (ts, c.data() + 12, 48); }
            for (int c = 0; c < 40; ++c) { std::fill (out[(size_t) c].begin(), out[(size_t) c].end(), 0.0f); ptr[(size_t) c] = out[(size_t) c].data(); }
            lead->pull (ptr.data(), 40, 48, 48000.0, 5.0); up->pull (ptr.data(), 40, 48, 48000.0, 5.0); mix->pull (ptr.data(), 40, 48, 48000.0, 5.0);
            const int chans[3] = { 2, 18, 0 };                             // track 1 (3-4), track 9 (19-20), master L (1)
            for (int i = 0; i < 3; ++i)
                for (int f = 0; f < 48 && at[i] < 0; ++f) if (std::abs (out[(size_t) chans[i]][(size_t) f]) > 0.4f) at[i] = frame + f;
            frame += 48;
        }
        const bool mono = out.size() > 3 && lead->pairs() == 8 && lead->chL (3) == 3 && lead->chR (3) == 3 && mix->pairs() == 3 && mix->chR (2) == 5;
        bridge::steerClock() = nullptr;
        juce::String b; b << "spante alignment: click on track 1 / track 9 / master at output samples " << at[0] << " / " << at[1] << " / " << at[2];
        check (at[0] > 0 && at[0] == at[1] && at[0] == at[2], b.toRawUTF8());
        check (mono, "spante layout: 8 mono tracks per track flow, the mixes as 3 stereo pairs");
    }
    {   // [spante] the real receiver: flows on 5004 / 5006 / 5008 from the picked unit; wrong SSRCs and other senders refused
        bridge::Receiver rx (16982);
        rx.setSpanteSource ("127.0.0.1");
        juce::DatagramSocket tx (false);
        const uint32_t ssrc = 0x2468ace1u;
        for (int k = 0; k < 60; ++k)
        {
            const uint32_t ts = 48u * (uint32_t) k;
            auto a = spantePacket (8, (uint16_t) k, ts, ssrc, 99999999u, 0.25f); tx.write ("127.0.0.1", 5004, a.data(), (int) a.size());
            auto b = spantePacket (8, (uint16_t) k, ts, ssrc ^ 0x80000000u, 99999999u, 0.25f); tx.write ("127.0.0.1", 5006, b.data(), (int) b.size());
            auto c = spantePacket (6, (uint16_t) k, ts, ssrc ^ 0x40000000u, 99999999u, 0.25f); tx.write ("127.0.0.1", 5008, c.data(), (int) c.size());
            auto bad = spantePacket (6, (uint16_t) k, ts, 0x11111111u, 99999999u, 0.9f); tx.write ("127.0.0.1", 5008, bad.data(), (int) bad.size());
            juce::Thread::sleep (1);
        }
        juce::Thread::sleep (100);
        int t1 = 0, t2 = 0, mx = 0; bool lead = false, noBad = true;
        for (auto& s : rx.streams())
        {
            if (s->name == "DRIFTOS-T01-08" && s->channels == 8 && s->mono && s->inRate == 48000) ++t1;
            if (s->name == "DRIFTOS-T09-16" && s->channels == 8 && s->leader != nullptr && s->leader->name == "DRIFTOS-T01-08") { ++t2; lead = true; }
            if (s->name == "DRIFTOS-MIXES" && s->channels == 6 && ! s->mono) { ++mx; noBad = s->takePeak (0) < 0.5f; }
        }
        check (t1 == 1 && t2 == 1 && mx == 1 && lead, "spante receiver: tracks 1-8, 9-16 (led by 1-8) and the mixes from the picked unit");
        check (noBad, "spante receiver: a packet with another session's SSRC is refused");
        rx.setSpanteSource ("");
        juce::Thread::sleep (20);
        int left = 0; for (auto& s : rx.streams()) if (bridge::isSpanteName (s->name)) ++left;
        check (left == 0, "spante receiver: unpicking the unit drops its streams");
    }
    {   // [spante] the 40-ch stereo layout (PT 97): 5004 / 5006 / 5010 / 5012 = tracks 1-4 / 5-8 / 9-12 / 13-16 as L/R
        // pairs, 5008 = master, FX return, phones, dry input; SSRC tags bit 31 / 30 / 29 / 31+29; then the unit falls
        // back to the mono layout (an older DriftOS) on a new SSRC
        bridge::Receiver rx (16983);
        rx.setSpanteSource ("127.0.0.1");
        juce::DatagramSocket tx (false);
        const uint32_t ssrc = 0x13579bdfu;
        const int ports[5] = { 5004, 5006, 5008, 5010, 5012 };
        const uint32_t tag[5] = { 0, 0x80000000u, 0x40000000u, 0x20000000u, 0xa0000000u };
        for (int k = 0; k < 60; ++k)
        {
            const uint32_t ts = 48u * (uint32_t) k;
            for (int f : { 2, 3, 4, 0, 1 })                                  // the sender's order: bus, 5010, 5012, 5004, 5006
            {
                auto a = spantePacket (8, (uint16_t) k, ts, ssrc ^ tag[f], 99999999u, 0.25f, 97);
                tx.write ("127.0.0.1", ports[f], a.data(), (int) a.size());
            }
            auto bad = spantePacket (8, (uint16_t) k, ts, ssrc ^ 0x80000000u, 99999999u, 0.9f, 97);   // 5006's tag on 5010
            tx.write ("127.0.0.1", 5010, bad.data(), (int) bad.size());
            auto mixed = spantePacket (8, (uint16_t) k, ts, ssrc ^ 0x80000000u, 99999999u, 0.9f, 96); // the other layout
            tx.write ("127.0.0.1", 5006, mixed.data(), (int) mixed.size());
            juce::Thread::sleep (1);
        }
        juce::Thread::sleep (100);
        const char* names[5] = { "DRIFTOS-T01-04", "DRIFTOS-T05-08", "DRIFTOS-MIXES", "DRIFTOS-T09-12", "DRIFTOS-T13-16" };
        int found = 0; bool led = true, stereoPairs = true, noBad = true;
        for (auto& s : rx.streams())
            for (int f = 0; f < 5; ++f)
                if (s->name == names[f])
                {
                    ++found;
                    stereoPairs = stereoPairs && s->channels == 8 && ! s->mono && s->pairs() == 4 && s->chR (3) == 7;
                    if (f != 0) led = led && s->leader != nullptr && s->leader->name == names[0];
                    if (f == 1 || f == 3) noBad = noBad && s->takePeak (0) < 0.5f;
                }
        check (found == 5 && led, (juce::String ("spante stereo: five flows (tracks 1-4, 5-8, 9-12, 13-16, mixes), all led by 5004 (found ") + juce::String (found) + (led ? ", led)" : ", NOT led)")).toRawUTF8());
        check (stereoPairs, "spante stereo: every flow is 4 stereo pairs (the mixes: master, FX return, phones, input)");
        check (noBad, "spante stereo: a wrong SSRC tag or a PT 96 packet in a PT 97 session is refused");
        for (int k = 60; k < 100; ++k)                                       // the unit restarts in the mono layout
        {
            const uint32_t ts = 48u * (uint32_t) k, s2 = 0x0badcafeu;
            auto a = spantePacket (8, (uint16_t) k, ts, s2, 99999999u, 0.25f); tx.write ("127.0.0.1", 5004, a.data(), (int) a.size());
            auto b = spantePacket (8, (uint16_t) k, ts, s2 ^ 0x80000000u, 99999999u, 0.25f); tx.write ("127.0.0.1", 5006, b.data(), (int) b.size());
            juce::Thread::sleep (1);
        }
        juce::Thread::sleep (100);
        juce::StringArray now; for (auto& s : rx.streams()) if (bridge::isSpanteName (s->name)) now.add (s->name);
        now.sort (false);
        check (now.joinIntoString (",") == "DRIFTOS-T01-08,DRIFTOS-T09-16", ("spante stereo -> mono: the old layout's streams go, the mono ones come (" + now.joinIntoString (",") + ")").toRawUTF8());
        for (int k = 100; k < 140; ++k)                                      // DriftNet 0.5.0's native layout: PT 98, 44.1 kHz
        {
            const uint32_t ts = 48u * (uint32_t) k, s3 = 0x5eed1234u;
            for (int f : { 2, 3, 4, 0, 1 }) { auto a = spantePacket (8, (uint16_t) k, ts, s3 ^ tag[f], 99999999u, 0.25f, 98); tx.write ("127.0.0.1", ports[f], a.data(), (int) a.size()); }
            juce::Thread::sleep (1);
        }
        juce::Thread::sleep (100);
        int native = 0; bool rate441 = true;
        for (auto& s : rx.streams()) if (bridge::isSpanteName (s->name)) { ++native; rate441 = rate441 && s->inRate == 44100 && s->channels == 8 && ! s->mono; }
        check (native == 5 && rate441, "spante native (PT 98): the five stereo flows at 44.1 kHz");
        rx.setSpanteSource ("");
    }
    {   // [spante] handshake against a fake DriftOS unit (its rules: DriftOS DriftNetDiscovery.h Subscription)
        bridge::SpanteControl ctl;
        juce::DatagramSocket unit (false);
        unit.bindToPort (0);
        const juce::String id = "0123456789abcdef", key = "fedcba9876543210";
        auto say = [&] (const juce::String& t) { const auto u = t.toStdString(); unit.write ("127.0.0.1", bridge::kSpanteControlPort, u.data(), (int) u.size()); };
        auto hear = [&] (int ms, int& fromPort) -> juce::String
        {
            char b[256]; juce::String ip;
            if (unit.waitUntilReady (true, ms) != 1) return {};
            const int n = unit.read (b, 255, false, ip, fromPort); if (n <= 0) return {};
            b[n] = 0; return juce::String (b);
        };
        say ("SPANTE1 SP16 " + id);
        juce::Thread::sleep (100);
        const bool listed = ctl.units().size() == 1 && ctl.units()[0].id == id;
        int fp = 0;
        const bool quiet = hear (300, fp).isEmpty();                        // nothing is selected without a pick
        ctl.choose ("127.0.0.1");
        const auto sel = hear (1500, fp);
        const bool fromCtl = fp == bridge::kSpanteControlPort;
        say ("SPANTE1 OFFER " + id + " " + key);
        juce::StringArray got;
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        while (juce::Time::getMillisecondCounterHiRes() - t0 < 1700) { const auto m = hear (100, fp); if (m.isNotEmpty()) got.add (m); }
        int plays = 0, buses = 0, stereo = 0, native = 0;
        for (auto& m : got) { if (m == "SPANTE1 PLAY " + key) ++plays; if (m == "SPANTE1 BUSES " + key) ++buses; if (m == "SPANTE1 STEREO " + key) ++stereo; if (m == "SPANTE1 NATIVE " + key) ++native; }
        ctl.choose ("");
        juce::String stop; for (int i = 0; i < 5 && stop != "SPANTE1 STOP " + key; ++i) stop = hear (200, fp);
        check (listed && quiet, "spante handshake: the unit is listed, and nothing is sent to it until it is picked");
        check (sel == "SPANTE1 SELECT " + id && fromCtl, "spante handshake: the pick sends SELECT from port 52167");
        check (plays >= 2 && buses >= 2 && stereo >= 2 && native >= 2, (juce::String ("spante handshake: OFFER -> BUSES + STEREO + NATIVE + PLAY, renewed (") + juce::String (plays) + " PLAY in 1.7 s)").toRawUTF8());
        check (stop == "SPANTE1 STOP " + key, "spante handshake: unpicking sends STOP with the key");
        ctl.choose ("127.0.0.1");
        say ("SPANTE1 SP16 " + id);
        hear (1500, fp);
        say ("SPANTE1 BUSY " + id);
        juce::Thread::sleep (100);
        check (ctl.getState() == bridge::SpanteControl::State::busy, "spante handshake: BUSY is reported (the unit streams elsewhere)");
        ctl.choose ("");
    }

    {   // [steer] the steering adds no audible pitch wobble (after SPante's clock_correction_adds_no_audible_modulation)
        if (std::getenv ("STEER_DEBUG")) std::printf ("   baseline 0 ppm steady: %.1f dB; 0 ppm bursts 8: %.1f dB\n", toneResidualDb (0.0, 1, 0.0), toneResidualDb (0.0, 8, 0.0));
        const double steady = toneResidualDb (250.0, 1, 0.0), bursty = toneResidualDb (250.0, 8, 0.0), jitter = toneResidualDb (250.0, 8, 2000.0);
        const double device = toneResidualDb (250.0, 8, 2000.0, 4, 20.0);
        char b[260];
        std::snprintf (b, sizeof b, "steering: a 10 kHz tone through the receiver, 250 ppm apart: residual %.1f dB steady, %.1f dB in bursts of 8, %.1f dB with 2 ms jitter, %.1f dB with the device taking 4 blocks at once too",
                       steady, bursty, jitter, device);
        check (steady < -70.0 && bursty < -70.0 && jitter < -60.0 && device < -60.0, b);
    }
    {   // [steer] a re-measured device rate a few Hz off is not passed on (it moved the pitch); a rate 0.5 % off is
        bridge::Receiver rx (16995);
        double simT = 0.0; rx.testClock = [&] { return simT; };
        double tgt = 10.0;
        double small = 0.0, big = 0.0;
        for (int k = 0; k < 4 * 375 * 12; ++k) { simT += 128.0 / 48010.0; tgt = 10.0; small = rx.playoutRate (128, 48000.0, tgt); }
        bridge::Receiver rx2 (16996);
        double simT2 = 0.0; rx2.testClock = [&] { return simT2; };
        for (int k = 0; k < 4 * 375 * 12; ++k) { simT2 += 128.0 / 48240.0; tgt = 10.0; big = rx2.playoutRate (128, 48000.0, tgt); }
        char b[160]; std::snprintf (b, sizeof b, "measured pace: a device 10 Hz off plays at %.0f (nominal), one 240 Hz off at %.0f (measured)", small, big);
        check (std::abs (small - 48000.0) < 0.5 && std::abs (big - 48240.0) < 20.0, b);
    }
    {   // [adaptive] the cushion grows on a pause the stream plays on from, and on a late packet; a sender that stops
        // doesn't count; it is bounded and kept for the session
        bridge::Receiver rx (16994);
        double simT = 0.0; rx.testClock = [&] { return simT; }; bridge::steerClock() = [&] { return simT; }; bridge::steerClock() = [&] { return simT; };
        auto s = std::make_shared<bridge::Stream> ("SP16-OUTS", "10.0.0.2", 8, 44100);
        rx.testAdd (s);
        double phase = 0.0, sendT = 0.0; uint32_t frame = 0;
        std::vector<float> o (128); float* out[8] {}; out[0] = o.data();
        auto runFor = [&] (double secs, double pauseEvery, double pauseLen)
        {
            const double end = simT + secs;
            while (simT < end)
            {
                simT += 128.0 / 48000.0;
                const bool paused = pauseEvery > 0 && std::fmod (simT, pauseEvery) < pauseLen;
                while (! paused && sendT <= simT)
                { auto p = packet (48, 8, frame, phase, 0.06); bridge::PacketInfo pi; if (bridge::parse (p.data(), (int) p.size(), pi)) s->push (pi); ++frame; sendT += 48.0 / 44100.0; }
                if (paused) sendT = std::max (sendT, simT - 0.2);                    // the network holds them back: they come in a burst
                std::fill (o.begin(), o.end(), 0.0f);
                rx.render (out, 8, 128, 48000.0, 5.0);
            }
        };
        runFor (5.0, 0.0, 0.0);
        const float start = rx.adaptiveMs();
        runFor (6.0, 1.5, 0.03);                                                    // a 30 ms network pause every 1.5 s
        const float afterPauses = rx.adaptiveMs();
        runFor (20.0, 1.5, 0.03);
        const float later = rx.adaptiveMs();
        { auto p = packet (48, 8, frame - 50, phase, 0.06); bridge::PacketInfo pi; bridge::parse (p.data(), (int) p.size(), pi); s->push (pi); }   // a late packet
        runFor (1.5, 0.0, 0.0);
        const float afterLate = rx.adaptiveMs();
        char b[200];
        std::snprintf (b, sizeof b, "adaptive cushion: %.0f ms at the start, %.0f after 30 ms pauses, %.0f later (pauses covered), %.0f after a late packet",
                       start, afterPauses, later, afterLate);
        check (start == 0.0f && afterPauses >= 2.0f && later <= (float) bridge::Receiver::kMaxExtraMs && afterLate > later - 0.5f && s->late.load() == 1, b);
        // the sender stops for 3 s: the stream runs dry but nothing follows: not an interruption
        const float beforeStop = rx.adaptiveMs();
        { const double end = simT + 3.0; while (simT < end) { simT += 128.0 / 48000.0; std::fill (o.begin(), o.end(), 0.0f); rx.render (out, 8, 128, 48000.0, 5.0); } }
        check (rx.adaptiveMs() == beforeStop, "adaptive cushion: a sender that stops does not raise it");
    }
    std::printf ("bridge_test: %s\n", fails ? (juce::String (fails) + " failed").toRawUTF8() : "all passed");
    return fails ? 1 : 0;
}
