// EMBERLINE Bridge: receives the SP-16's network audio (VBAN streams from EMBER16 > UTILITY > NETWORK AUDIO) and plays
// it on a computer's audio device with a small, steady delay.
// VBAN has no shared clock: the SP-16's crystal and the computer's audio device run at slightly different speeds (and
// usually at different rates, 44.1 vs 48 kHz). Each stream keeps a jitter buffer and is resampled continuously; a
// slow controller steers the resampling ratio so the buffer stays at the chosen latency (drift is absorbed without
// clicks). A missing packet (frame counter gap) becomes silence of its length; an empty buffer restarts after a refill.
// Packet format: VBAN spec revision 13 (28-byte header, PCM AUDIO). Licence: AGPL-3.0, as EMBER16.
#pragma once
#include "PolyphaseResampler.h"
#include <limits>
#include <functional>
#include <JuceHeader.h>
#include <functional>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>

namespace bridge
{
constexpr int kVbanPort = 6980, kHeader = 28;
static const long kSrList[21] = { 6000, 12000, 24000, 48000, 96000, 192000, 384000, 8000, 16000, 32000, 64000, 128000,
                                  256000, 512000, 11025, 22050, 44100, 88200, 176400, 352800, 705600 };

struct PacketInfo { char name[17] {}; int rate = 0, samples = 0, channels = 0, type = 0; uint32_t frame = 0; const uint8_t* data = nullptr; };
// a VBAN PCM audio packet with 16 / 24-bit or float samples, else false
// [steer] the time the receiver measures packet arrivals and device blocks against (seconds); tests replace it
inline std::function<double()>& steerClock() { static std::function<double()> f; return f; }
inline double steerNow() { auto& f = steerClock(); return f ? f() : juce::Time::getMillisecondCounterHiRes() * 0.001; }

inline bool parse (const uint8_t* p, int n, PacketInfo& out)
{
    if (n < kHeader || p[0] != 'V' || p[1] != 'B' || p[2] != 'A' || p[3] != 'N') return false;
    if ((p[4] & 0xe0) != 0 || (p[7] & 0xf0) != 0 || (p[7] & 0x08) != 0) return false;          // AUDIO, PCM, reserved bit 0
    const int sr = p[4] & 0x1f;
    if (sr >= 21) return false;
    out.rate = (int) kSrList[sr]; out.samples = p[5] + 1; out.channels = p[6] + 1; out.type = p[7] & 0x07;
    const int bytes = out.type == 1 ? 2 : out.type == 2 ? 3 : out.type == 4 ? 4 : 0;
    if (bytes == 0 || n != kHeader + out.samples * out.channels * bytes) return false;
    std::memcpy (out.name, p + 8, 16); out.name[16] = 0;
    out.frame = (uint32_t) p[24] | (uint32_t) p[25] << 8 | (uint32_t) p[26] << 16 | (uint32_t) p[27] << 24;
    out.data = p + kHeader;
    return true;
}
inline float sampleAt (const uint8_t* d, int type, int i)
{
    if (type == 1) { const int16_t v = (int16_t) (d[i * 2] | d[i * 2 + 1] << 8); return (float) v / 32768.0f; }
    if (type == 2) { int32_t v = d[i * 3] | d[i * 3 + 1] << 8 | d[i * 3 + 2] << 16; if (v & 0x800000) v -= 0x1000000; return (float) v / 8388608.0f; }
    float f; std::memcpy (&f, d + i * 4, 4); return f;
}

// VBAN SERVICE identification reply (spec rev 13: sub-protocol 0x60, function 0x80 = reply, service 0, PING0 payload
// of 676 bytes; DeviceName @164, ManufacturerName @228, ApplicationName @292, HostName @356 in the payload)
inline std::vector<uint8_t> pingReply (const uint8_t* request)
{
    std::vector<uint8_t> v (28 + 676, 0);
    std::memcpy (v.data(), request, 28);
    v[5] = 0x80;
    std::memcpy (v.data() + 8, "VBAN Service\0\0\0\0", 16);
    uint8_t* q = v.data() + 28;
    auto put = [q] (int off, const juce::String& t) { const auto u = t.toStdString(); std::memcpy (q + off, u.data(), std::min<size_t> (63, u.size())); };
    put (164, "EMBERLINE Bridge"); put (228, "EMBER16"); put (292, "EMBERLINE Bridge"); put (356, juce::SystemStats::getComputerName());
    return v;
}

// [aes67] what a SAP announcement's SDP says about a stream (EMBER16: s=SP16-..., L24, one group per stream)
struct SdpInfo { juce::String name, group; int port = 0, channels = 0, rate = 0; uint32_t ssrc = 0; };
inline bool parseSap (const uint8_t* p, int n, SdpInfo& out)
{
    if (n < 8 || (p[0] >> 5) != 1 || (p[0] & 0x04) != 0) return false;          // SAP v1, an announcement (not a deletion)
    int off = 8 + p[1] * 4;                                                       // + authentication
    if (off >= n) return false;
    const juce::String rest (juce::CharPointer_UTF8 ((const char*) p + off), (size_t) (n - off));
    juce::String sdpText = rest;
    if (rest.startsWith ("application/sdp")) sdpText = juce::String (juce::CharPointer_UTF8 ((const char*) p + off + 16), (size_t) juce::jmax (0, n - off - 16));
    if (! sdpText.startsWith ("v=0")) return false;
    for (auto line : juce::StringArray::fromLines (sdpText))
    {
        line = line.trim();
        if (line.startsWith ("s=")) out.name = line.substring (2);
        else if (line.startsWith ("o=")) out.ssrc = (uint32_t) juce::StringArray::fromTokens (line.substring (2), " ", "")[1].getLargeIntValue();
        else if (line.startsWith ("c=IN IP4 ")) out.group = line.substring (9).upToFirstOccurrenceOf ("/", false, false);
        else if (line.startsWith ("m=audio ")) out.port = line.substring (8).getIntValue();
        else if (line.startsWith ("a=rtpmap:"))
        {
            const auto f = line.fromFirstOccurrenceOf (" ", false, false);         // L24/44100/8
            if (! f.startsWithIgnoreCase ("L24/")) return false;
            const auto parts = juce::StringArray::fromTokens (f, "/", "");
            out.rate = parts[1].getIntValue(); out.channels = parts.size() > 2 ? parts[2].getIntValue() : 1;
        }
    }
    return out.name.isNotEmpty() && out.channels > 0 && out.rate > 0 && out.port > 0 && out.group.isNotEmpty();
}

// one incoming stream: network thread push(), audio thread pull()
// [spante] flows of one SPante session share one RTP time base: every flow's first packet is placed against it, so
// tracks 1-8, 9-16 and the mixes stay sample-aligned even when one flow's first packet arrives later
struct SharedTimeline { std::atomic<bool> set { false }; std::atomic<uint32_t> base { 0 }; };

class Stream
{
public:
    Stream (const juce::String& n, const juce::String& ip, int ch, int rate, bool monoTracks = false)
        : name (n), from (ip), channels (ch), inRate (rate), mono (monoTracks)
    {
        ring.assign ((size_t) kCap * (size_t) ch, 0.0f);
        fifo = std::make_unique<juce::AbstractFifo> (kCap);
        interp.resize ((size_t) ch);
        scratchIn.assign ((size_t) ch, std::vector<float> (kScratch));
        scratchOut.assign ((size_t) ch, std::vector<float> (kMaxOut));
        zeros.assign ((size_t) kScratch, 0.0f);
        for (int p = 0; p < kPairs; ++p) { pairOut[p].store (kFollow); pairMono[p].store (false); pairGain[p].store (1.0f); }
    }
    const juce::String name, from;
    const int channels, inRate;
    const bool mono;                          // [spante] every channel is its own (mono) track; else stereo pairs
    std::atomic<int> outFirst { 0 };          // first output channel (0-based) this stream plays on
    std::atomic<bool> enabled { true };
    // [routing] per stereo pair (one SP-16 track, or one output pair): the output channel its left side plays on
    // (-1 = not played, kFollow = outFirst + 2 x pair), mono = (L + R) / 2 onto that one output, gain = mute / solo (UI)
    static constexpr int kPairs = 8, kFollow = -1000;
    std::atomic<int> pairOut[kPairs];
    std::atomic<bool> pairMono[kPairs];
    std::atomic<float> pairGain[kPairs];
    int pairs() const { return juce::jmin (kPairs, mono ? channels : (channels + 1) / 2); }
    // the source channels of pad p: a stereo pair (L, R), a mono track (c, c), or a lone last channel of a stereo stream
    int chL (int p) const { return mono ? p : 2 * p; }
    int chR (int p) const { return mono ? p : juce::jmin (channels - 1, 2 * p + 1); }
    bool singleOut (int p) const { return ! mono && 2 * p + 1 >= channels; }   // only ever one output (no pair)
    std::shared_ptr<SharedTimeline> timeline; // [spante] set before the stream is visible
    int pairDest (int p) const { const int v = pairOut[p].load(); return v == kFollow ? outFirst.load() + 2 * p : v; }
    // [record] where this stream's take goes: the raw input samples (inRate, before resampling), so the files are the
    // SP-16's own audio. The receiver moves recPending to recNow at one block start for every stream (aligned takes).
    struct RecSink { virtual ~RecSink() = default; virtual void write (const float* const* ch, int numCh, int n) = 0; };
    std::atomic<RecSink*> recPending { nullptr };
    RecSink* recNow = nullptr;                // audio thread only
    // one clock per SP-16: the first stream from a sender leads (its fill steers the ratio); the others from that sender
    // use the leader's ratio and start at the leader's sample position, so every stream stays sample-aligned (stems
    // line up with each other and with the master). Positions are sender sample indexes: frame counter x packet size
    // (EMBER16 starts every stream's counter at 0 together).
    Stream* leader = nullptr;                 // set once, before the stream is visible to the audio thread
    std::shared_ptr<Stream> leaderHold;       // keeps the leader alive while this follower uses it
    std::atomic<juce::int64> readPos { 0 };   // sender sample index of the next frame the resampler reads
    std::atomic<juce::int64> blockPos { 0 };  // readPos at the start of this audio block (followers align to it)
    std::atomic<double> adjShared { 0.0 };    // this stream's steering (leaders publish it)
    std::atomic<bool> live { false };         // playing (not filling)
    // [group fill] leaders only: how far the latest-arriving follower's data trails this stream's (frames, peak-held).
    // EMBER16 sends the master after the tracks, so a leader steered on its own fill left the master short and it ran
    // dry (pops on the master only). The leader keeps its target on top of this, so the LAST stream has the target.
    std::atomic<int> groupLag { 0 };
    juce::int64 written() const { return writePos.load(); }   // sender sample index after the last frame received
    // [steer] the sender's steady schedule, from packet arrival times (network thread): each packet says "sample
    // writePos existed by now"; e = writePos - inRate * t, averaged over every packet (weighted by its samples, ~1 s
    // time constant). anchor + inRate * now is then the average buffer level as a smooth line, whatever the network's
    // bunching or jitter (after SPante's receiver, which steers on the audio in flight rather than the queue alone).
    std::atomic<double> arrivalAnchor { std::numeric_limits<double>::quiet_NaN() };
    void noteArrival (int samples)
    {
        const double t = steerNow(), e = (double) writePos.load() - (double) inRate * t;
        if (std::isnan (anchorMean) || std::abs (e - anchorMean) > (double) inRate * 0.5) anchorMean = e;   // first / a jump
        else anchorMean += (e - anchorMean) * (1.0 - std::exp (-(double) samples / (double) inRate));
        arrivalAnchor.store (anchorMean);
    }

