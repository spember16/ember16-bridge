// Ableton Push 2 forwarding, the JUCE-free part: the wire format between the EMBERLINE Bridge and EMBER16, and the
// Bridge's own Push state (Live / EMBER16 mode, what is held, what to give back to Live at the flip).
//
// The wire format is EMBER16's (sp16-app juce/app/push/PushProto.h + PushFrame.h, docs/PUSH2_MAPPING.md 5.3 / 5.4 /
// 6.3): VBAN SERIAL packets on UDP 6990, streams
//   PUSH2-IN   Bridge -> EMBER16  raw MIDI bytes from Push's User port
//   PUSH2-OUT  EMBER16 -> Bridge  raw MIDI bytes for Push (LEDs, sysex)
//   PUSH2-CTL  both ways          Bridge: "HELLO 1 <ver> <push fw> <ext power> <display 0/1>" every 5 s in EMBER16 mode,
//                                 "BYE" at the flip back, "HELD" + bitmaps every 100 ms; EMBER16: "READY <ver>"
//   PUSH2-DSP  EMBER16 -> Bridge  display frames: changed lines (raw / RLE) + COMMIT
// Keep these constants equal to EMBER16's: both ends must change together.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace push2
{
constexpr int kPort = 6990, kVbanHeader = 28, kVbanMaxData = 1436, kSerialProto = 0x20, kSerialMidi = 0x10;
constexpr const char* kStreamIn = "PUSH2-IN";
constexpr const char* kStreamOut = "PUSH2-OUT";
constexpr const char* kStreamCtl = "PUSH2-CTL";
constexpr const char* kStreamDsp = "PUSH2-DSP";
constexpr int kHeldBytes = 4 + 8 + 2 + 16;

inline int packet (uint8_t* out, const char* stream, uint32_t frame, const uint8_t* data, int n)
{
    if (n < 0 || n > kVbanMaxData) return 0;
    std::memset (out, 0, kVbanHeader);
    out[0] = 'V'; out[1] = 'B'; out[2] = 'A'; out[3] = 'N';
    out[4] = kSerialProto; out[7] = kSerialMidi;
    std::strncpy ((char*) out + 8, stream, 16);
    for (int i = 0; i < 4; ++i) out[24 + i] = (uint8_t) (frame >> (8 * i));
    if (n > 0) std::memcpy (out + kVbanHeader, data, (size_t) n);
    return kVbanHeader + n;
}
enum class Stream { Unknown, In, Out, Ctl, Dsp };
inline Stream parse (const uint8_t* p, int n, const uint8_t*& data, int& len)
{
    if (n < kVbanHeader || std::memcmp (p, "VBAN", 4) != 0 || (p[4] & 0xe0) != kSerialProto) return Stream::Unknown;
    char name[17] {};
    std::memcpy (name, p + 8, 16);
    data = p + kVbanHeader; len = n - kVbanHeader;
    if (! std::strcmp (name, kStreamIn)) return Stream::In;
    if (! std::strcmp (name, kStreamOut)) return Stream::Out;
    if (! std::strcmp (name, kStreamCtl)) return Stream::Ctl;
    if (! std::strcmp (name, kStreamDsp)) return Stream::Dsp;
    return Stream::Unknown;
}

// ---- the display frame (6.3) -------------------------------------------------------------------------------------------
constexpr int kDispW = 960, kDispH = 160, kLineBytes = 2048, kFrameBytes = kDispH * kLineBytes, kDspHead = 10, kDspCommit = 0xff;
constexpr uint8_t kFrameHeader[16] = { 0xff, 0xcc, 0xaa, 0x88, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
constexpr uint8_t kXor[4] = { 0xe7, 0xf3, 0xe7, 0xff };
// 960 x 160 BGR565 pixels -> the 327,680 shaped bytes Push takes after the 16-byte header
inline void encodeFrame (const uint16_t* px, uint8_t* out)
{
    for (int y = 0; y < kDispH; ++y)
    {
        uint8_t* o = out + y * kLineBytes;
        const uint16_t* l = px + y * kDispW;
        for (int x = 0; x < kDispW; ++x) { o[2 * x] = (uint8_t) (l[x] ^ kXor[(2 * x) & 3]); o[2 * x + 1] = (uint8_t) ((l[x] >> 8) ^ kXor[(2 * x + 1) & 3]); }
        for (int i = 2 * kDispW; i < kLineBytes; ++i) o[i] = kXor[i & 3];
    }
}
// PUSH2-DSP packets -> a frame; apply() = 1 on COMMIT, 0 on a line, -1 bad
class FrameAssembler
{
public:
    FrameAssembler() : fb ((size_t) kDispW * kDispH, 0) {}
    std::vector<uint16_t> fb;
    uint16_t seq = 0;
    int bad = 0;
    int apply (const uint8_t* p, int len)
    {
        if (len < kDspHead || p[0] != 'D' || p[1] != 1) { ++bad; return -1; }
        const int y = p[4], x0 = p[5] | p[6] << 8, n = p[7] | p[8] << 8, enc = p[9];
        if (y == kDspCommit) { seq = (uint16_t) (p[2] | p[3] << 8); return 1; }
        if (y >= kDispH || x0 + n > kDispW) { ++bad; return -1; }
        uint16_t* dst = fb.data() + y * kDispW + x0;
        const uint8_t* d = p + kDspHead;
        const int dl = len - kDspHead;
        if (enc == 0)
        {
            if (dl != 2 * n) { ++bad; return -1; }
            for (int i = 0; i < n; ++i) dst[i] = (uint16_t) (d[2 * i] | d[2 * i + 1] << 8);
            return 0;
        }
        int got = 0;
        for (int i = 0; i + 3 <= dl; i += 3)
        {
            const int run = d[i];
            if (run == 0 || got + run > n) { ++bad; return -1; }
            const uint16_t v = (uint16_t) (d[i + 1] | d[i + 2] << 8);
            for (int k = 0; k < run; ++k) dst[got + k] = v;
            got += run;
        }
        if (got != n) { ++bad; return -1; }
        return 0;
    }
};

// ---- raw MIDI bytes -> whole messages (PUSH2-OUT: EMBER16 sends whole messages, never running status across packets,
// but a sysex may be anything up to a packet) -------------------------------------------------------------------------------
class Splitter
{
public:
    template <typename Emit> void feed (const uint8_t* p, int n, Emit&& emit)
    {
        for (int i = 0; i < n; ++i)
        {
            const uint8_t b = p[i];
            if (b >= 0xf8) { emit (&b, 1); continue; }
            if (b == 0xf0) { msg.assign (1, b); sysex = true; continue; }
            if (sysex)
            {
                if (b & 0x80 && b != 0xf7) { sysex = false; msg.clear(); }      // broken sysex: dropped
                else { msg.push_back (b); if (b == 0xf7) { emit (msg.data(), (int) msg.size()); msg.clear(); sysex = false; } continue; }
            }
            if (b & 0x80) { status = b < 0xf0 ? b : 0; msg.assign (1, b); if (b >= 0xf0) { msg.clear(); } continue; }
            if (status == 0) continue;
            if (msg.empty()) msg.push_back (status);                         // running status
            msg.push_back (b);
            const int hi = status & 0xf0, need = (hi == 0xc0 || hi == 0xd0) ? 2 : 3;
            if ((int) msg.size() == need) { emit (msg.data(), need); msg.clear(); }
        }
    }
private:
    std::vector<uint8_t> msg;
    uint8_t status = 0;
    bool sysex = false;
};

// ---- Push's User port by name ---------------------------------------------------------------------------------------
// macOS: "Ableton Push 2 Live Port" / "Ableton Push 2 User Port"; Windows: "Ableton Push 2" (Live) and
// "MIDIIN2 (Ableton Push 2)" / "MIDIOUT2 (Ableton Push 2)" (User); Linux (ALSA): "Ableton Push 2 MIDI 1" / "... MIDI 2"
// (the names Ableton's push-interface docs give; UNVERIFIED on this user's Windows machine).
inline bool icontains (const std::string& h, const char* n)
{
    std::string a = h, b = n;
    for (auto& c : a) c = (char) std::tolower ((unsigned char) c);
    for (auto& c : b) c = (char) std::tolower ((unsigned char) c);
    return a.find (b) != std::string::npos;
}
inline bool isPushUserPort (const std::string& n)
{
    if (! icontains (n, "push 2")) return false;
    return icontains (n, "user port") || icontains (n, "midiin2") || icontains (n, "midiout2") || icontains (n, "midi 2");
}

// ---- the Bridge's Push state ------------------------------------------------------------------------------------------
// fromPush(): every message from Push's User port. It tracks the MIDI mode replies (0x0A: 1 = User = EMBER16), what is
// held (for HELD and for the release at the flip), and the first palette (0x04), aftertouch-mode (0x1F) and touch-strip config (0x18) replies of a
// takeover, so restoreMessages() can give Live back what it had.
constexpr uint8_t kHead[6] = { 0xf0, 0x00, 0x21, 0x1d, 0x01, 0x01 };
class Session
{
public:
    enum class Owner { Live, Ember };
    Owner owner = Owner::Live;
    bool flipped = false;                        // the last fromPush() changed the owner

    void fromPush (const uint8_t* m, int n)
    {
        flipped = false;
        if (n >= 9 && m[0] == 0xf0 && ! std::memcmp (m, kHead, 6))
        {
            if (m[6] == 0x0a && n == 9) setOwner (m[7] == 1 ? Owner::Ember : Owner::Live);
            else if (m[6] == 0x04 && n == 17 && owner == Owner::Ember) savePalette (m);
            else if (m[6] == 0x1f && n == 9 && owner == Owner::Ember && atSaved < 0) atSaved = m[7];
            else if (m[6] == 0x18 && n == 9 && owner == Owner::Ember && stripSaved < 0) stripSaved = m[7];   // touch strip config
            return;
        }
        if (n < 2) return;
        const int hi = m[0] & 0xf0, d1 = m[1], d2 = n > 2 ? m[2] : 0;
        if (hi == 0x90 || hi == 0x80)
        {
            const bool on = hi == 0x90 && d2 > 0;
            if (d1 >= 36 && d1 <= 99) setBit (pads, d1 - 36, on);
            else if (d1 <= 10) touches = (uint16_t) (on ? touches | 1u << d1 : touches & ~(1u << d1));
            else if (d1 == 12) touches = (uint16_t) (on ? touches | 1u << 11 : touches & ~(1u << 11));
        }
        else if (hi == 0xb0 && ! isEncoder (d1)) { if (d2) buttons[d1 >> 3] |= (uint8_t) (1 << (d1 & 7)); else buttons[d1 >> 3] &= (uint8_t) ~(1 << (d1 & 7)); }
    }
    static bool isEncoder (int c) { return c == 14 || c == 15 || (c >= 71 && c <= 79) || c == 1; }
    // the HELD payload (EMBER16 releases what it holds and this does not)
    int held (uint8_t* out) const
    {
        std::memcpy (out, "HELD", 4);
        for (int i = 0; i < 8; ++i) out[4 + i] = (uint8_t) (pads >> (8 * i));
        out[12] = (uint8_t) touches; out[13] = (uint8_t) (touches >> 8);
        std::memcpy (out + 14, buttons, 16);
        return kHeldBytes;
    }
    // At BYE: what Live had (palette entries EMBER16 read, aftertouch mode), then reapply
    std::vector<uint8_t> restoreMessages() const
    {
        std::vector<uint8_t> v;
        for (const auto& e : palette) v.insert (v.end(), e.begin(), e.end());
        if (! palette.empty()) { const uint8_t r[8] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x05, 0xf7 }; v.insert (v.end(), r, r + 8); }
        if (atSaved >= 0) { const uint8_t a[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x1e, (uint8_t) atSaved, 0xf7 }; v.insert (v.end(), a, a + 9); }
        if (stripSaved >= 0) { const uint8_t t[9] = { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x17, (uint8_t) stripSaved, 0xf7 }; v.insert (v.end(), t, t + 9); }
        return v;
    }
    static std::vector<uint8_t> getAftertouchMode() { return { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x1f, 0xf7 }; }
    static std::vector<uint8_t> setMidiMode (bool user) { return { 0xf0, 0, 0x21, 0x1d, 1, 1, 0x0a, (uint8_t) (user ? 1 : 0), 0xf7 }; }
    int savedPaletteEntries() const { return (int) palette.size(); }
    void clearHeld() { pads = 0; touches = 0; std::memset (buttons, 0, sizeof buttons); }
private:
    void setOwner (Owner o)
    {
        if (o == owner) return;
        owner = o; flipped = true;
        if (o == Owner::Ember) { palette.clear(); atSaved = -1; stripSaved = -1; }
        clearHeld();                             // pads held across the flip end on the old side (5.1)
    }
    void savePalette (const uint8_t* m)
    {
        // the reply carries the entry as Push has it: written back as 0x03 with the same bytes
        for (const auto& e : palette) if (e[7] == m[7]) return;
        std::vector<uint8_t> w (m, m + 17);
        w[6] = 0x03;
        palette.push_back (w);
    }
    static void setBit (uint64_t& v, int i, bool on) { if (on) v |= 1ull << i; else v &= ~(1ull << i); }
    uint64_t pads = 0;
    uint16_t touches = 0;
    uint8_t buttons[16] {};
    std::vector<std::vector<uint8_t>> palette;
    int atSaved = -1;
    int stripSaved = -1;                         // Push's touch strip config at takeover (0x18 reply), written back as 0x17
};
} // namespace push2
