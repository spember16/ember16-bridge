// Ableton Push 2 -> EMBER16 over the network ("Home (b)", docs/PUSH2_MAPPING.md section 5 in sp16-app): Push stays on
// this computer under Live. Press User on Push: Live puts Push in User mode, Push's reply reaches the Bridge on the User
// port, and from then on everything Push sends goes to EMBER16 and EMBER16's LEDs (and display frames, when the Bridge
// holds Push's display) come back. Press User again: Live takes Push back; the Bridge says BYE and gives Live back the
// palette entries and aftertouch mode EMBER16 changed.
//
// Live setup: Preferences > Link / Tempo / MIDI: Push 2 as the control surface as usual; the "Push 2 User Port" input
// and output with Track / Sync / Remote all OFF (then Live releases the port to the Bridge).
// "Push without Live" (standalone): the Bridge puts Push in User mode itself at start and holds it there.
//
// Push's display: the Bridge takes it at the flip to EMBER16 when no other app has it. Live keeps it while it runs (the
// status says so) and the Bridge tries again every 2 s while EMBER16 has Push, so it shows EMBER16 once Live quits or
// Push is plugged in; the HELLO that follows tells EMBER16 the display is there. Never while Live has Push.
//
// Threads: MIDI-in callback (Push -> EMBER16, immediate), one network thread (EMBER16 -> Push, heartbeats, display).
#pragma once
#include <JuceHeader.h>
#include <atomic>
#include <mutex>
#include "PushDisplayUsb.h"
#include "PushUsbSelect.h"
#include "PushWire.h"

namespace push2
{
class Forward final : private juce::Thread, private juce::MidiInputCallback
{
public:
    Forward() : juce::Thread ("push2 forward") {}
    ~Forward() override { stop(); }