    // network thread
    void push (const PacketInfo& p)
    {
        if (p.channels != channels || p.rate != inRate) return;
        if (havePrev && (int32_t) (p.frame - prevFrame) <= 0) { late.fetch_add (1); return; }   // [adaptive] late / duplicate
        if (havePrev && p.frame != prevFrame + 1)
        {
            const uint32_t gap = p.frame - prevFrame - 1;
            if (gap > 0 && gap < 64) { lost.fetch_add ((int) gap); writeSilence ((int) gap * p.samples); }   // a missing packet = its silence
        }
        havePrev = true; prevFrame = p.frame;
        int a, as, b, bs;
        fifo->prepareToWrite (p.samples, a, as, b, bs);
        if (as + bs < p.samples) { overruns.fetch_add (1); return; }
        int k = 0;
        for (int part = 0; part < 2; ++part)
        {
            const int at = part ? b : a, len = part ? bs : as;
            for (int j = 0; j < len; ++j, ++k)
                for (int c = 0; c < channels; ++c)
                {
                    const float v = sampleAt (p.data, p.type, k * channels + c);
                    ring[(size_t) (at + j) * (size_t) channels + (size_t) c] = v;
                    float pk = peak[c & 15].load (std::memory_order_relaxed);
                    if (std::abs (v) > pk) peak[c & 15].store (std::abs (v), std::memory_order_relaxed);
                }
        }
        fifo->finishedWrite (p.samples);
        writePos.store ((juce::int64) (p.frame + 1) * p.samples);           // after the samples are in
        noteArrival (p.samples);                                                // [steer]
        packets.fetch_add (1);
        lastPacketMs.store (juce::Time::getMillisecondCounter());
    }

