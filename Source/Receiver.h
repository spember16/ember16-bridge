// EMBER16 Bridge: receives the SP-16's network audio (VBAN streams from EMBER16 > UTILITY > NETWORK AUDIO) and plays
// it on a computer's audio device with a small, steady delay.
// VBAN has no shared clock: the SP-16's crystal and the computer's audio device run at slightly different speeds (and
// usually at different rates, 44.1 vs 48 kHz). Each stream keeps a jitter buffer and is resampled continuously; a
// slow controller steers the resampling ratio so the buffer stays at the chosen latency (drift is absorbed without
// clicks). A missing packet (frame counter gap) becomes silence of its length; an empty buffer restarts after a refill.
// Packet format: VBAN spec revision 13 (28-byte header, PCM AUDIO). Licence: AGPL-3.0, as EMBER16.
#pragma once
#include <JuceHeader.h>
#include <atomic>
#include <mutex>
#include <vector>
#include <memory>

namespace bridge
{
constexpr int kVbanPort = 6980, kHeader = 28;
static const long kSrList[21] = { 6000, 12000, 24000, 48000, 96000, 192000, 384000, 8000, 16000, 32000, 64000, 128000,
                                  256000, 512000, 11025, 22050, 44100, 88200, 176400, 352800, 705600 };

struct PacketInfo { char name[17] {}; int rate = 0, samples = 0, channels = 0, type = 0; uint32_t frame = 0; const uint8_t* data = nullptr; };
// a VBAN PCM audio packet with 16 / 24-bit or float samples, else false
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

// one incoming stream: network thread push(), audio thread pull()
class Stream
{
public:
    Stream (const juce::String& n, const juce::String& ip, int ch, int rate) : name (n), from (ip), channels (ch), inRate (rate)
    {
        ring.assign ((size_t) kCap * (size_t) ch, 0.0f);
        fifo = std::make_unique<juce::AbstractFifo> (kCap);
        interp.resize ((size_t) ch);
        scratchIn.assign ((size_t) ch, std::vector<float> (kScratch));
    }
    const juce::String name, from;
    const int channels, inRate;
    std::atomic<int> outFirst { 0 };          // first output channel (0-based) this stream plays on
    std::atomic<bool> enabled { true };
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

    // network thread
    void push (const PacketInfo& p)
    {
        if (p.channels != channels || p.rate != inRate) return;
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
        packets.fetch_add (1);
        lastPacketMs.store (juce::Time::getMillisecondCounter());
    }

    // audio thread: n output frames at outRate into out[firstCh .. firstCh + channels) (added), target latency in ms
    void pull (float* const* out, int nOutCh, int n, double outRate, double targetMs)
    {
        if (! enabled.load() || n <= 0 || n > kMaxOut) return;
        // frames of input to keep buffered: the chosen latency, never under two device blocks + a packet
        const double target = juce::jmax (targetMs * 0.001 * inRate, 2.0 * n * inRate / outRate + 48.0);
        int ready = fifo->getNumReady();
        Stream* const lead = leader != nullptr && leader->live.load() ? leader : nullptr;
        if (! running && lead == nullptr && leader != nullptr && leader->alive()) return;   // wait for the leader to play
        if (! running)
        {
            if (lead != nullptr)
            {   // a follower starts at the leader's position: sample-aligned with it from the first block
                const juce::int64 want = lead->blockPos.load(), mine = writePos.load() - ready;
                if (want < mine || want - mine > ready - 64) return;    // not there yet / not enough queued: wait
                skip ((int) (want - mine)); ready -= (int) (want - mine); rpos = want;
            }
            else
            {   // (re)start once the buffer holds the target, skipping what piled up before (audio starts at the target)
                if (ready < (int) target) return;
                skip (ready - (int) target); ready = (int) target;
                rpos = writePos.load() - ready;
            }
            running = true; integ = 0.0; smooth = -1.0; for (auto& i : interp) i.reset();
            live.store (true);
        }
        else if (lead == nullptr && ready > (int) (3.0 * target) + 4096)
        {   // far too much (the computer stalled, or the latency was lowered): back to the target at once
            skip (ready - (int) target); ready = (int) target; integ = 0.0; smooth = -1.0; resyncs.fetch_add (1);
        }
        // the ratio: nominal (in / out rate) steered by the fill error (P + slow I), within +-0.5 %
        // the fill, smoothed over ~0.5 s: packets arrive in bursts, the steering follows the trend only
        const double k = 1.0 - std::exp (-(double) n / (0.5 * outRate));
        smooth = smooth < 0.0 ? (double) ready : smooth + k * ((double) ready - smooth);
        const double err = (smooth - target) / juce::jmax (1.0, target);
        integ = juce::jlimit (-2.0, 2.0, integ + err * n / outRate);
        double adj = juce::jlimit (-0.005, 0.005, 0.004 * err + 0.002 * integ);
        if (lead != nullptr)                                                 // follower: the leader's clock, plus a tiny
            adj = lead->adjShared.load()                                     // pull towards its position (sub-sample drift)
                  + juce::jlimit (-0.0002, 0.0002, 0.00002 * (double) (lead->blockPos.load() - rpos));
        adjShared.store (adj);
        blockPos.store (rpos);
        ratio = (double) inRate / outRate * (1.0 + adj);
        ratioPpm.store ((float) (adj * 1e6));
        fillMs.store ((float) (ready * 1000.0 / inRate));
        const int need = (int) std::ceil (ratio * n) + 8;
        if (ready < need) { running = false; live.store (false); underruns.fetch_add (1); return; }  // empty: silence, refill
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
        const int first = outFirst.load();
        for (int c = 0; c < channels; ++c)
        {
            float tmp[kMaxOut];
            used = interp[(size_t) c].process (ratio, scratchIn[(size_t) c].data(), tmp, n);
            const int oc = first + c;
            if (oc >= 0 && oc < nOutCh && out[oc] != nullptr) for (int i = 0; i < n; ++i) out[oc][i] += tmp[i];
        }
        fifo->finishedRead (juce::jlimit (0, as + bs, used));
        rpos += used; readPos.store (rpos);
    }

