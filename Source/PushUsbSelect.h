// Push 2's display on the computer, the OS-free part (tested in tests/push_usb_test.cpp on every platform):
//   - which Windows device interface is Push 2's display (interface 0 under Ableton's WinUSB driver), from a list
//     handed in by a DeviceSource (SetupAPI in PushDisplayUsb.cpp, a fake in the tests)
//   - what a Win32 error from opening it means ("held by another app (Live?)" = Live has the display)
//   - when to try again (Live quits, Push is plugged in): DisplayRetry
// No Windows headers here.
#pragma once
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace push2
{
// Ableton's Push 2 display driver (installed with Live) binds interface 0 (USB\VID_2982&PID_1967&MI_00, "Push 2
// Display") to WinUSB and registers this device interface GUID (read off a real install, 2026-12-19). Devices are
// also asked for their own DeviceInterfaceGUIDs, so a different driver version still matches.
constexpr const char* kDisplayInterfaceGuid = "{8744AC55-3767-4D07-AB59-7DAC5A933593}";
constexpr const char* kDisplayHeld = "held by another app (Live?)";
constexpr const char* kDisplayNone = "no Push 2 on USB";

inline std::string lowerAscii (std::string s)
{
    for (auto& c : s) c = (char) std::tolower ((unsigned char) c);
    return s;
}
// a device interface path (\\?\usb#vid_2982&pid_1967&mi_00#...#{guid}) or an instance id (USB\VID_2982&PID_1967&MI_00\...)
// of Push 2's display: interface 0 of the composite device, or the whole device when it is not split
inline bool isDisplayPath (const std::string& p)
{
    const std::string l = lowerAscii (p);
    if (l.find ("vid_2982&pid_1967") == std::string::npos) return false;
    return l.find ("&mi_00") != std::string::npos || l.find ("&mi_") == std::string::npos;
}
// the best display path in a list: interface 0 (mi_00) first, then a whole-device path; -1 = none
inline int pickDisplayPath (const std::vector<std::string>& paths)
{
    int whole = -1;
    for (int i = 0; i < (int) paths.size(); ++i)
    {
        if (! isDisplayPath (paths[(size_t) i])) continue;
        if (lowerAscii (paths[(size_t) i]).find ("&mi_00") != std::string::npos) return i;
        if (whole < 0) whole = i;
    }
    return whole;
}

// "{8744AC55-3767-4D07-AB59-7DAC5A933593}" -> the GUID's fields (braces optional); false if malformed
struct GuidBytes { uint32_t d1 = 0; uint16_t d2 = 0, d3 = 0; uint8_t d4[8] {}; };
inline bool parseGuid (const std::string& in, GuidBytes& g)
{
    std::string s = in;
    if (s.size() == 38 && s.front() == '{' && s.back() == '}') s = s.substr (1, 36);
    if (s.size() != 36 || s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-') return false;
    auto hex = [&] (size_t at, int n, uint64_t& v) {
        v = 0;
        for (int i = 0; i < n; ++i)
        {
            const int c = std::tolower ((unsigned char) s[at + (size_t) i]);
            if (! std::isxdigit (c)) return false;
            v = v << 4 | (uint64_t) (c <= '9' ? c - '0' : c - 'a' + 10);
        }
        return true;
    };
    uint64_t v;
    if (! hex (0, 8, v)) return false; g.d1 = (uint32_t) v;
    if (! hex (9, 4, v)) return false; g.d2 = (uint16_t) v;
    if (! hex (14, 4, v)) return false; g.d3 = (uint16_t) v;
    if (! hex (19, 4, v)) return false; g.d4[0] = (uint8_t) (v >> 8); g.d4[1] = (uint8_t) v;
    for (int i = 0; i < 6; ++i) { if (! hex (24 + (size_t) (2 * i), 2, v)) return false; g.d4[2 + i] = (uint8_t) v; }
    return true;
}
// a REG_MULTI_SZ value (strings separated by '\0', ended by "\0\0"), already narrowed to ASCII
inline std::vector<std::string> splitMultiSz (const std::string& m)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : m)
    {
        if (c != '\0') { cur += c; continue; }
        if (! cur.empty()) out.push_back (cur);
        cur.clear();
    }
    if (! cur.empty()) out.push_back (cur);
    return out;
}

// What a Win32 error from CreateFile / WinUsb_Initialize means for the user
enum class OpenFail { Held, NotFound, Other };
inline OpenFail classifyWinError (unsigned long e)
{
    switch (e)
    {
        case 5:    // ERROR_ACCESS_DENIED: WinUSB devices are exclusive; Live has the handle
        case 32:   // ERROR_SHARING_VIOLATION
        case 170:  // ERROR_BUSY
            return OpenFail::Held;
        case 2:    // ERROR_FILE_NOT_FOUND
        case 3:    // ERROR_PATH_NOT_FOUND
        case 1167: // ERROR_DEVICE_NOT_CONNECTED
        case 433:  // ERROR_NO_SUCH_DEVICE
            return OpenFail::NotFound;
        default:
            return OpenFail::Other;
    }
}
// the status text; the raw code stays in every message that is not plainly "held" or "unplugged"
inline std::string openErrorText (const char* step, unsigned long e)
{
    switch (classifyWinError (e))
    {
        case OpenFail::Held: return kDisplayHeld;
        case OpenFail::NotFound: return kDisplayNone;
        case OpenFail::Other: break;
    }
    char b[96];
    std::snprintf (b, sizeof b, "%s failed (Windows error %lu)", step, e);
    return b;
}

// Where device interface paths come from: SetupAPI on Windows, a fake in the tests
struct DeviceSource
{
    virtual ~DeviceSource() = default;
    // the present interfaces of one device interface class GUID ("{...}")
    virtual std::vector<std::string> interfacePaths (const std::string& guid) = 0;
    // DeviceInterfaceGUIDs registered for each present display device (isDisplayPath on its instance id); any = present
    virtual std::vector<std::string> displayDeviceGuids (bool& displayPresent) = 0;
};
// -> the display's path, or false with err set
inline bool findDisplayPath (DeviceSource& src, std::string& path, std::string& err)
{
    bool present = false;
    std::vector<std::string> guids { kDisplayInterfaceGuid };
    for (auto& g : src.displayDeviceGuids (present))
    {
        bool dup = false;
        for (auto& h : guids) dup = dup || lowerAscii (h) == lowerAscii (g);
        if (! dup) guids.push_back (g);
    }
    std::vector<std::string> paths;
    for (auto& g : guids)
        for (auto& p : src.interfacePaths (g)) paths.push_back (p);
    const int i = pickDisplayPath (paths);
    if (i >= 0) { path = paths[(size_t) i]; err.clear(); return true; }
    err = present ? "Push 2 found, but not its display driver (install or update Live)" : kDisplayNone;
    return false;
}

// When to try the display again while EMBER16 has Push and the display is not ours: every 2 s. The first try (at the
// flip) is immediate; after any failed open or a failed write the next one waits.
class DisplayRetry
{
public:
    static constexpr double kIntervalMs = 2000.0;
    bool due (double nowMs) const { return nowMs >= next; }
    void failed (double nowMs) { next = nowMs + kIntervalMs; }
    void reset() { next = 0; }
private:
    double next = 0;
};
} // namespace push2
