// Push 2's display on the computer, the OS-free part (Source/PushUsbSelect.h): which Windows device path is the
// display, what an open error means, when to try again. A fake DeviceSource stands in for SetupAPI.
// --probe (built with Source/PushDisplayUsb.cpp, PUSH_USB_PROBE): open the real display once, print what happened,
// close it. Passes when it opens or fails with a message (CI machines have no Push: "no Push 2 on USB").
// usage: tests/CMakeLists.txt (ctest), or tests/push_test.sh on the Mac
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "../Source/PushUsbSelect.h"
#include "../Source/PushWire.h"
#ifdef PUSH_USB_PROBE
 #include "../Source/PushDisplayUsb.h"
#endif

static int checks = 0, fails = 0;
#define CHECK(c) do { ++checks; if (! (c)) { std::printf ("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)
using namespace push2;

// what SetupAPI would list on a PC: interface paths per GUID, the display devices' registered GUIDs
struct FakeSource final : DeviceSource
{
    std::map<std::string, std::vector<std::string>> byGuid;
    std::vector<std::string> regGuids;
    bool present = false;
    std::vector<std::string> asked;
    std::vector<std::string> interfacePaths (const std::string& guid) override
    {
        asked.push_back (guid);
        auto it = byGuid.find (lowerAscii (guid));
        return it == byGuid.end() ? std::vector<std::string>() : it->second;
    }
    std::vector<std::string> displayDeviceGuids (bool& p) override { p = present; return regGuids; }
};