    // [aes67] network thread: an RTP L24 packet (big endian), positioned by its 32-bit timestamp (= sample count)
    void pushRtp (uint32_t ts, const uint8_t* payload, int samples)
    {
        if (samples <= 0) return;
        if (! haveTs && timeline != nullptr)
        {   // [spante] the session's common origin: this flow's first sample lands at its true offset from it
            bool expected = false;
            if (timeline->set.compare_exchange_strong (expected, true)) timeline->base.store (ts);
            rtpPos = (juce::int64) (int32_t) (ts - timeline->base.load());
        }
        if (haveTs)
        {
            const int32_t d = (int32_t) (ts - nextTs);                      // wraps cleanly
            if (d > 0 && d < 1 << 16) { lost.fetch_add (1); writeSilence (d); rtpPos += d; }   // a missing packet = its silence
            else if (d < 0) { late.fetch_add (1); return; }                  // late / duplicate
            else if (d != 0) { rtpPos = 0; }                                 // a jump: start the count again
        }
        haveTs = true; nextTs = ts + (uint32_t) samples;
        int a, as, b, bs;
        fifo->prepareToWrite (samples, a, as, b, bs);
        if (as + bs < samples) { overruns.fetch_add (1); return; }
        int k = 0;
        for (int part = 0; part < 2; ++part)
        {
            const int at = part ? b : a, len = part ? bs : as;
            for (int j = 0; j < len; ++j, ++k)
                for (int c = 0; c < channels; ++c)
                {
                    const uint8_t* q = payload + (k * channels + c) * 3;
                    int32_t v = q[0] << 16 | q[1] << 8 | q[2]; if (v & 0x800000) v -= 0x1000000;
                    const float f = (float) v / 8388608.0f;
                    ring[(size_t) (at + j) * (size_t) channels + (size_t) c] = f;
                    if (std::abs (f) > peak[c & 15].load (std::memory_order_relaxed)) peak[c & 15].store (std::abs (f), std::memory_order_relaxed);
                }
        }
        fifo->finishedWrite (samples);
        rtpPos += samples;
        writePos.store (rtpPos);
        noteArrival (samples);                                                  // [steer]
        packets.fetch_add (1);
        lastPacketMs.store (juce::Time::getMillisecondCounter());
    }

    // audio thread: n output frames at outRate into out[firstCh .. firstCh + channels) (added), target latency in ms
    void pull (float* const* out, int nOutCh, int n, double outRate, double targetMs)
    {
        if (n <= 0 || n > kMaxOut) return;
        if (! enabled.load()) { recSilence (n, outRate); return; }
        // frames of input to keep buffered: the chosen latency, never under two device blocks + a packet
        const double target = juce::jmax (targetMs * 0.001 * inRate, 2.0 * n * inRate / outRate + 48.0);
        int ready = fifo->getNumReady();
        const int lag = leader == nullptr ? groupLag.load() : 0;            // [group fill]
        Stream* const lead = leader != nullptr && leader->live.load() ? leader : nullptr;
        if (! running && lead == nullptr && leader != nullptr && leader->alive()) { recSilence (n, outRate); return; }   // wait for the leader
        if (! running)
        {
            if (lead != nullptr)
            {   // a follower starts at the leader's position: sample-aligned with it from the first block
                const juce::int64 want = lead->blockPos.load(), mine = writePos.load() - ready;
                if (want < mine || want - mine > ready - 64) { recSilence (n, outRate); return; }    // not there yet: wait
                skip ((int) (want - mine)); ready -= (int) (want - mine); rpos = want;
            }
            else
            {   // (re)start once the buffer holds the target, skipping what piled up before (audio starts at the target)
                if (ready - lag < (int) target) { recSilence (n, outRate); return; }
                skip (ready - lag - (int) target); ready = (int) target + lag;
                rpos = writePos.load() - ready;
            }
            running = true; smoothA = smoothB = 0.0; steerFresh = true; for (auto& i : interp) i.reset();
            live.store (true);
        }
        else if (lead == nullptr && ready - lag > (int) (3.0 * target) + 4096)
        {   // far too much (the computer stalled, or the latency was lowered): back to the target at once
            skip (ready - lag - (int) target); ready = (int) target + lag; steerFresh = true; resyncs.fetch_add (1);
        }
        // [steer] the ratio: nominal (in / out rate) times (1 + correction). After SPante's receiver (hdslave,
        // 2026-12-15): the fill error is smoothed twice (~100 ms each), so packet bursts and uneven device blocks don't
        // reach the pitch; the normal correction stays within +-1000 ppm (real clocks differ by far less), a faster one
        // only while the error stays beyond 1.5 ms; and it moves at most 80 ppm per ms, so the pitch never steps.
        // (Was P + I on a 0.5 s smoothing within +-0.5 %: logged swings of +-2000..5000 ppm, a constant pitch wobble.)
        const double blockSec = (double) n / outRate, a1 = 1.0 - std::exp (-blockSec / 0.1);
        // the buffer on the sender's average schedule (a smooth line through the packets' arrivals) rather than the
        // queue at this instant, which jumps with every bunch of packets
        double errNow = ((double) (ready - lag) - target) * 1000.0 / inRate;
        // the reading side the same way: devices (and the EMBERLINE driver's 10 ms clock) take blocks in bunches, so
        // where the reader is at this instant jumps too. devAhead = how many output frames this device has taken
        // beyond its own average schedule (mean of taken - outRate * t, ~1 s); the read position is counted back by it.
        const double tNow = steerNow();
        {   // the device's schedule built step by step (its measured rate x the time since the last block), so a rate
            // [devclock] re-measures a few Hz differently only moves what comes after it (rate x the whole time since
            // the start made 1 Hz = a jump of one frame per second of running: unit 2026-12-16, +-9800 ppm and gaps)
            if (std::isnan (devSched)) { devSched = outTaken; devLastT = tNow; devOffset = 0.0; }
            else { devSched += outRate * juce::jlimit (0.0, 1.0, tNow - devLastT); devLastT = tNow; }
            const double eDev = outTaken - devSched;
            if (std::abs (eDev - devOffset) > outRate * 0.5) devOffset = eDev;           // a stall: start again from here
            else devOffset += (eDev - devOffset) * (1.0 - std::exp (-(double) n / outRate));
        }
        const double devAhead = (outTaken - devSched) - devOffset;
        outTaken += n;
        const double rposEff = (double) rpos - devAhead * (double) inRate / outRate;
        if (const double anchor = arrivalAnchor.load(); ! std::isnan (anchor))
        {   // trusted only while it agrees with the queue within 30 ms (a stalled thread, a machine that slept: the queue).
            // Its LEVEL is pinned to the queue's long-run average (30 s), so the target still means the average buffer;
            // only its moment-to-moment shape replaces the queue's jumps
            const double sched = (anchor + (double) inRate * tNow - rposEff - (double) lag - target) * 1000.0 / inRate;
            if (std::abs (sched - errNow) < 30.0)
            {
                schedOffset = steerFresh ? errNow - sched : schedOffset + ((errNow - sched) - schedOffset) * (1.0 - std::exp (-blockSec / 30.0));
                errNow = sched + schedOffset;
            }
        }
        // the error is sampled once per device block while packets come in bursts: the two beat against each other
        // (8.7 ms bursts vs 2.7 ms blocks = a ~30 Hz ripple the smoothing let through, +-25 ppm of wobble). A 100 ms
        // average of the samples (weighted by block time) removes the beat before the smoothing.
        if (steerFresh) { avgSum = 0.0; avgT = 0.0; avgHead = avgTail = 0; }
        avgQ[avgHead] = { errNow, blockSec }; avgHead = (avgHead + 1) % kAvgN;
        avgSum += errNow * blockSec; avgT += blockSec;
        while (avgT > 0.1 && avgTail != avgHead) { avgSum -= avgQ[avgTail].e * avgQ[avgTail].dt; avgT -= avgQ[avgTail].dt; avgTail = (avgTail + 1) % kAvgN; }
        const double errMs = avgT > 0.0 ? avgSum / avgT : errNow;
        if (steerFresh) { smoothA = smoothB = errMs; steerFresh = false; }
        smoothA += (errMs - smoothA) * a1;
        smoothB += (smoothA - smoothB) * a1;
        steerRaw.store ((float) errNow); steerAvg.store ((float) errMs); steerSmooth.store ((float) smoothB);   // [steer] diag
        const double normal = juce::jlimit (-0.001, 0.001, smoothB * 0.0007);
        const double excess = juce::jmax (0.0, std::abs (smoothA) - 1.5);
        const double desired = juce::jlimit (-0.0098, 0.0098, normal + (smoothA < 0 ? -excess : excess) * 0.0072);
        const double slew = (std::abs (smoothA) > 1.5 ? 0.00008 : 0.000004) * blockSec * 1000.0;   // 4 ppm per ms normally
        correction += juce::jlimit (-slew, slew, desired - correction);
        double adj = correction;
        if (lead != nullptr)                                                 // follower: the leader's clock, plus a tiny
            adj = lead->adjShared.load()                                     // pull towards its position (sub-sample drift)
                  + juce::jlimit (-0.0002, 0.0002, 0.00002 * (double) (lead->blockPos.load() - rpos));
        adjShared.store (adj);
        blockPos.store (rpos);
        ratio = (double) inRate / outRate * (1.0 + adj);
        ratioPpm.store ((float) (adj * 1e6));
        fillMs.store ((float) (ready * 1000.0 / inRate));
        const int need = (int) std::ceil (ratio * n) + 8;
        if (ready < need) { running = false; live.store (false); underruns.fetch_add (1); recSilence (n, outRate); return; }  // empty: refill
        int a, as, b, bs;
        fifo->prepareToRead (need, a, as, b, bs);
        for (int c = 0; c < channels; ++c)
        {
            auto& s = scratchIn[(size_t) c];
            int k = 0;
            for (int part = 0; part < 2; ++part)
            {
                const int at = part ? b : a, len = part ? bs : as;
                for (int j = 0; j < len; ++j, ++k) s[(size_t) k] = ring[(size_t) (at + j) * (size_t) channels + (size_t) c];
            }
        }
        int used = 0;
        for (int c = 0; c < channels; ++c) used = interp[(size_t) c].process (ratio, scratchIn[(size_t) c].data(), scratchOut[(size_t) c].data(), n);
        used = juce::jlimit (0, as + bs, used);
        if (recNow != nullptr && used > 0)
        {
            const float* rp[16];
            for (int c = 0; c < channels && c < 16; ++c) rp[c] = scratchIn[(size_t) c].data();
            recNow->write (rp, juce::jmin (channels, 16), used);
        }
        for (int p = 0; p < pairs(); ++p)
        {
            const float g = pairGain[p].load();
            const int d = pairDest (p), l = chL (p), r = chR (p);
            if (g <= 0.0f || d < 0) continue;
            const float* L = scratchOut[(size_t) l].data();
            const float* R = scratchOut[(size_t) r].data();
            if (pairMono[p].load() || singleOut (p))
            {   // one output: a stereo pair folded (L + R) / 2, or a single channel as it is
                const float k = l == r ? g : 0.5f * g;
                if (d < nOutCh && out[d] != nullptr) for (int i = 0; i < n; ++i) out[d][i] += k * (L[i] + (l == r ? 0.0f : R[i]));
            }
            else
            {
                if (d < nOutCh && out[d] != nullptr) for (int i = 0; i < n; ++i) out[d][i] += g * L[i];
                if (d + 1 < nOutCh && out[d + 1] != nullptr) for (int i = 0; i < n; ++i) out[d + 1][i] += g * R[i];
            }
        }
        fifo->finishedRead (used);
        rpos += used; readPos.store (rpos);
    }

