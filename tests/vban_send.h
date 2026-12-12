// [vban] NETWORK AUDIO: the SP-16's audio out of the ethernet port as VBAN streams (VB-Audio's free network audio
// protocol, received by Voicemeeter and other VBAN apps; spec: VBANProtocol_Specifications.pdf revision 13, "public and
// free, it can be implemented by any developers or companies", the PCM AUDIO protocol is in that free licence).
// A packet = a 28-byte header ("VBAN", SR index | sub protocol, samples - 1, channels - 1, data type | codec, a 16-char
// stream name, a 32-bit frame counter, little endian) + interleaved PCM, data <= 1436 bytes, <= 256 samples. UDP port
// 6980 by default. VBAN has no clock: the receiver follows the sender's rate (Voicemeeter resamples to its engine).
// Ours sends 24-bit PCM at 44.1 kHz (SR index 16) in streams of up to 8 channels (Voicemeeter's limit per stream):
//   OUTPUTS  one stream "SP16-OUTS": MAIN L, MAIN R, OUT 3 .. OUT 8 (what the rear jacks carry)
//   TRACKS   "SP16-MASTER" (2 ch) + "SP16-T01-04" .. "SP16-T13-16" (8 ch each: four tracks, L R L R ...),
//            each track post volume / pan / mute, pre master (as the RENDER AUDIO stems)
// The audio thread only copies samples into lock-free FIFOs (Tap::trackPiece / pushBlock, as rnd::Tap); a sender
// thread packs and sends, so the audio never waits on the network. A full FIFO drops (counted).
#pragma once
#include <JuceHeader.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <vector>
static inline void thread_role (const char*) {}
static inline void logLine (const juce::String& s) { std::fprintf (stderr, "%s\n", s.toRawUTF8()); }
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>

namespace vban
{
constexpr int kPort = 6980, kHeader = 28, kMaxData = 1436, kSrIndex44100 = 16, kInt24 = 0x02;
// the header (JUCE-free; tools/vban_test.cpp)
inline void header (uint8_t* p, int samples, int channels, const char* name, uint32_t frame)
{
    p[0] = 'V'; p[1] = 'B'; p[2] = 'A'; p[3] = 'N';
    p[4] = (uint8_t) kSrIndex44100;                  // sub protocol 0 = AUDIO
    p[5] = (uint8_t) (samples - 1);
    p[6] = (uint8_t) (channels - 1);
    p[7] = (uint8_t) kInt24;                         // codec 0 = PCM
    std::memset (p + 8, 0, 16);
    for (int i = 0; i < 16 && name[i]; ++i) p[8 + i] = (uint8_t) name[i];
    p[24] = (uint8_t) frame; p[25] = (uint8_t) (frame >> 8); p[26] = (uint8_t) (frame >> 16); p[27] = (uint8_t) (frame >> 24);
}
inline void put24 (uint8_t* p, float v)              // -1 .. 1 -> 24-bit little endian, clipped
{
    v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
    const int32_t s = (int32_t) std::lrint (v * 8388607.0f);
    p[0] = (uint8_t) s; p[1] = (uint8_t) (s >> 8); p[2] = (uint8_t) (s >> 16);
}
// samples per packet for a channel count: as many as fit (<= 256), a multiple of 16
inline int samplesPerPacket (int channels) { int n = kMaxData / (3 * channels); n = n > 256 ? 256 : n; return n - n % 16; }

enum Mode { Off = 0, Outputs = 1, Tracks = 2 };
inline const char* modeName (int m) { static const char* n[3] = { "OFF", "OUTPUTS 8CH", "TRACKS 16X2" }; return n[m < 0 || m > 2 ? 0 : m]; }
// this machine's IPv4 address on the wired port (eth0 on the unit, else the first non-loopback one), "" = none
inline juce::String localAddress()
{
    juce::String any;
    ifaddrs* list = nullptr;
    if (getifaddrs (&list) != 0) return {};
    for (auto* a = list; a != nullptr; a = a->ifa_next)
    {
        if (a->ifa_addr == nullptr || a->ifa_addr->sa_family != AF_INET || (a->ifa_flags & IFF_LOOPBACK)) continue;
        char b[INET_ADDRSTRLEN] {};
        inet_ntop (AF_INET, &reinterpret_cast<sockaddr_in*> (a->ifa_addr)->sin_addr, b, sizeof b);
        if (juce::String (a->ifa_name) == "eth0") { freeifaddrs (list); return b; }
        if (any.isEmpty()) any = b;
    }
    freeifaddrs (list);
    return any;
}

class Tap final : private juce::Thread
{
public:
    Tap (int mode, const juce::String& target, int port = kPort) : juce::Thread ("sp16 vban"), host (target), udpPort (port)
    {
        if (mode == Outputs) add ("SP16-OUTS", 8);
        else
        {
            add ("SP16-MASTER", 2);
            add ("SP16-T01-04", 8); add ("SP16-T05-08", 8); add ("SP16-T09-12", 8); add ("SP16-T13-16", 8);
        }
        tracksMode = mode == Tracks;
        socket = std::make_unique<juce::DatagramSocket> (true);           // broadcast allowed
        startThread();
        logLine ("vban: sending " + juce::String (mode == Outputs ? "OUTPUTS (SP16-OUTS, 8 ch)" : "TRACKS (SP16-MASTER + 4 x 8 ch)")
                 + " to " + host + ":" + juce::String (udpPort) + ", 44.1 kHz 24-bit");
    }
    ~Tap() override { open.store (false); stopThread (2000); }

