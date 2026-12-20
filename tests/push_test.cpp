// Push 2 forwarding, the JUCE-free part (Source/PushWire.h): wire packets, the MIDI splitter, the takeover state
// (owner from the 0x0A replies, held bitmaps, palette / aftertouch restore) and the display frame (bytes by hand from
// Ableton's display docs). With SP16_APP set (the sp16-app checkout), frames packed by EMBER16's own encoder
// (juce/app/push/PushFrame.h) are decoded here too. usage: tests/push_test.sh
#include <cstdio>
#include <cstring>
#include <vector>
#include "../Source/PushWire.h"

static int checks = 0, fails = 0;
#define CHECK(c) do { ++checks; if (! (c)) { std::printf ("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)
using namespace push2;

int main()
{
    // packets
    uint8_t pkt[2000]; const uint8_t m[3] = { 0x90, 36, 100 };
    int n = packet (pkt, kStreamIn, 5, m, 3);
    const uint8_t* d; int len;
    CHECK (n == 31 && parse (pkt, n, d, len) == Stream::In && len == 3 && d[2] == 100 && pkt[24] == 5);
    n = packet (pkt, kStreamDsp, 0, m, 3);
    CHECK (parse (pkt, n, d, len) == Stream::Dsp);
    pkt[4] = 0; CHECK (parse (pkt, n, d, len) == Stream::Unknown);

    // splitter: whole messages, running status, sysex, realtime
    Splitter sp; std::vector<std::vector<uint8_t>> got;
    const uint8_t b[] = { 0x90, 36, 1, 37, 2, 0xf8, 0xf0, 0, 0x21, 0x1d, 1, 1, 5, 0xf7, 0xb0, 85, 127, 0xd0, 9 };
    for (uint8_t x : b) sp.feed (&x, 1, [&] (const uint8_t* p, int k) { got.emplace_back (p, p + k); });
    CHECK (got.size() == 6 && got[1] == std::vector<uint8_t> ({ 0x90, 37, 2 }) && got[2].size() == 1 && got[3].size() == 8
           && got[4][1] == 85 && got[5] == std::vector<uint8_t> ({ 0xd0, 9 }));

    // session: Live until Push says User mode; held state; palette + AT saved, restored at the flip back
    Session s;
    const uint8_t user[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x0a, 1, 0xf7 }, live[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x0a, 0, 0xf7 };
    s.fromPush (m, 3);
    CHECK (s.owner == Session::Owner::Live && ! s.flipped);
    s.fromPush (user, 9);
    CHECK (s.owner == Session::Owner::Ember && s.flipped);
    const uint8_t pal[17] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x04, 5, 0x7f, 1, 0, 0, 0, 0, 0x10, 0, 0xf7 };
    const uint8_t at[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x1f, 0, 0xf7 };
    s.fromPush (pal, 17); s.fromPush (pal, 17); s.fromPush (at, 9);
    CHECK (s.savedPaletteEntries() == 1);
    const uint8_t pad[3] = { 0x90, 40, 90 }, touch[3] = { 0x90, 12, 127 }, btn[3] = { 0xb0, 85, 127 }, enc[3] = { 0xb0, 71, 1 };
    s.fromPush (pad, 3); s.fromPush (touch, 3); s.fromPush (btn, 3); s.fromPush (enc, 3);
    uint8_t h[kHeldBytes];
    CHECK (s.held (h) == kHeldBytes && ! std::memcmp (h, "HELD", 4) && h[4] == 0x10 && (h[13] & 0x08) && (h[14 + 85 / 8] >> (85 % 8) & 1)
           && ! (h[14 + 71 / 8] >> (71 % 8) & 1));
    const uint8_t padOff[3] = { 0x90, 40, 0 };
    s.fromPush (padOff, 3); s.held (h);
    CHECK (h[4] == 0);
    const auto back = s.restoreMessages();
    CHECK (back.size() == 17 + 8 + 9 && back[6] == 0x03 && back[7] == 5 && back[8] == 0x7f && back[17 + 6] == 0x05 && back[25 + 6] == 0x1e && back[25 + 7] == 0);
    // the touch strip config read at takeover (0x18 reply) is written back with 0x17; only the first reply counts
    const uint8_t strip[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x18, 0x68, 0xf7 }, strip2[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x18, 0x03, 0xf7 };
    s.fromPush (strip, 9); s.fromPush (strip2, 9);
    const auto back2 = s.restoreMessages();
    CHECK (back2.size() == 17 + 8 + 9 + 9 && back2[34 + 6] == 0x17 && back2[34 + 7] == 0x68);
    s.fromPush (live, 9);
    CHECK (s.owner == Session::Owner::Live && s.flipped);

    // the User port by name, never the Live port
    CHECK (isPushUserPort ("Ableton Push 2 User Port") && ! isPushUserPort ("Ableton Push 2 Live Port"));
    CHECK (isPushUserPort ("MIDIIN2 (Ableton Push 2)") && isPushUserPort ("MIDIOUT2 (Ableton Push 2)") && ! isPushUserPort ("Ableton Push 2"));
    CHECK (isPushUserPort ("Ableton Push 2 MIDI 2") && ! isPushUserPort ("Ableton Push 2 MIDI 1") && ! isPushUserPort ("MIDIIN2 (SP-16)"));

    // the display frame: bytes worked out by hand
    std::vector<uint16_t> px ((size_t) kDispW * kDispH, 0);
    px[0] = 0xffff; px[1] = 0x1234;
    std::vector<uint8_t> f (kFrameBytes);
    encodeFrame (px.data(), f.data());
    CHECK (f[0] == 0x18 && f[1] == 0x0c && f[2] == (0x34 ^ 0xe7) && f[3] == (0x12 ^ 0xff) && f[4] == 0xe7 && f[1920] == 0xe7 && f[2047] == 0xff);
    // PUSH2-DSP: a raw and an RLE line, a commit
    FrameAssembler fa;
    uint8_t raw[10 + 4] = { 'D', 1, 7, 0, 3, 2, 0, 2, 0, 0, 0x34, 0x12, 0xff, 0xff };
    uint8_t rle[10 + 3] = { 'D', 1, 7, 0, 4, 0, 0, 0xc0, 0x03, 1 };              // 960 pixels = 255 x 3 + 195
    std::vector<uint8_t> r (rle, rle + 10);
    for (int left = 960; left > 0; left -= 255) { const int k = left < 255 ? left : 255; r.push_back ((uint8_t) k); r.push_back (0xe0); r.push_back (0x07); }
    const uint8_t commit[10] = { 'D', 1, 7, 0, 0xff, 0, 0, 0, 0, 0 };
    CHECK (fa.apply (raw, 14) == 0 && fa.apply (r.data(), (int) r.size()) == 0 && fa.apply (commit, 10) == 1 && fa.seq == 7);
    CHECK (fa.fb[3 * 960 + 2] == 0x1234 && fa.fb[3 * 960 + 3] == 0xffff && fa.fb[4 * 960] == 0x07e0 && fa.fb[4 * 960 + 959] == 0x07e0 && fa.bad == 0);
    raw[7] = 3; CHECK (fa.apply (raw, 14) == -1);
#ifdef SP16_PUSHFRAME
    // EMBER16's own packer -> this assembler
    std::vector<uint16_t> a ((size_t) kDispW * kDispH);
    for (size_t i = 0; i < a.size(); ++i) a[i] = (uint16_t) ((i / 7) * 13 % 61 == 0 ? i : i / 960);
    FrameAssembler fb2;
    for (int y = 0; y < kDispH; ++y) ::push::packLine (3, y, a.data() + y * kDispW, kVbanMaxData, [&] (const uint8_t* p, int k) { CHECK (fb2.apply (p, k) == 0); });
    uint8_t c[10]; CHECK (fb2.apply (c, ::push::commitPacket (c, 3)) == 1 && fb2.fb == a);
    std::printf ("push_test: checked against EMBER16's PushFrame.h\n");
#endif
    std::printf ("push_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