    // UI
    float takePeak (int c) { return peak[c & 15].exchange (0.0f); }
    std::atomic<int> lost { 0 }, overruns { 0 }, underruns { 0 }, packets { 0 }, resyncs { 0 }, late { 0 };
    std::atomic<juce::uint32> lastPacketMs { 0 };
    std::atomic<float> fillMs { 0.0f }, ratioPpm { 0.0f };
    std::atomic<float> steerRaw { 0.0f }, steerAvg { 0.0f }, steerSmooth { 0.0f };   // [steer] diag: the error, ms
    bool alive() const { return juce::Time::getMillisecondCounter() - lastPacketMs.load() < 1000; }

private:
    static constexpr int kCap = 65536, kMaxOut = 4096, kScratch = 16384;
    std::vector<float> ring;
    std::unique_ptr<juce::AbstractFifo> fifo;
    // 48-tap polyphase windowed sinc (PolyphaseResampler.h): about -105 dB THD+N up to 20 kHz at ~2.6x the CPU of
    // 4-point Lagrange (JUCE's 200-point WindowedSinc cost ~22x more: 3 ms per block for 40 channels in a 32-bit host)
    std::vector<PolyphaseResampler> interp;
    std::vector<std::vector<float>> scratchIn, scratchOut;
    std::vector<float> zeros;
    double recFrac = 0.0;
    // [record] a block with no audio still advances the take (silence of the input frames it stands for), so every
    // file of a take keeps the same timeline
    void recSilence (int n, double outRate)
    {
        if (recNow == nullptr) return;
        recFrac += (double) n * inRate / outRate;
        const int k = juce::jmin ((int) recFrac, (int) zeros.size());
        recFrac -= k;
        if (k <= 0) return;
        const float* zp[16];
        for (int c = 0; c < 16; ++c) zp[c] = zeros.data();
        recNow->write (zp, juce::jmin (channels, 16), k);
    }
    std::atomic<float> peak[16] {};
    bool havePrev = false; uint32_t prevFrame = 0;
    bool running = false;
    juce::int64 rpos = 0;
    bool haveTs = false; uint32_t nextTs = 0; juce::int64 rtpPos = 0;   // [aes67]
    std::atomic<juce::int64> writePos { 0 };
    double ratio = 1.0, smoothA = 0.0, smoothB = 0.0, correction = 0.0;    // [steer]
    bool steerFresh = true;
    double anchorMean = std::numeric_limits<double>::quiet_NaN();                 // [steer] network thread
    double schedOffset = 0.0;                                                     // [steer] audio thread
    double outTaken = 0.0, devSched = std::numeric_limits<double>::quiet_NaN(), devLastT = 0.0, devOffset = 0.0;   // [steer] audio thread
    static constexpr int kAvgN = 1024;                                      // [steer] 100 ms of blocks (>= 0.1 ms each)
    struct AvgItem { double e = 0.0, dt = 0.0; };
    AvgItem avgQ[kAvgN];
    int avgHead = 0, avgTail = 0;
    double avgSum = 0.0, avgT = 0.0;
    void skip (int frames)
    {
        if (frames <= 0) return;
        int a, as, b, bs;
        fifo->prepareToRead (frames, a, as, b, bs);
        fifo->finishedRead (as + bs);
    }
    void writeSilence (int frames)
    {
        int a, as, b, bs;
        fifo->prepareToWrite (frames, a, as, b, bs);
        if (as + bs < frames) return;
        for (int part = 0; part < 2; ++part)
        {
            const int at = part ? b : a, len = part ? bs : as;
            std::fill (ring.begin() + (long) at * channels, ring.begin() + (long) (at + len) * channels, 0.0f);
        }
        fifo->finishedWrite (frames);
    }
};

// [spante] DriftOS's network audio (hdslave/SPante docs/link.md): L24 / 48 kHz, 1 ms (48-frame) packets, one flow per
// UDP port, every flow on one timestamp and sequence. Two layouts, told apart by the payload type (a session uses one on
// every flow): PT 96 = 16 mono tracks (+ the optional 6-ch mixes), PT 97 = 16 stereo tracks on four flows + 8-ch mixes
// with the dry input (40 ch; the Bridge asks for it with STEREO, an older unit just sends PT 96).
// ssrcXor: the flow's SSRC = the 5004 flow's SSRC ^ this. name nullptr = the port is not used in that layout.
struct SpanteFlow { int port; const char* name; int channels; bool mono; uint32_t ssrcXor; };
constexpr int kSpantePorts = 5, kSpantePtMono = 96, kSpantePtStereo = 97, kSpantePtNative = 98;   // 98 = stereo at 44.1 kHz (DriftNet 0.5.0)
constexpr SpanteFlow kSpanteMono[kSpantePorts] = {
    { 5004, "DRIFTOS-T01-08", 8, true, 0 },             // tracks 1-8 (leads: its first packet starts a session)
    { 5006, "DRIFTOS-T09-16", 8, true, 0x80000000u },   // tracks 9-16
    { 5008, "DRIFTOS-MIXES", 6, false, 0x40000000u },   // master L/R, FX return L/R, phones L/R (optional, BUSES)
    { 5010, nullptr, 0, false, 0 },
    { 5012, nullptr, 0, false, 0 },
};
constexpr SpanteFlow kSpanteStereo[kSpantePorts] = {
    { 5004, "DRIFTOS-T01-04", 8, false, 0 },            // tracks 1-4: L1 R1 .. L4 R4 (leads)
    { 5006, "DRIFTOS-T05-08", 8, false, 0x80000000u },  // tracks 5-8
    { 5008, "DRIFTOS-MIXES", 8, false, 0x40000000u },   // master, FX return, phones, dry input (each L/R)
    { 5010, "DRIFTOS-T09-12", 8, false, 0x20000000u },  // tracks 9-12
    { 5012, "DRIFTOS-T13-16", 8, false, 0xa0000000u },  // tracks 13-16
};
inline const SpanteFlow* spanteLayout (int pt) { return pt == kSpantePtStereo || pt == kSpantePtNative ? kSpanteStereo : kSpanteMono; }
inline int spanteRate (int pt) { return pt == kSpantePtNative ? 44100 : 48000; }   // the RTP clock: 48 kHz, or the engine's own 44.1
constexpr int kSpanteRate = 48000, kSpanteFrames = 48;
inline bool isSpanteName (const juce::String& n) { return n.startsWith ("DRIFTOS-"); }

// listens on the VBAN port and keeps one Stream per (sender, name); the audio side reads a snapshot
class Receiver final : private juce::Thread
{
public:
    explicit Receiver (int port = kVbanPort, int rtpPort = 5004, int sapPort = 9875)
        : juce::Thread ("vban rx"), udpPort (port), rtp (*this, rtpPort, false), sap (*this, sapPort, true)
    {
        socket.setEnablePortReuse (true);
        bound = socket.bindToPort (udpPort);
        if (bound) startThread (juce::Thread::Priority::high);
        rtp.start(); sap.start();
    }
    ~Receiver() override
    {
        rtp.stop(); sap.stop();
        for (auto& l : spanteRx) l->stop();
        signalThreadShouldExit(); socket.shutdown(); stopThread (2000);
    }

