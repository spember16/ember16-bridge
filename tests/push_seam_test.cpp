// The seam: the Bridge's wire code (Source/PushWire.h) against EMBER16's own Push layer (sp16-app juce/app/push:
// push::Core on push::NetTransport) over localhost UDP. Plays the Bridge (and a fake Push behind it):
//   HELLO with the display word -> READY; the palette takeover (0x04 reads answered by the "Push", recorded by
//   push2::Session for the restore); a pad pressed through PUSH2-IN, released by a HELD without it; display frames
//   assembled by push2::FrameAssembler; BYE.
// Built only with the sp16-app checkout: SP16_APP=<sp16-app> tests/push_test.sh
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "../Source/PushWire.h"
#include SP16_CORE_H

static int checks = 0, fails = 0;
#define CHECK(c) do { ++checks; if (! (c)) { std::printf ("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

struct Host : push::Host
{
    std::vector<std::string> log;
    int sel = 0;
    int selectedTrack() const override { return sel; }
    void selectTrack (int t) override { sel = t; }
    int trackColour (int t) const override { return t & 15; }
    bool trackMuted (int) const override { return false; }
    void setTrackMuted (int, bool) override {}
    void trackPad (int t, bool d, int) override { log.push_back ("pad " + std::to_string (t) + (d ? " down" : " up")); }
    bool playing() const override { return false; }
    bool recording() const override { return false; }
    double bpm() const override { return 120; }
    double beats() const override { return 0; }
    int currentPattern() const override { return 0; }
    int queuedPattern() const override { return -1; }
    bool patternHasSteps (int) const override { return false; }
    bool trackHasSteps (int, int) const override { return false; }
    int trackSource (int) const override { return 0; }
    void selectPattern (int) override {}
    void clearTrackSteps (int, int) override {}
    int patternLength() const override { return 16; }
    void setPatternBars (int) override {}
    bool stepIsOn (int, int) const override { return false; }
    bool stepHasLocks (int, int) const override { return false; }
    bool stepFaint (int, int) const override { return false; }
    void toggleStep (int, int) override {}
    int playStep (int) const override { return -1; }
    int trackRate (int) const override { return 2; }
    void setTrackRate (int, int) override {}
};
static int btnIndex (const char* n) { return ! std::strcmp (n, "shift") ? 7 : ! std::strcmp (n, "play") ? 10 : -1; }

int main()
{
    Host h;
    push::Core core (h, btnIndex);
    push::NetTransport nt (46990);
    CHECK (nt.start());
    core.attach (&nt);
    const int s = ::socket (AF_INET, SOCK_DGRAM, 0);
    sockaddr_in to {}; to.sin_family = AF_INET; to.sin_port = htons (46990); to.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    sockaddr_in me {}; me.sin_family = AF_INET; me.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    ::bind (s, (sockaddr*) &me, sizeof me);
    int rcv = 1 << 21; ::setsockopt (s, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
    timeval tv { 0, 2000 }; ::setsockopt (s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint32_t frame = 0;
    const auto send = [&] (const char* stream, const uint8_t* p, int n) { uint8_t b[2000]; const int m = push2::packet (b, stream, frame++, p, n); ::sendto (s, b, (size_t) m, 0, (sockaddr*) &to, sizeof to); };
    push2::Session session;
    push2::Splitter split;
    push2::FrameAssembler fa;
    const uint8_t user[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x0a, 1, 0xf7 };
    session.fromPush (user, 9);                                                   // Push said "User mode"
    const char* hello = "HELLO 1 0.4.0 1.0.60 1 1";
    send (push2::kStreamCtl, (const uint8_t*) hello, (int) std::strlen (hello));
    double now = 1.0;
    bool ready = false; int reads = 0, writes = 0, commits = 0, leds = 0;
    const auto pump = [&] (int ticks)
    {
        for (int i = 0; i < ticks; ++i)
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
            now += 0.005; core.tick (now);
            uint8_t b[2048];
            for (;;)
            {
                const ssize_t n = ::recv (s, b, sizeof b, 0);
                if (n <= 0) break;
                const uint8_t* d; int len;
                switch (push2::parse (b, (int) n, d, len))
                {
                    case push2::Stream::Ctl: ready |= len >= 5 && ! std::memcmp (d, "READY", 5); break;
                    case push2::Stream::Dsp: commits += fa.apply (d, len) == 1; break;
                    case push2::Stream::Out:
                        split.feed (d, len, [&] (const uint8_t* m, int k)
                        {
                            if (k == 9 && m[0] == 0xf0 && m[6] == 0x04)              // a palette read: the "Push" answers
                            {
                                ++reads;
                                const uint8_t r[17] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x04, m[7], 0x10, 0, 0x20, 0, 0x30, 0, 0x40, 0, 0xf7 };
                                session.fromPush (r, 17);                            // the Bridge records it on the way
                                send (push2::kStreamIn, r, 17);
                            }
                            else if (k > 6 && m[0] == 0xf0 && m[6] == 0x03) ++writes;
                            else if (k == 3 && (m[0] & 0xf0) == 0x90) ++leds;
                        });
                        break;
                    default: break;
                }
            }
        }
    };
    pump (400);
    CHECK (ready && core.connected());
    CHECK (reads >= 50 && writes == 50 && session.savedPaletteEntries() == 50 && core.surface.usesPalette() && leds >= 64);
    const auto back = session.restoreMessages();
    CHECK (back.size() == 50 * 17 + 8);
    // a pad (Note -> DRUMS, a track pad), released by a HELD that no longer has it
    const uint8_t note[3] = { 0xb0, 50, 127 }, noteUp[3] = { 0xb0, 50, 0 }, pad[3] = { 0x90, 36, 100 };
    send (push2::kStreamIn, note, 3); session.fromPush (note, 3);
    send (push2::kStreamIn, noteUp, 3); session.fromPush (noteUp, 3);
    send (push2::kStreamIn, pad, 3); session.fromPush (pad, 3);
    pump (20);
    uint8_t held[push2::kHeldBytes];
    session.held (held);
    send (push2::kStreamCtl, held, push2::kHeldBytes);                            // pad still held: nothing happens
    pump (20);
    CHECK (h.log.size() == 1 && h.log[0] == "pad 0 down");
    session.clearHeld(); session.held (held);
    send (push2::kStreamCtl, held, push2::kHeldBytes);                            // the note-off was lost
    pump (20);
    CHECK (h.log.size() == 2 && h.log[1] == "pad 0 up");
    // display frames arrived and assemble to EMBER16's canvas
    CHECK (commits >= 1 && fa.bad == 0 && fa.fb == core.canvas.px);
    send (push2::kStreamCtl, (const uint8_t*) "BYE", 3);
    pump (10);
    CHECK (! core.connected());
    nt.stop(); ::close (s);
    std::printf ("push_seam_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
