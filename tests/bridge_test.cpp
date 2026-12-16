// EMBERLINE Bridge: the receiver core with a simulated SP-16 (VBAN 8 ch, 24-bit, 44.1 kHz) whose clock runs fast or
// slow against a 48 kHz device: the buffer settles at the target, no dropouts, the tone stays clean; packet loss.
#include <JuceHeader.h>
#include <cstdio>
#include <cmath>
#include "../Source/Receiver.h"
#include "vban_send.h"
#include "vban_find.h"   // a copy of EMBER16's SEND TO finder (juce/app/NetFind.h)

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

// [devclock] a device that says 48 kHz but really runs at realRate, pulling `block` frames per callback, `burst`
// callbacks back to back then a pause (1 = steady); 60 s; receive buffer 10 ms. The Bridge measures the real pace and
// the bursts: no dropouts after the start, the buffer stays put (no resyncs), the tone stays clean.
static void runDevice (double realRate, int block, int burst, const char* label)
{
    bridge::Receiver rx (16990);
    double simT = 0.0; rx.testClock = [&] { return simT; };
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
    std::printf ("bridge_test: %s\n", fails ? (juce::String (fails) + " failed").toRawUTF8() : "all passed");
    return fails ? 1 : 0;
}