    // [spante] UI thread: take DriftOS audio from this address ("" = none). The media ports are bound here, before the
    // handshake asks the unit to send. Changing the unit drops the old session's streams.
    void setSpanteSource (const juce::String& ip)
    {
        if (ip.isNotEmpty() && spanteRx.empty())
            for (int k = 1; k < kSpantePorts; ++k)
            {
                spanteRx.push_back (std::make_unique<Listener> (*this, kSpanteMono[k].port, false, k));
                spanteRx.back()->start();
            }
        const std::lock_guard<std::mutex> g (lock);
        if (ip == spanteIp) return;
        spanteIp = ip;
        dropSpanteLocked();
    }
    // the DriftOS media ports that could not be bound (another app has them), for a notice
    juce::String spantePortsBusy() const
    {
        juce::StringArray b;
        if (! rtp.bound) b.add (juce::String (kSpanteMono[0].port));
        for (auto& l : spanteRx) if (! l->bound) b.add (juce::String (l->port));
        return b.joinIntoString (", ");
    }
    bool rtpListening() const { return rtp.bound; }
    bool listening() const { return bound; }
    int port() const { return udpPort; }

    // only streams whose name starts with this (default "SP16-": EMBER16's streams); "" = all
    void setNameFilter (const juce::String& f) { const std::lock_guard<std::mutex> g (lock); filter = f; }

    std::vector<std::shared_ptr<Stream>> streams() const { const std::lock_guard<std::mutex> g (lock); return list; }

    // [pick] only this sender's streams ("" = every SP-16); streams from others are dropped from the list
    void setOnlyFrom (const juce::String& ip)
    {
        const std::lock_guard<std::mutex> g (lock);
        onlyFrom = ip;
        if (ip.isEmpty()) return;
        const auto before = list.size();
        list.erase (std::remove_if (list.begin(), list.end(), [&] (const std::shared_ptr<Stream>& x) { return x->from != ip; }), list.end());
        if (list.size() != before) ++version;
    }
    juce::String getOnlyFrom() const { const std::lock_guard<std::mutex> g (lock); return onlyFrom; }
    // every sender heard (ip, last packet time in ms), for the picker
    std::vector<std::pair<juce::String, juce::uint32>> senders() const
    {
        const std::lock_guard<std::mutex> g (lock);
        return { seen.begin(), seen.end() };
    }

