// EMBERLINE Bridge: [spante] finding and starting a DriftOS SP-16's network audio (hdslave's SPante, docs/link.md;
// DriftOS src/app/DriftNetDiscovery.h, DriftNet mac/Discovery.swift). ASCII datagrams, no line ending:
//   unit  -> broadcast :52167   SPANTE1 SP16 <id>            once per second while free (paused during a take)
//   Mac   -> unit               SPANTE1 SELECT <id>          only on the user's pick (it reserves the unit)
//   unit  -> Mac                SPANTE1 OFFER <id> <key>     (held 2 s) or SPANTE1 BUSY <id> (someone else has it)
//   Mac   -> unit               SPANTE1 BUSES <key>          ask for the mixes flow too (optional, before PLAY)
//   Mac   -> unit               SPANTE1 STEREO <key>         ask for the 40-ch stereo layout (optional; an older unit
//                                                            ignores it and sends 16 mono tracks: the payload type says)
//   Mac   -> unit               SPANTE1 NATIVE <key>         accept that layout at the engine's own 44.1 kHz (PT 98, no
//                                                            conversion on the unit; DriftNet 0.5.0). Sent with STEREO.
//   Mac   -> unit               SPANTE1 PLAY <key>           start, then renew (we renew every 0.7 s; 4 s without = stop)
//   Mac   -> unit               SPANTE1 STOP <key>           release
// The unit only answers datagrams sent FROM port 52167, so this socket is bound to it (DriftNet on the same computer
// holds the same port: then this one cannot listen, and says so). Ids and keys are 16 lowercase hex digits.
// The unit sends the audio to the address that selected it (UDP 5004-5012: Receiver.h kSpanteMono / kSpanteStereo).
#pragma once
#include <JuceHeader.h>
#include <mutex>
#include <vector>

namespace bridge
{
constexpr int kSpanteControlPort = 52167;

struct SpanteUnit
{
    juce::String id, ip; int port = 0; juce::uint32 lastMs = 0;
    bool operator== (const SpanteUnit& o) const { return id == o.id && ip == o.ip && port == o.port; }
};

class SpanteControl final : private juce::Thread
{
public:
    enum class State { idle, selecting, playing, busy };

    SpanteControl() : juce::Thread ("spante control")
    {
        bound = sock.bindToPort (kSpanteControlPort);
        if (bound) startThread (juce::Thread::Priority::normal);
    }
    ~SpanteControl() override { choose ({}); signalThreadShouldExit(); sock.shutdown(); stopThread (2000); }

    bool listening() const { return bound; }

    // DriftOS units heard in the last 4 s (plus the chosen one), for the picker
    std::vector<SpanteUnit> units() const
    {
        const std::lock_guard<std::mutex> g (lock);
        return heard;
    }
    // UI thread: start receiving from this unit (an explicit pick), or stop ("" ip): STOP goes to the old one
    void choose (const juce::String& ip, bool wantMixes = true)
    {
        const std::lock_guard<std::mutex> g (lock);
        if (ip == chosenIp && ip.isNotEmpty()) { mixes = wantMixes; return; }
        if (target.ip.isNotEmpty() && key.isNotEmpty()) send (target, "SPANTE1 STOP " + key);
        chosenIp = ip; mixes = wantMixes; key = {}; target = {}; nextSendMs = 0; state = State::idle;
        for (auto& u : heard) if (u.ip == ip) { target = u; state = State::selecting; }
    }
    juce::String chosen() const { const std::lock_guard<std::mutex> g (lock); return chosenIp; }
    State getState() const { const std::lock_guard<std::mutex> g (lock); return state; }

    // tests: the key granted by the unit ("" until OFFER)
    juce::String currentKey() const { const std::lock_guard<std::mutex> g (lock); return key; }

private:
    juce::DatagramSocket sock { true };       // broadcasts arrive on it; it only ever sends unicast
    bool bound = false;
    mutable std::mutex lock;
    std::vector<SpanteUnit> heard;
    juce::String chosenIp, key;
    SpanteUnit target;
    bool mixes = true;
    State state = State::idle;
    juce::uint32 nextSendMs = 0;

    static bool token (const juce::String& t)
    {
        return t.length() == 16 && t.containsOnly ("0123456789abcdef");
    }
    void send (const SpanteUnit& u, const juce::String& text)
    {
        const auto t = text.toStdString();
        sock.write (u.ip, u.port, t.data(), (int) t.size());
    }

    void run() override
    {
        char buf[256];
        while (! threadShouldExit())
        {
            if (sock.waitUntilReady (true, 50) == 1)
            {
                juce::String ip; int port = 0;
                const int n = sock.read (buf, (int) sizeof buf - 1, false, ip, port);
                if (n > 0 && port > 0) { buf[n] = 0; onMessage (juce::String (juce::CharPointer_UTF8 (buf)), ip, port); }
            }
            tick();
        }
    }

    void onMessage (const juce::String& text, const juce::String& ip, int port)
    {
        const auto parts = juce::StringArray::fromTokens (text, " ", "");
        if (parts.size() < 3 || parts[0] != "SPANTE1" || ! token (parts[2])) return;
        const juce::uint32 now = juce::Time::getMillisecondCounter();
        const std::lock_guard<std::mutex> g (lock);
        SpanteUnit u { parts[2], ip, port, now };
        if (parts[1] == "SP16" && parts.size() == 3)
        {
            bool found = false;
            for (auto& h : heard) if (h == u) { h.lastMs = now; found = true; }
            if (! found && heard.size() < 32) heard.push_back (u);
            if (chosenIp.isNotEmpty() && ip == chosenIp)
            {
                if (target.ip.isEmpty() || state == State::busy || ! (target == u))
                {   // the chosen address appeared (or came back after a reboot: a new id): select it
                    target = u; key = {}; state = State::selecting; nextSendMs = 0;
                }
                else if (key.isNotEmpty())
                {   // it announces again while we hold a key: the link broke; ask again for this exact unit
                    key = {}; state = State::selecting; nextSendMs = 0;
                }
            }
            return;
        }
        if (! (target == u) || key.isNotEmpty()) return;
        if (parts[1] == "OFFER" && parts.size() == 4 && token (parts[3])) { key = parts[3]; state = State::playing; nextSendMs = 0; }
        else if (parts[1] == "BUSY" && parts.size() == 3) state = State::busy;          // keep listening: it may free up
    }

    void tick()
    {
        const juce::uint32 now = juce::Time::getMillisecondCounter();
        const std::lock_guard<std::mutex> g (lock);
        heard.erase (std::remove_if (heard.begin(), heard.end(), [&] (const SpanteUnit& h)
                     { return now - h.lastMs > 4000 && ! (h == target); }), heard.end());
        if (target.ip.isEmpty() || now < nextSendMs) return;
        if (state == State::busy) { nextSendMs = now + 2000; send (target, "SPANTE1 SELECT " + target.id); return; }
        if (key.isNotEmpty())
        {
            if (mixes) send (target, "SPANTE1 BUSES " + key);
            send (target, "SPANTE1 STEREO " + key);
            send (target, "SPANTE1 NATIVE " + key);
            send (target, "SPANTE1 PLAY " + key);
        }
        else send (target, "SPANTE1 SELECT " + target.id);
        nextSendMs = now + 700;
    }
};
}