    // ip "" = broadcast on the LAN until an EMBER16 answers READY (then that unit only)
    void start (const juce::String& ip, bool standaloneMode)
    {
        stop();
        { std::lock_guard<std::mutex> l (mx); target = ip; locked = ip.isNotEmpty(); displayErr = "off"; }
        standalone = standaloneMode;
        sock = std::make_unique<juce::DatagramSocket> (true);
        sock->bindToPort (0);
        openPorts();
        startThread();
        if (standalone && out != nullptr) sendToPush (Session::setMidiMode (true));
    }
    void stop()
    {
        if (in != nullptr) { in->stop(); in.reset(); }
        if (isThreadRunning()) { signalThreadShouldExit(); stopThread (1000); }
        if (sock != nullptr && sessionOwner() == Session::Owner::Ember) bye();
        out.reset();
        display.close();
        sock.reset();
    }
    bool running() const { return sock != nullptr; }
    juce::String status() const
    {
        if (in == nullptr || out == nullptr) return "Push 2: no User port found";
        std::lock_guard<std::mutex> l (mx);
        const juce::String d = displayErr.isEmpty() ? juce::String (" . display")
                             : displayErr == "off" ? juce::String (" . display: off")
                             : " . display: " + displayErr + ", trying again";
        if (session.owner == Session::Owner::Live) return "Push 2: in Live (press User for EMBER16)";
        const bool ready = juce::Time::getMillisecondCounterHiRes() - readyAt.load() < 12000.0;
        return juce::String ("Push 2 -> ") + (ready ? "EMBER16 " + peer : "waiting for EMBER16 ...") + d;
    }
private:
    Session::Owner sessionOwner() const { std::lock_guard<std::mutex> l (mx); return session.owner; }
    void openPorts()
    {
        for (auto& d : juce::MidiInput::getAvailableDevices())
            if (isPushUserPort (d.name.toStdString())) { in = juce::MidiInput::openDevice (d.identifier, this); break; }
        for (auto& d : juce::MidiOutput::getAvailableDevices())
            if (isPushUserPort (d.name.toStdString())) { out = juce::MidiOutput::openDevice (d.identifier); break; }
        if (in != nullptr) in->start();
    }
    // Push -> here (MIDI thread)
    void handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& m) override
    {
        const uint8_t* p = m.getRawData();
        const int n = m.getRawDataSize();
        Session::Owner o; bool flipped;
        {
            std::lock_guard<std::mutex> l (mx);
            session.fromPush (p, n);
            o = session.owner; flipped = session.flipped;
        }
        if (flipped) pendingFlip.store (o == Session::Owner::Ember ? 1 : 2);      // handled on the network thread
        else if (o == Session::Owner::Ember)
        {
            if (standalone && n == 3 && (p[0] & 0xf0) == 0xb0 && p[1] == 59) return;   // User: no Live to flip to
            send (kStreamIn, p, n);
        }
    }
    void takeover()
    {
        sendToPush (Session::getAftertouchMode());                   // saved for the flip back
        retry.reset();
        openDisplay();
        haveFrame = false;
        hello();
    }
    // network thread only; false: displayErr says why, the next try waits DisplayRetry::kIntervalMs
    bool openDisplay()
    {
        const bool ok = display.open();
        { std::lock_guard<std::mutex> l (mx); displayErr = ok ? juce::String() : juce::String (display.error()); }
        if (! ok) retry.failed (juce::Time::getMillisecondCounterHiRes());
        return ok;
    }
    void bye()
    {
        haveFrame = false;
        send (kStreamCtl, (const uint8_t*) "BYE", 3);
        std::vector<uint8_t> back;
        { std::lock_guard<std::mutex> l (mx); back = session.restoreMessages(); }
        sendToPush (back);
        display.close();
    }
    void hello()
    {
        juce::String msg = "HELLO 1 " + juce::String (JUCE_APPLICATION_VERSION_STRING).replace (" ", "_") + " 0 1 " + (display.isOpen() ? "1" : "0");
        send (kStreamCtl, (const uint8_t*) msg.toRawUTF8(), (int) msg.getNumBytesAsUTF8());
        lastHello = juce::Time::getMillisecondCounterHiRes();
    }
    void send (const char* stream, const uint8_t* p, int n)
    {
        if (sock == nullptr) return;
        uint8_t pkt[kVbanHeader + kVbanMaxData];
        const int len = packet (pkt, stream, frame.fetch_add (1), p, n);
        juce::String to;
        { std::lock_guard<std::mutex> l (mx); to = locked ? target : juce::String ("255.255.255.255"); }
        if (len > 0) sock->write (to, kPort, pkt, len);
    }
    void sendToPush (const std::vector<uint8_t>& bytes)
    {
        if (out == nullptr || bytes.empty()) return;
        Splitter sp;
        sp.feed (bytes.data(), (int) bytes.size(), [&] (const uint8_t* m, int n) { out->sendMessageNow (juce::MidiMessage (m, n)); });
    }
    // EMBER16 -> Push, heartbeats, display keepalive
    void run() override
    {
        uint8_t buf[2048];
        double lastHeld = 0;
        while (! threadShouldExit())
        {
            if (const int f = pendingFlip.exchange (0); f == 1) takeover(); else if (f == 2) bye();
            if (sock->waitUntilReady (true, 50) == 1)
            {
                juce::String from; int port = 0;
                const int n = sock->read (buf, (int) sizeof buf, false, from, port);
                if (n > 0) packetIn (buf, n, from);
            }
            const double now = juce::Time::getMillisecondCounterHiRes();
            if (sessionOwner() != Session::Owner::Ember) continue;
            if (now - lastHeld >= 100.0)
            {
                uint8_t h[kHeldBytes];
                { std::lock_guard<std::mutex> l (mx); session.held (h); }
                send (kStreamCtl, h, kHeldBytes);
                lastHeld = now;
            }
            if (! display.isOpen() && retry.due (now) && openDisplay())          // Live quit / Push plugged in
            {
                hello();                                                         // display 1: EMBER16 sends frames
                if (haveFrame) showFrame();
            }
            if (now - lastHello >= 5000.0) hello();
            if (display.isOpen() && haveFrame && now - lastShown >= 1000.0) showFrame();   // Push blanks after 2 s
        }
    }
    void packetIn (const uint8_t* buf, int n, const juce::String& from)
    {
        const uint8_t* d; int len;
        const Stream s = parse (buf, n, d, len);
        {
            std::lock_guard<std::mutex> l (mx);
            if (s == Stream::Unknown || (locked && from != target)) return;
            if (s == Stream::Ctl && len >= 5 && ! std::memcmp (d, "READY", 5))
            {
                readyAt.store (juce::Time::getMillisecondCounterHiRes());
                if (! locked) { target = from; locked = true; }
                peer = from;
                return;
            }
        }
        if (sessionOwner() != Session::Owner::Ember) return;           // late packets after the flip: Live owns Push
        if (s == Stream::Out && out != nullptr)
            splitter.feed (d, len, [&] (const uint8_t* m, int k) { out->sendMessageNow (juce::MidiMessage (m, k)); });
        else if (s == Stream::Dsp && asm_.apply (d, len) == 1) { haveFrame = true; if (display.isOpen()) showFrame(); }
    }
    void showFrame()
    {
        lastShown = juce::Time::getMillisecondCounterHiRes();
        if (display.sendFrame (asm_.fb.data())) return;
        { std::lock_guard<std::mutex> l (mx); displayErr = display.error(); }    // closed: unplugged or taken
        retry.failed (lastShown);
        hello();                                                                 // display 0

    }

    mutable std::mutex mx;
    Session session;
    Splitter splitter;
    FrameAssembler asm_;
    UsbDisplay display;
    DisplayRetry retry;                       // network thread only
    juce::String displayErr, target, peer;
    std::unique_ptr<juce::DatagramSocket> sock;
    std::unique_ptr<juce::MidiInput> in;
    std::unique_ptr<juce::MidiOutput> out;
    std::atomic<double> readyAt { -1e9 };
    double lastHello = 0, lastShown = 0;
    std::atomic<uint32_t> frame { 0 };
    std::atomic<int> pendingFlip { 0 };
    bool standalone = false, locked = false, haveFrame = false;
};
} // namespace push2