    // [record] UI thread: give each stream its recPending sink first, then ask; recording() turns true / false once
    // the audio thread has switched every stream at one block start
    void requestRecord (bool on) { recRequest.store (on); }
    bool recording() const { return recActive.load(); }

    // [devclock] the device's REAL pace, measured against the computer clock: virtual devices (VB-Matrix's VASIO,
    // loopbacks) can run off their stated rate or hand over audio in uneven bursts. The playout uses the measured rate
    // (steering then only trims the rest) and keeps at least the measured burst in reserve, so neither overfills nor
    // runs dry. Tests set testClock (seconds) to drive simulated time.
    std::function<double()> testClock;
    void testAdd (std::shared_ptr<Stream> s) { const std::lock_guard<std::mutex> g (lock); list.push_back (std::move (s)); ++version; }   // tests
    std::atomic<double> devRateNow { 0.0 }, devBurstMs { 0.0 }, devMaxGapMs { 0.0 }, devCallbacksPerSec { 0.0 };
    std::atomic<int> devBlock { 0 };

    // [devclock] audio thread (and tests): the rate to play out at (the device's measured pace) and the latency target
    // raised to cover the device's bursts
    double playoutRate (int n, double outRate, double& targetMs)
    {
        const double measured = deviceClock (n, outRate);
        // [steer] the measured pace only for a device that is really off (VB-Matrix's VASIO: 44.6 kHz for 48000): a
        // real clock within 0.2 % is the steering's job, and the re-measured value (47993..48012 Hz every few seconds on
        // a normal card) fed straight into the ratio moved the pitch each time
        const double effRate = std::abs (measured / outRate - 1.0) > 0.002 ? measured : outRate;
        // the bursts: the largest seen, falling back by 1 ms per 10 s (it moved 6.7 <-> 10.6 ms every few seconds,
        // and the target with it, which the steering then chased)
        const double burstMs = devBurstMs.load (std::memory_order_relaxed);
        const double blockSec = (double) n / outRate;
        burstHeld = burstMs > burstHeld ? burstMs : juce::jmax (burstMs, burstHeld - 0.1 * blockSec);
        if (burstHeld > 0.0) targetMs = juce::jmax (targetMs, burstHeld + 1000.0 * n / effRate + 2.0);
        return effRate;
    }
    double burstHeld = 0.0;                                                      // audio thread

    // audio thread: every enabled stream into the device buffers (cleared by the caller)
    void render (float* const* out, int nOutCh, int n, double outRate, double targetMs)
    {
        outRate = playoutRate (n, outRate, targetMs);
        {   // a new stream list is taken only when it changed (and the lock is free): no allocation per block
            std::unique_lock<std::mutex> g (lock, std::try_to_lock);
            if (g.owns_lock() && snapVersion != version)
            {
                for (auto& s : list) if (std::find (snapshot.begin(), snapshot.end(), s) == snapshot.end()) s->recNow = nullptr;
                snapshot = list; snapVersion = version;
            }
        }
        const bool want = recRequest.load();
        if (want != recLocal)
        {   // one block start for every stream: the take's files share a timeline
            for (auto& s : snapshot) s->recNow = want ? s->recPending.load() : nullptr;
            recLocal = want; recActive.store (want);
        }
        // [group fill] each leader learns how far its slowest live follower trails it (peak hold, ~1 frame per block decay)
        for (auto& s : snapshot)
        {
            if (s->leader != nullptr) continue;
            juce::int64 worst = 0;
            const juce::int64 mine = s->written();
            const double mineA = s->arrivalAnchor.load();
            for (auto& f : snapshot)
                if (f->leader == s.get() && f->enabled.load() && f->alive())
                {   // [steer] from the streams' smooth arrival schedules when both have one (the packets that happen to be
                    // in at this instant made the lag jump with every arrival order, and the steering with it)
                    const double fA = f->arrivalAnchor.load();
                    const juce::int64 d = ! std::isnan (mineA) && ! std::isnan (fA) && s->inRate == f->inRate
                                            ? (juce::int64) std::llround (mineA - fA) : mine - f->written();
                    worst = juce::jmax (worst, d);
                }
            const int now = (int) juce::jlimit ((juce::int64) 0, (juce::int64) (s->inRate / 5), worst);
            const int held = s->groupLag.load();
            s->groupLag.store (now >= held ? now : juce::jmax (now, held - 1));
        }
        targetMs += adaptiveExtra();                                                // [adaptive]
        for (auto& s : snapshot) s->pull (out, nOutCh, n, outRate, targetMs);
    }

    // [adaptive] the cushion grows by itself (after SPante's receiver, hdslave 2026-12-15): the chosen receive time is
    // where it STARTS; a stream that runs dry and then plays on (the network paused: a longer cushion would have
    // covered it) adds 2 ms, a packet that arrives after its place was played adds 1 ms, at most once a second and at
    // most kMaxExtraMs in all. It is kept while the SP-16 sends (audio never skips ahead to shrink it), and forgotten
    // 5 s after everything has gone quiet. A sender that just stops is not an interruption: no packets follow.
    float adaptiveMs() const { return extraMs.load(); }
    static constexpr double kMaxExtraMs = 30.0;

private:
    std::atomic<float> extraMs { 0.0f };
    double extra = 0.0, lastAliveAt = 0.0, nextIncreaseAt = 0.0, pendingSince = 0.0;
    int seenUnder = 0, seenLate = 0;
    juce::int64 pendingPackets = 0;
    bool pending = false;
    double adaptiveExtra()                                                          // audio thread
    {
        const double now = testClock ? testClock() * 1000.0 : juce::Time::getMillisecondCounterHiRes();
        int under = 0, lateN = 0;
        juce::int64 pk = 0;
        bool anyAlive = false;
        for (auto& s : snapshot)
        {
            if (! s->enabled.load()) continue;
            under += s->underruns.load(); lateN += s->late.load(); pk += s->packets.load();
            anyAlive = anyAlive || s->alive();
        }
        if (! anyAlive)
        {
            if (now - lastAliveAt > 5000.0) { extra = 0.0; pending = false; }
            seenUnder = under; seenLate = lateN;
            extraMs.store ((float) extra);
            return extra;
        }
        lastAliveAt = now;
        bool interrupted = false;
        int step = 1;
        if (under != seenUnder) { seenUnder = under; pending = true; pendingSince = now; pendingPackets = pk; }
        if (pending)
        {
            if (pk >= pendingPackets + 4) { interrupted = true; step = 2; pending = false; }   // it played on: a real gap
            else if (now - pendingSince > 250.0) pending = false;                          // it stopped: not one
        }
        if (lateN != seenLate) { seenLate = lateN; interrupted = true; }
        if (interrupted && now >= nextIncreaseAt && extra < kMaxExtraMs)
        {
            extra = juce::jmin (kMaxExtraMs, extra + step);
            nextIncreaseAt = now + 1000.0;
        }
        extraMs.store ((float) extra);
        return extra;
    }

