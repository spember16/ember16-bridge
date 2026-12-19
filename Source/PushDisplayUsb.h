// Push 2's display on the computer (USB vendor interface 0, bulk OUT endpoint 0x01; Ableton's push-interface docs,
// "Display Interface"). One process at a time can hold it: Live holds it while it runs with Push 2 as a control
// surface, so open() failing with "held by another app" is the normal answer then (the Bridge's HELLO says display 0
// and EMBER16 keeps everything on its own screen).
//   macOS: IOKit's USB user client (no driver, no install).
//   Windows: WinUSB through Ableton's "Push 2 Display" driver (installed with Live); SetupAPI finds it (PushUsbSelect.h).
//   Linux: libusb-1.0 when the build found it (BRIDGE_LIBUSB); else not available.
// Thread: a frame write blocks ~5-10 ms; the Bridge calls it from its own network thread, never the audio or UI thread.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "PushWire.h"

namespace push2
{
constexpr int kVid = 0x2982, kPid = 0x1967;

// Implemented in PushDisplayUsb.cpp (its own translation unit: IOKit's headers and JUCE's namespace do not mix)
class UsbDisplay
{
public:
    UsbDisplay();
    ~UsbDisplay();
    bool open();                                     // false: error() says why ("held by another app (Live?)" ...)
    void close();
    bool isOpen() const;
    const std::string& error() const;
    bool sendFrame (const uint16_t* px);             // header + 327,680 shaped bytes in 16 KB pieces
private:
    struct Impl;
    Impl* impl;
};
} // namespace push2