    // audio thread: a track's piece of the block (post volume / pan / mute gain); L == nullptr = silence
    static constexpr int kBlock = 512;
    void trackPiece (int t, int at, const float* L, const float* R, int n, float g)
    {
        if (! tracksMode || t < 0 || t > 15 || at + n > kBlock) return;
        for (int i = 0; i < n; ++i) { tb[t][0][at + i] = L == nullptr ? 0.0f : L[i] * g; tb[t][1][at + i] = R == nullptr ? 0.0f : R[i] * g; }
    }
    // audio thread, after the block: the master (MAIN L / R) and OUT 3-8 (outs[0..5])
    void pushBlock (const float* L, const float* R, const float* const* outs, int nOuts, int n)
    {
        if (! open.load (std::memory_order_relaxed)) return;
        n = juce::jmin (n, kBlock);
        const float* ch[8];
        if (! tracksMode)
        {
            ch[0] = L; ch[1] = R;
            for (int c = 0; c < 6; ++c) ch[2 + c] = c < nOuts ? outs[c] : zeros;
            push (0, ch, n);
            return;
        }
        ch[0] = L; ch[1] = R;
        push (0, ch, n);
        for (int s = 0; s < 4; ++s)
        {
            for (int k = 0; k < 4; ++k) { ch[2 * k] = tb[s * 4 + k][0]; ch[2 * k + 1] = tb[s * 4 + k][1]; }
            push (1 + s, ch, n);
        }
    }
    std::atomic<int> dropped { 0 };
    juce::int64 packetsSent() const { return sent.load(); }
    int streams() const { return nst; }

private:
    struct Stream
    {
        char name[17] {};
        int ch = 0, nbs = 0;
        uint32_t frame = 0;
        std::vector<float> buf;                       // interleaved
        std::unique_ptr<juce::AbstractFifo> fifo;
    };
    static constexpr int kCap = 8192;                  // frames per stream (~186 ms)
    Stream st[5];
    int nst = 0;
    bool tracksMode = false;
    juce::String host;
    int udpPort;
    std::unique_ptr<juce::DatagramSocket> socket;
    std::atomic<bool> open { true };
    std::atomic<juce::int64> sent { 0 };
    float tb[16][2][kBlock] {};
    float zeros[kBlock] {};

    void add (const char* name, int ch)
    {
        auto& s = st[nst++];
        std::snprintf (s.name, sizeof s.name, "%s", name);
        s.ch = ch; s.nbs = samplesPerPacket (ch);
        s.buf.resize ((size_t) kCap * (size_t) ch);
        s.fifo = std::make_unique<juce::AbstractFifo> (kCap);
    }
    void push (int i, const float* const* ch, int n)   // audio thread
    {
        auto& s = st[i];
        int a, as, b, bs;
        s.fifo->prepareToWrite (n, a, as, b, bs);
        if (as + bs < n) { dropped.fetch_add (n, std::memory_order_relaxed); return; }
        int k = 0;
        for (int part = 0; part < 2; ++part)
        {
            const int at = part ? b : a, len = part ? bs : as;
            for (int j = 0; j < len; ++j, ++k)
                for (int c = 0; c < s.ch; ++c) s.buf[(size_t) (at + j) * (size_t) s.ch + (size_t) c] = ch[c][k];
        }
        s.fifo->finishedWrite (n);
    }
    void run() override
    {
        thread_role ("worker");
        uint8_t pkt[kHeader + kMaxData];
        while (! threadShouldExit())
        {
            for (int i = 0; i < nst; ++i)
            {
                auto& s = st[i];
                while (s.fifo->getNumReady() >= s.nbs)
                {
                    int a, as, b, bs;
                    s.fifo->prepareToRead (s.nbs, a, as, b, bs);
                    header (pkt, s.nbs, s.ch, s.name, s.frame++);
                    uint8_t* p = pkt + kHeader;
                    for (int part = 0; part < 2; ++part)
                    {
                        const int at = part ? b : a, len = part ? bs : as;
                        for (int j = 0; j < len; ++j)
                            for (int c = 0; c < s.ch; ++c, p += 3) put24 (p, s.buf[(size_t) (at + j) * (size_t) s.ch + (size_t) c]);
                    }
                    s.fifo->finishedRead (as + bs);
                    socket->write (host, udpPort, pkt, kHeader + s.nbs * s.ch * 3);
                    sent.fetch_add (1, std::memory_order_relaxed);
                }
            }
            wait (1);
        }
    }
};
}