    // [aes67] SAP listener (239.255.255.255:9875): announcements become known streams (by SSRC); RTP listener (5004):
    // joins each announced group and feeds the packets in. Unicast RTP to this computer works without joining.
    std::map<uint32_t, SdpInfo> known;                                            // under `lock`
    struct Listener final : juce::Thread
    {
        Listener (Receiver& r, int p, bool isSap, int spanteFlow = -1)
            : juce::Thread (isSap ? "sap rx" : "rtp rx"), owner (r), port (p), sapMode (isSap), flow (spanteFlow) {}
        Receiver& owner; const int port; const bool sapMode; const int flow; bool bound = false;
        juce::DatagramSocket sock { false };
        void start()
        {
            sock.setEnablePortReuse (true);
            bound = sock.bindToPort (port);
            if (bound && sapMode) sock.joinMulticast ("239.255.255.255");
            if (bound) startThread (juce::Thread::Priority::high);
        }
        void stop() { signalThreadShouldExit(); sock.shutdown(); stopThread (2000); }
        void run() override
        {
            uint8_t buf[2048];
            while (! threadShouldExit())
            {
                if (sock.waitUntilReady (true, 100) != 1) continue;
                juce::String ip; int from = 0;
                const int n = sock.read (buf, (int) sizeof buf, false, ip, from);
                if (n <= 0) continue;
                if (sapMode) owner.onSap (buf, n);
                else if (flow > 0) owner.onSpante (flow, buf, n, ip);
                else owner.onRtp (buf, n, ip);
            }
        }
    };
    void onSap (const uint8_t* p, int n)
    {
        SdpInfo info;
        if (! parseSap (p, n, info)) return;
        const std::lock_guard<std::mutex> g (lock);
        if (filter.isNotEmpty() && ! info.name.startsWith (filter)) return;
        const bool isNew = known.find (info.ssrc) == known.end();
        known[info.ssrc] = info;
        if (isNew && info.group.startsWith ("2")) rtp.sock.joinMulticast (info.group);   // 224-239: multicast
    }
    void onRtp (const uint8_t* p, int n, const juce::String& ip)
    {
        const int pt = n >= 2 ? p[1] & 0x7f : 0;                                 // 96; 97 = SPante's stereo layout only
        if (n < 12 || (p[0] >> 6) != 2 || (pt != 96 && pt != kSpantePtStereo && pt != kSpantePtNative)) return;
        const int cc = p[0] & 0x0f, ext = (p[0] >> 4) & 1;
        int off = 12 + cc * 4;
        if (ext && off + 4 <= n) off += 4 + 4 * (p[off + 2] << 8 | p[off + 3]);
        const uint32_t ts = (uint32_t) p[4] << 24 | (uint32_t) p[5] << 16 | (uint32_t) p[6] << 8 | p[7];
        const uint32_t ssrc = (uint32_t) p[8] << 24 | (uint32_t) p[9] << 16 | (uint32_t) p[10] << 8 | p[11];
        std::shared_ptr<Stream> s;
        {
            const std::lock_guard<std::mutex> g (lock);
            const auto it = known.find (ssrc);
            if (it == known.end())
            {   // not announced: from the selected DriftOS unit it is SPante's first flow (5004), else ignored
                if (spanteIp.isNotEmpty() && ip == spanteIp) { onSpanteLocked (0, p, n, ip); }
                return;
            }
            if (pt != 96) return;
            seen[ip] = juce::Time::getMillisecondCounter();
            if (onlyFrom.isNotEmpty() && ip != onlyFrom) return;
            const auto& info = it->second;
            if ((n - off) % (3 * info.channels) != 0) return;
            const juce::String key = "RTP " + info.name;
            for (auto& x : list) if (x->name == info.name && x->from == ip) s = x;
            if (s == nullptr || s->channels != info.channels || s->inRate != info.rate)
            {
                int first = 0;
                for (auto& x : list) if (x != s) first = juce::jmax (first, x->outFirst.load() + x->channels);
                auto ns = std::make_shared<Stream> (info.name, ip, info.channels, info.rate);
                for (auto& x : list) if (x != s && x->from == ip && x->leader == nullptr) { ns->leader = x.get(); ns->leaderHold = x; break; }
                ns->outFirst.store (s != nullptr ? s->outFirst.load() : first);
                if (s != nullptr) std::replace (list.begin(), list.end(), s, ns); else list.push_back (ns);
                ++version;
                s = ns;
            }
        }
        s->pushRtp (ts, p + off, (n - off) / (3 * s->channels));
    }
    // [devclock] audio thread state
    double dcNominal = 0.0, dcT0 = -1.0, dcFrames = 0.0, dcRate = 0.0, dcLast = -1.0, dcBurst = 0.0;
    double dcCbT0 = -1.0, dcMaxGap = 0.0; int dcCb = 0;
    static constexpr int kDcPts = 8192;                                   // callbacks per window kept (4 s at 2 kHz)
    double dcT[kDcPts] {}, dcF[kDcPts] {}; int dcN = 0;
    double deviceClock (int n, double nominal)
    {
        const double now = testClock ? testClock() : juce::Time::getMillisecondCounterHiRes() * 0.001;
        if (dcT0 < 0.0 || std::abs (nominal - dcNominal) > 0.5 || (dcLast >= 0.0 && now - dcLast > 1.0))
        {   // new device / rate, or the audio stopped for a while: measure again from here
            dcNominal = nominal; dcT0 = now; dcFrames = 0.0; dcRate = nominal; dcN = 0; dcBurst = 0.0;
            dcCbT0 = now; dcMaxGap = 0.0; dcCb = 0; dcLast = now;
            devRateNow.store (nominal); devBurstMs.store (0.0); devBlock.store (n);
            return nominal;
        }
        dcMaxGap = juce::jmax (dcMaxGap, now - dcLast); dcLast = now; ++dcCb;
        // each callback: when it came and how many frames had been taken before it (this one is due now)
        const double el = now - dcT0;
        if (dcN < kDcPts) { dcT[dcN] = el; dcF[dcN] = dcFrames; ++dcN; }
        dcFrames += n;
        if (el >= 4.0)
        {   // a 4 s window: its average pace (blended); its burst = peak-to-peak of (frames taken - window pace x time),
            // the larger of this and half the last window's
            const double r = dcFrames / el;
            if (r > nominal * 0.85 && r < nominal * 1.15) dcRate = dcRate == nominal ? r : 0.7 * dcRate + 0.3 * r;
            double lo = 0.0, hi = 0.0;
            for (int i = 0; i < dcN; ++i) { const double a = dcF[i] + n - dcT[i] * r; lo = i ? juce::jmin (lo, a) : a; hi = i ? juce::jmax (hi, a) : a; }
            dcBurst = juce::jmax (hi - lo, 0.5 * dcBurst);
            devRateNow.store (dcRate); devBurstMs.store (1000.0 * dcBurst / dcRate);
            devMaxGapMs.store (1000.0 * dcMaxGap); devCallbacksPerSec.store (dcCb / (now - dcCbT0)); devBlock.store (n);
            dcT0 = now; dcFrames = 0.0; dcN = 0; dcCbT0 = now; dcMaxGap = 0.0; dcCb = 0;
        }
        return dcRate;
    }
    Listener rtp, sap;
    // [spante] under `lock`: the selected unit, the session (flow 1's SSRC) and its common timeline
    std::vector<std::unique_ptr<Listener>> spanteRx;
    juce::String spanteIp;
    bool spanteOn = false; uint32_t spanteSsrc = 0; int spantePt = kSpantePtMono;
    std::shared_ptr<SharedTimeline> spanteTimeline;
    void dropSpanteLocked()
    {
        const auto before = list.size();
        list.erase (std::remove_if (list.begin(), list.end(), [] (const std::shared_ptr<Stream>& x) { return isSpanteName (x->name); }), list.end());
        if (list.size() != before) ++version;
        spanteOn = false; spanteTimeline.reset();
    }
    void onSpante (int flow, const uint8_t* p, int n, const juce::String& ip)
    {
        const std::lock_guard<std::mutex> g (lock);
        onSpanteLocked (flow, p, n, ip);
    }
    void onSpanteLocked (int flow, const uint8_t* p, int n, const juce::String& ip)
    {
        const int pt = p[1] & 0x7f;
        if (ip != spanteIp || n < 12 || (p[0] >> 6) != 2 || (pt != kSpantePtMono && pt != kSpantePtStereo && pt != kSpantePtNative)) return;
        const int cc = p[0] & 0x0f, ext = (p[0] >> 4) & 1;
        int off = 12 + cc * 4;
        if (ext && off + 4 <= n) off += 4 + 4 * (p[off + 2] << 8 | p[off + 3]);
        if (off >= n) return;
        const int bytes = n - off;
        const uint32_t ts = (uint32_t) p[4] << 24 | (uint32_t) p[5] << 16 | (uint32_t) p[6] << 8 | p[7];
        const uint32_t ssrc = (uint32_t) p[8] << 24 | (uint32_t) p[9] << 16 | (uint32_t) p[10] << 8 | p[11];
        seen[ip] = juce::Time::getMillisecondCounter();
        if (onlyFrom.isNotEmpty() && ip != onlyFrom) return;
        if (flow == 0)
        {
            if (! spanteOn || ssrc != spanteSsrc || pt != spantePt)
            {   // a new session (first packet, or the unit restarted the stream / changed layout): every flow starts
                // again on a new timeline
                dropSpanteLocked();
                spanteOn = true; spanteSsrc = ssrc; spantePt = pt; spanteTimeline = std::make_shared<SharedTimeline>();
            }
        }
        else if (! spanteOn || pt != spantePt) return;                           // flow 1 leads: wait for it
        const auto* layout = spanteLayout (spantePt);
        const auto& def = layout[flow];
        if (def.name == nullptr) return;                                         // not a port of this layout
        if (flow != 0 && ssrc != (spanteSsrc ^ def.ssrcXor)) return;            // another session's packet
        int ch = def.channels;
        if (bytes % (3 * ch) != 0)
        {   // a layout we do not know: 48-frame packets tell the channel count
            if (bytes % (3 * kSpanteFrames) != 0) return;
            ch = bytes / (3 * kSpanteFrames);
        }
        std::shared_ptr<Stream> s, lead;
        for (auto& x : list)
        {
            if (x->name == def.name) s = x;
            if (x->name == layout[0].name) lead = x;
        }
        if (s == nullptr || s->channels != ch)
        {
            auto ns = std::make_shared<Stream> (def.name, ip, ch, spanteRate (spantePt), def.mono && ch > 0);
            ns->timeline = spanteTimeline;
            if (flow != 0 && lead != nullptr) { ns->leader = lead.get(); ns->leaderHold = lead; }   // one clock: flow 1's
            int first = 0;
            for (auto& x : list) if (x != s) first = juce::jmax (first, x->outFirst.load() + 2 * x->pairs());
            ns->outFirst.store (s != nullptr ? s->outFirst.load() : first);
            if (s != nullptr) std::replace (list.begin(), list.end(), s, ns); else list.push_back (ns);
            ++version;
            s = ns;
        }
        s->pushRtp (ts, p + off, bytes / (3 * s->channels));
    }
    int udpPort;
    bool bound = false;
    juce::DatagramSocket socket { false };
    mutable std::mutex lock;
    std::vector<std::shared_ptr<Stream>> list, snapshot;
    int version = 0, snapVersion = -1;
    juce::String filter { "SP16-" };
    juce::String onlyFrom;                                                        // under `lock`
    std::map<juce::String, juce::uint32> seen;                                    // under `lock`
    std::atomic<bool> recRequest { false }, recActive { false };
    bool recLocal = false;                                                        // audio thread

