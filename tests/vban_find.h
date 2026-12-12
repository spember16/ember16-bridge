// [vban] NETWORK AUDIO > SEND TO: find the computers that can receive the SP-16, so the user picks one by name (the
// unit has no keyboard to type an address). It uses VBAN's own identification service (VBANProtocol_Specifications
// rev 13, "SERVICE" sub-protocol 0x60, PING0): a ping request goes to the subnet broadcast on UDP 6980 every 2 s and
// every VBAN app that answers (Voicemeeter, EMBER16 Bridge, other VBAN apps) is listed with its computer name.
// Layout of the PING0 reply payload (676 bytes): 7 x uint32, nVersion[4], GPS[8], USER_XY[8], Lang[8], reserved[8],
// reservedEx[64], DistantIP[32], port + reserved (2 x uint16), then DeviceName[64] @164, ManufacturerName[64] @228,
// ApplicationName[64] @292, HostName[64] @356, UserName[128] @420, UserComment[128] @548.
// UNVERIFIED against Voicemeeter itself (no Windows machine here); EMBER16 Bridge answers with the same layout.
#pragma once
#include <JuceHeader.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "vban_send.h"

namespace netfind
{
constexpr int kPing0Size = 676, kDevice = 164, kManufacturer = 228, kApplication = 292, kHost = 356;

// a ping request (28-byte header, function 0 = request, service 0 = identification, no payload)
inline int pingRequest (uint8_t* p, uint32_t frame)
{
    std::memset (p, 0, 28);
    p[0] = 'V'; p[1] = 'B'; p[2] = 'A'; p[3] = 'N';
    p[4] = 0x60;                                  // sub-protocol SERVICE
    p[5] = 0x00;                                  // function: ping request
    p[6] = 0x00;                                  // service: identification
    std::memcpy (p + 8, "VBAN Service", 12);
    p[24] = (uint8_t) frame; p[25] = (uint8_t) (frame >> 8); p[26] = (uint8_t) (frame >> 16); p[27] = (uint8_t) (frame >> 24);
    return 28;
}
inline bool isPingRequest (const uint8_t* p, int n) { return n >= 28 && std::memcmp (p, "VBAN", 4) == 0 && (p[4] & 0xe0) == 0x60 && p[5] == 0x00 && p[6] == 0x00; }
inline bool isPingReply (const uint8_t* p, int n) { return n >= 28 + kHost + 64 && std::memcmp (p, "VBAN", 4) == 0 && (p[4] & 0xe0) == 0x60 && (p[5] & 0x80) && p[6] == 0x00; }

inline std::string field (const uint8_t* p, int off, int len)
{
    std::string s ((const char*) p + off, (size_t) len);
    s = s.substr (0, s.find ('\0'));
    while (! s.empty() && (s.back() == ' ' || (unsigned char) s.back() < 32)) s.pop_back();
    return s;
}

// a ping reply (header + PING0) naming this app, for answering a request (the Bridge does this; tests too)
inline std::vector<uint8_t> pingReply (uint32_t frame, const std::string& device, const std::string& app, const std::string& host)
{
    std::vector<uint8_t> v ((size_t) (28 + kPing0Size), 0);
    pingRequest (v.data(), frame);
    v[5] = 0x80;                                  // function: reply
    uint8_t* q = v.data() + 28;
    auto put = [q] (int off, const std::string& s, int len) { std::memcpy (q + off, s.data(), std::min ((size_t) len - 1, s.size())); };
    put (kDevice, device, 64); put (kManufacturer, "EMBER16", 64); put (kApplication, app, 64); put (kHost, host, 64);
    return v;
}

struct Found { juce::String ip, host, apps; };   // apps: "VOICEMEETER", "BRIDGE", "VOICEMEETER + BRIDGE", ...

// short upper-case name for the list: the app's well-known name, else its first word
inline juce::String appLabel (const std::string& app, const std::string& device)
{
    const juce::String a (app.empty() ? device : app);
    if (a.containsIgnoreCase ("voicemeeter")) return "VOICEMEETER";
    if (a.containsIgnoreCase ("ember16 bridge") || a.containsIgnoreCase ("bridge")) return "BRIDGE";
    if (a.containsIgnoreCase ("vban")) return "VBAN";
    return a.upToFirstOccurrenceOf (" ", false, false).toUpperCase().substring (0, 12);
}

// background finder: runs while the UTILITY page is shown (start / stop), list() is the current result (UI thread)
class Finder final : private juce::Thread
{
public:
    Finder() : juce::Thread ("sp16 netfind") {}
    ~Finder() override { stop(); }
    void start()
    {
        if (isThreadRunning()) return;
        sock = std::make_unique<juce::DatagramSocket> (true);              // made / freed here, used by the thread only between
        if (! sock->bindToPort (0)) { logLine ("netfind: no socket"); sock.reset(); return; }
        startThread();
    }
    void stop() { if (sock == nullptr) return; signalThreadShouldExit(); sock->shutdown(); stopThread (1500); sock.reset(); }
    int version() const { return ver.load(); }
    std::vector<Found> list() const { const std::lock_guard<std::mutex> g (lock); return found; }

    // a reply from `ip` (also the test entry point)
    void add (const juce::String& ip, const uint8_t* p, int n)
    {
        if (! isPingReply (p, n) || ip == self) return;
        const uint8_t* q = p + 28;
        const auto host = juce::String (field (q, kHost, 64)).toUpperCase();
        const auto app = appLabel (field (q, kApplication, 64), field (q, kDevice, 64));
        const std::lock_guard<std::mutex> g (lock);
        for (auto& f : found)
            if (f.ip == ip)
            {
                if (! f.apps.contains (app)) { f.apps += " + " + app; ++ver; }
                if (f.host.isEmpty() && host.isNotEmpty()) { f.host = host; ++ver; }
                return;
            }
        found.push_back ({ ip, host, app });
        ++ver;
    }
    juce::String self;

private:
    std::unique_ptr<juce::DatagramSocket> sock;
    mutable std::mutex lock;
    std::vector<Found> found;
    std::atomic<int> ver { 0 };

    void run() override
    {
        thread_role ("worker");
        uint8_t buf[2048];
        uint32_t frame = 0;
        double last = -1e9;
        while (! threadShouldExit())
        {
            const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
            if (now - last >= 2.0)
            {
                last = now;
                self = vban::localAddress();
                const auto to = vban::subnetBroadcast();
                uint8_t rq[28];
                pingRequest (rq, frame++);
                if (to.isNotEmpty()) sock->write (to, vban::kPort, rq, 28);
            }
            if (sock->waitUntilReady (true, 200) != 1) continue;
            juce::String ip; int port = 0;
            const int n = sock->read (buf, (int) sizeof buf, false, ip, port);
            if (n > 0) add (ip, buf, n);
        }
    }
};
}
