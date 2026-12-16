// EMBERLINE Windows driver: shared between the driver DLL and its test host.
#pragma once
#include <windows.h>

// {71EE26B1-8075-4D61-90A5-518BC453C032}
static const CLSID CLSID_Emberline = { 0x71ee26b1, 0x8075, 0x4d61, { 0x90, 0xa5, 0x51, 0x8b, 0xc4, 0x53, 0xc0, 0x32 } };
#define EMBERLINE_CLSID_STRING "{71EE26B1-8075-4D61-90A5-518BC453C032}"
#define EMBERLINE_DRIVER_NAME "EMBERLINE"          // the name hosts show (no "ASIO" in it: Steinberg's trademark rules)

namespace emberline
{
constexpr int kInputs = 40;       // master 1-2, track n on 2n+1 .. 2n+2, FX return 35-36, phones 37-38, input 39-40
constexpr int kOutputs = 2;       // unused (some hosts want an output to exist)
}