    void run() override
    {
        uint8_t buf[2048];
        while (! threadShouldExit())
        {
            if (socket.waitUntilReady (true, 100) != 1) continue;
            juce::String ip; int port = 0;
            const int n = socket.read (buf, (int) sizeof buf, false, ip, port);
            if (n >= 28 && std::memcmp (buf, "VBAN", 4) == 0 && (buf[4] & 0xe0) == 0x60 && buf[5] == 0 && buf[6] == 0)
            {   // VBAN identification ping (EMBER16 UTILITY > SEND TO lists who answers): reply with our name
                const auto r = pingReply (buf);
                socket.write (ip, port, r.data(), (int) r.size());
                continue;
            }
            PacketInfo p;
            if (n <= 0 || ! parse (buf, n, p)) continue;
            std::shared_ptr<Stream> s;
            {
                const std::lock_guard<std::mutex> g (lock);
                if (filter.isNotEmpty() && ! juce::String (p.name).startsWith (filter)) continue;
                seen[ip] = juce::Time::getMillisecondCounter();
                if (onlyFrom.isNotEmpty() && ip != onlyFrom) continue;
                for (auto& x : list) if (x->name == p.name && x->from == ip) s = x;
                if (s == nullptr || s->channels != p.channels || s->inRate != p.rate)
                {
                    int first = 0;
                    for (auto& x : list) if (x != s) first = juce::jmax (first, x->outFirst.load() + x->channels);
                    auto ns = std::make_shared<Stream> (juce::String (p.name), ip, p.channels, p.rate);
                    for (auto& x : list) if (x != s && x->from == ip && x->leader == nullptr) { ns->leader = x.get(); ns->leaderHold = x; break; }   // one clock per sender
                    ns->outFirst.store (s != nullptr ? s->outFirst.load() : first);   // new streams lay out side by side
                    if (s != nullptr) std::replace (list.begin(), list.end(), s, ns); else list.push_back (ns);
                    ++version;
                    s = ns;
                }
            }
            s->push (p);
        }
    }
};
}