    // UI
    float takePeak (int c) { return peak[c & 15].exchange (0.0f); }
    std::atomic<int> lost { 0 }, overruns { 0 }, underruns { 0 }, packets { 0 }, resyncs { 0 };
    std::atomic<juce::uint32> lastPacketMs { 0 };
    std::atomic<float> fillMs { 0.0f }, ratioPpm { 0.0f };
    bool alive() const { return juce::Time::getMillisecondCounter() - lastPacketMs.load() < 1000; }

private:
    static constexpr int kCap = 65536, kMaxOut = 4096, kScratch = 16384;
    std::vector<float> ring;
    std::unique_ptr<juce::AbstractFifo> fifo;
    std::vector<juce::WindowedSincInterpolator> interp;
    std::vector<std::vector<float>> scratchIn;
    std::atomic<float> peak[16] {};
    bool havePrev = false; uint32_t prevFrame = 0;
    bool running = false;
    juce::int64 rpos = 0;
    std::atomic<juce::int64> writePos { 0 };
    double ratio = 1.0, integ = 0.0, smooth = -1.0;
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

// listens on the VBAN port and keeps one Stream per (sender, name); the audio side reads a snapshot
class Receiver final : private juce::Thread
{
public:
    explicit Receiver (int port = kVbanPort) : juce::Thread ("vban rx"), udpPort (port)
    {
        socket.setEnablePortReuse (true);
        bound = socket.bindToPort (udpPort);
        if (bound) startThread (juce::Thread::Priority::high);
    }
    ~Receiver() override { signalThreadShouldExit(); socket.shutdown(); stopThread (2000); }
    bool listening() const { return bound; }
    int port() const { return udpPort; }

    // only streams whose name starts with this (default "SP16-": EMBER16's streams); "" = all
    void setNameFilter (const juce::String& f) { const std::lock_guard<std::mutex> g (lock); filter = f; }

    std::vector<std::shared_ptr<Stream>> streams() const { const std::lock_guard<std::mutex> g (lock); return list; }

    // audio thread: every enabled stream into the device buffers (cleared by the caller)
    void render (float* const* out, int nOutCh, int n, double outRate, double targetMs)
    {
        {   // a new stream list is taken only when it changed (and the lock is free): no allocation per block
            std::unique_lock<std::mutex> g (lock, std::try_to_lock);
            if (g.owns_lock() && snapVersion != version) { snapshot = list; snapVersion = version; }
        }
        for (auto& s : snapshot) s->pull (out, nOutCh, n, outRate, targetMs);
    }

private:
    int udpPort;
    bool bound = false;
    juce::DatagramSocket socket { false };
    mutable std::mutex lock;
    std::vector<std::shared_ptr<Stream>> list, snapshot;
    int version = 0, snapVersion = -1;
    juce::String filter { "SP16-" };

    void run() override
    {
        uint8_t buf[2048];
        while (! threadShouldExit())
        {
            if (socket.waitUntilReady (true, 100) != 1) continue;
            juce::String ip; int port = 0;
            const int n = socket.read (buf, (int) sizeof buf, false, ip, port);
            PacketInfo p;
            if (n <= 0 || ! parse (buf, n, p)) continue;
            std::shared_ptr<Stream> s;
            {
                const std::lock_guard<std::mutex> g (lock);
                if (filter.isNotEmpty() && ! juce::String (p.name).startsWith (filter)) continue;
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