int main (int argc, char** argv)
{
    // paths and instance ids, as the studio PC lists them (2026-12-19)
    const std::string disp = "\\\\?\\usb#vid_2982&pid_1967&mi_00#9&1e739fd1&0&0000#{8744ac55-3767-4d07-ab59-7dac5a933593}";
    const std::string audio = "\\\\?\\usb#vid_2982&pid_1967&mi_01#9&1e739fd1&0&0001#{6994ad04-93ef-11d0-a3cc-00a0c9223196}";
    const std::string whole = "\\\\?\\usb#vid_2982&pid_1967#8&1b1b2a68&0&1#{8744ac55-3767-4d07-ab59-7dac5a933593}";
    const std::string push1 = "\\\\?\\usb#vid_2982&pid_1500&mi_00#1#{8744ac55-3767-4d07-ab59-7dac5a933593}";      // Push 1
    CHECK (isDisplayPath (disp) && ! isDisplayPath (audio) && isDisplayPath (whole) && ! isDisplayPath (push1));
    CHECK (isDisplayPath ("USB\\VID_2982&PID_1967&MI_00\\9&1E739FD1&0&0000") && ! isDisplayPath ("USB\\VID_2982&PID_1967&MI_01\\9&1E739FD1&0&0001"));
    CHECK (isDisplayPath ("USB\\VID_2982&PID_1967\\8&1B1B2A68&0&1"));                 // the composite parent (whole device)
    CHECK (pickDisplayPath ({}) == -1 && pickDisplayPath ({ audio, push1 }) == -1);
    CHECK (pickDisplayPath ({ audio, whole, disp }) == 2 && pickDisplayPath ({ audio, whole }) == 1);

    // GUIDs: the registry value form, braces optional, malformed rejected
    GuidBytes g;
    CHECK (parseGuid (kDisplayInterfaceGuid, g) && g.d1 == 0x8744ac55u && g.d2 == 0x3767 && g.d3 == 0x4d07 && g.d4[0] == 0xab && g.d4[1] == 0x59
           && g.d4[2] == 0x7d && g.d4[7] == 0x93);
    CHECK (parseGuid ("8744ac55-3767-4d07-ab59-7dac5a933593", g) && g.d1 == 0x8744ac55u);
    CHECK (! parseGuid ("{8744AC55-3767-4D07-AB59-7DAC5A93359}", g) && ! parseGuid ("{8744AC55-3767-4D07-AB59x7DAC5A933593}", g)
           && ! parseGuid ("{8744AC55-3767-4D07-AB59-7DAC5A93359G}", g) && ! parseGuid ("", g));
    const std::string multi ("{A}\0{B}\0\0", 9);
    const auto parts = splitMultiSz (multi);
    CHECK (parts.size() == 2 && parts[0] == "{A}" && parts[1] == "{B}" && splitMultiSz (std::string ("\0\0", 2)).empty());

    // errors: Live holding the WinUSB handle vs unplugged vs anything else (raw code kept)
    CHECK (classifyWinError (5) == OpenFail::Held && classifyWinError (32) == OpenFail::Held && classifyWinError (170) == OpenFail::Held);
    CHECK (classifyWinError (2) == OpenFail::NotFound && classifyWinError (1167) == OpenFail::NotFound && classifyWinError (31) == OpenFail::Other);
    CHECK (openErrorText ("open", 5) == kDisplayHeld && openErrorText ("open", 2) == kDisplayNone);
    CHECK (openErrorText ("WinUSB init", 31) == "WinUSB init failed (Windows error 31)");

    // path selection through a fake SetupAPI
    {
        FakeSource none;                                       // nothing plugged in
        std::string path, err;
        CHECK (! findDisplayPath (none, path, err) && err == kDisplayNone);
        CHECK (none.asked.size() == 1 && none.asked[0] == kDisplayInterfaceGuid);

        FakeSource noDriver; noDriver.present = true;          // Push 2 there, Live (its driver) never installed
        CHECK (! findDisplayPath (noDriver, path, err) && err.find ("display driver") != std::string::npos);

        FakeSource ableton; ableton.present = true;            // Ableton's driver, the GUID it registers today
        ableton.regGuids = { "{8744AC55-3767-4D07-AB59-7DAC5A933593}" };           // same GUID: asked once
        ableton.byGuid[lowerAscii (kDisplayInterfaceGuid)] = { audio, disp };
        CHECK (findDisplayPath (ableton, path, err) && path == disp && err.empty() && ableton.asked.size() == 1);

        FakeSource other; other.present = true;                // a later driver with its own GUID
        other.regGuids = { "{11111111-2222-3333-4444-555555555555}" };
        other.byGuid["{11111111-2222-3333-4444-555555555555}"] = { disp };
        CHECK (findDisplayPath (other, path, err) && path == disp && other.asked.size() == 2);
    }

    // retry: Live has the display at the flip, quits at 3 s; the Bridge has it by the next try (4 s), not before
    {
        DisplayRetry r;
        double liveQuits = 3000, openedAt = -1;
        int tries = 0;
        auto tryOpen = [&] (double now) { ++tries; const bool ok = now >= liveQuits; if (! ok) r.failed (now); return ok; };
        r.reset();
        CHECK (! tryOpen (0));                                 // the flip: immediate first try
        for (double now = 50; now <= 10000 && openedAt < 0; now += 50)
            if (r.due (now) && tryOpen (now)) openedAt = now;
        CHECK (tries == 3 && openedAt == 4000);
        r.failed (5000);                                       // a write failed (unplugged): wait again
        CHECK (! r.due (6999) && r.due (7000));
        r.reset(); CHECK (r.due (0));                          // the next flip tries at once
    }

    // what goes down the pipe: 16-byte header + 160 lines of 2048 bytes, in 16 KB writes
    CHECK (kFrameBytes == 327680 && kFrameBytes % 16384 == 0 && kFrameHeader[0] == 0xff && kFrameHeader[3] == 0x88);

#ifdef PUSH_USB_PROBE
    if (argc > 1 && ! std::strcmp (argv[1], "--probe"))
    {
        UsbDisplay d;
        const bool ok = d.open();
        std::printf ("push_usb_test --probe: %s\n", ok ? "Push 2's display is open (nothing else had it)" : d.error().c_str());
        CHECK (ok || ! d.error().empty());
        if (ok)
        {
            std::vector<uint16_t> px ((size_t) kDispW * kDispH, 0x001f);  // one red frame (Push blanks it after 2 s)
            CHECK (d.sendFrame (px.data()));
        }
        d.close();
        CHECK (! d.isOpen());
    }
#else
    (void) argc; (void) argv;
#endif
    std::printf ("push_usb_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
