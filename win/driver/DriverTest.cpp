// EMBERLINE Windows driver test host: loads the DLL straight from its file (no registration, no VB-Matrix), runs it as
// an ASIO host would (48 kHz, 128 frames, all 40 inputs + 2 outputs) for N seconds, then stops, frees and unloads it.
// Prints the callback timing, the sample position, every input's peak, and whether it shut down cleanly.
//   emberline-driver-test.exe <path\to\Emberline.dll> [seconds] [buffer]
#include <windows.h>
#include <objbase.h>
#include <cmath>
#include <cstdio>
#include <vector>
#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"
#include "EmberlineDriver.h"

static std::vector<ASIOBufferInfo> g_bi;
static long g_size = 128;
static LARGE_INTEGER g_f, g_last;
static long long g_calls = 0, g_posErrors = 0, g_lastPos = -1;
static double g_maxGapMs = 0, g_minGapMs = 1e9;
static float g_peak[emberline::kInputs] {};
static bool g_timeInfo = false;

static void onBuffer (long index, const ASIOTime* t)
{
    LARGE_INTEGER now; QueryPerformanceCounter (&now);
    if (g_calls > 0)
    {
        const double ms = (double) (now.QuadPart - g_last.QuadPart) * 1000.0 / (double) g_f.QuadPart;
        if (g_calls > 10) { if (ms > g_maxGapMs) g_maxGapMs = ms; if (ms < g_minGapMs) g_minGapMs = ms; }
    }
    g_last = now; ++g_calls;
    if (t != nullptr)
    {
        const long long pos = ((long long) t->timeInfo.samplePosition.hi << 32) | t->timeInfo.samplePosition.lo;
        if (g_lastPos >= 0 && pos != g_lastPos + g_size) ++g_posErrors;
        g_lastPos = pos;
    }
    for (auto& b : g_bi)
        if (b.isInput)
        {
            const int32_t* s = (const int32_t*) b.buffers[index];
            float p = g_peak[b.channelNum];
            for (long i = 0; i < g_size; ++i) { const float v = std::fabs ((float) s[i] / 2147483648.0f); if (v > p) p = v; }
            g_peak[b.channelNum] = p;
        }
}
static void bufferSwitch (long index, ASIOBool) { onBuffer (index, nullptr); }
static ASIOTime* bufferSwitchTimeInfo (ASIOTime* t, long index, ASIOBool) { g_timeInfo = true; onBuffer (index, t); return t; }
static void sampleRateDidChange (ASIOSampleRate) {}
static long asioMessage (long sel, long value, void*, double*)
{
    if (sel == kAsioSelectorSupported) return value == kAsioSupportsTimeInfo || value == kAsioEngineVersion ? 1 : 0;
    if (sel == kAsioSupportsTimeInfo) return 1;
    if (sel == kAsioEngineVersion) return 2;
    return 0;
}

int wmain (int argc, wchar_t** argv)
{
    if (argc < 2) { std::printf ("usage: emberline-driver-test <Emberline.dll> [seconds] [buffer] [panel]\n"); return 2; }
    const int secs = argc > 2 ? _wtoi (argv[2]) : 10;
    if (argc > 3) g_size = _wtoi (argv[3]);
    QueryPerformanceFrequency (&g_f);
    CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
    HMODULE m = LoadLibraryW (argv[1]);
    if (m == nullptr) { std::printf ("FAIL load: error %lu\n", GetLastError()); return 1; }
    auto getClass = (HRESULT (STDAPICALLTYPE*) (REFCLSID, REFIID, LPVOID*)) GetProcAddress (m, "DllGetClassObject");
    auto canUnload = (HRESULT (STDAPICALLTYPE*) ()) GetProcAddress (m, "DllCanUnloadNow");
    IClassFactory* f = nullptr; IASIO* a = nullptr;
    if (getClass == nullptr || getClass (CLSID_Emberline, IID_IClassFactory, (void**) &f) != S_OK || f->CreateInstance (nullptr, CLSID_Emberline, (void**) &a) != S_OK)
    { std::printf ("FAIL create\n"); return 1; }
    f->Release();
    int fails = 0;
    auto check = [&] (bool ok, const char* what) { std::printf ("%s %s\n", ok ? "ok  " : "FAIL", what); if (! ok) ++fails; };
    char name[64] = "", err[128] = "";
    a->getDriverName (name);
    const bool inited = a->init (nullptr) == ASIOTrue;
    if (! inited) a->getErrorMessage (err);
    std::printf ("driver \"%s\" init %s %s\n", name, inited ? "ok" : "FAILED:", err);
    if (! inited) { a->Release(); FreeLibrary (m); return 1; }
    long ni = 0, no = 0, mn = 0, mx = 0, pref = 0, gran = 0;
    a->getChannels (&ni, &no); a->getBufferSize (&mn, &mx, &pref, &gran);
    check (ni == emberline::kInputs && no == emberline::kOutputs, "40 inputs, 2 outputs");
    std::printf ("buffer sizes %ld..%ld, preferred %ld\n", mn, mx, pref);
    check (a->canSampleRate (48000.0) == ASE_OK && a->setSampleRate (48000.0) == ASE_OK, "48 kHz");
    ASIOChannelInfo ci {}; ci.channel = 34; ci.isInput = ASIOTrue;
    check (a->getChannelInfo (&ci) == ASE_OK && ci.type == ASIOSTInt32LSB, "channel info (input 35, 32-bit int)");
    std::printf ("input 35 is \"%s\"\n", ci.name);
    for (long c = 0; c < ni; ++c) { ASIOBufferInfo b {}; b.isInput = ASIOTrue; b.channelNum = c; g_bi.push_back (b); }
    for (long c = 0; c < no; ++c) { ASIOBufferInfo b {}; b.isInput = ASIOFalse; b.channelNum = c; g_bi.push_back (b); }
    ASIOCallbacks cbs { bufferSwitch, sampleRateDidChange, asioMessage, bufferSwitchTimeInfo };
    check (a->createBuffers (g_bi.data(), (long) g_bi.size(), g_size, &cbs) == ASE_OK, "createBuffers (42 channels)");
    long li = 0, lo = 0; a->getLatencies (&li, &lo);
    std::printf ("reported latency: input %ld frames (%.1f ms), output %ld\n", li, li / 48.0, lo);
    LARGE_INTEGER t0, t1; QueryPerformanceCounter (&t0);
    check (a->start() == ASE_OK, "start");
    if (argc > 4 && lstrcmpiW (argv[4], L"panel") == 0) { std::printf ("settings window open for %d s\n", secs); a->controlPanel(); }
    Sleep ((DWORD) secs * 1000);
    check (a->stop() == ASE_OK, "stop");
    QueryPerformanceCounter (&t1);
    const long long callsAtStop = g_calls;                                 // counted once stop() has returned
    Sleep (100);
    check (g_calls == callsAtStop, "no callback after stop() returned");
    const double el = (double) (t1.QuadPart - t0.QuadPart) / (double) g_f.QuadPart;
    const double cps = (double) callsAtStop / el, want = 48000.0 / (double) g_size;
    std::printf ("%.0f callbacks in %.1f s = %.2f/s (expected %.2f), gaps %.2f..%.2f ms, time info %s, position errors %lld\n",
                 (double) callsAtStop, el, cps, want, g_minGapMs, g_maxGapMs, g_timeInfo ? "yes" : "no", g_posErrors);
    check (std::fabs (cps / want - 1.0) < 0.005, "steady pace: callbacks within 0.5 % of 48 kHz");
    check (g_maxGapMs < 1000.0 * g_size / 48000.0 + 3.0, "no callback more than 3 ms late");
    check (g_posErrors == 0, "sample position advances by one buffer each time");
    std::printf ("input peaks (dBFS):");
    int sounding = 0;
    for (int c = 0; c < emberline::kInputs; ++c)
    {
        const double db = g_peak[c] > 0 ? 20.0 * std::log10 (g_peak[c]) : -999.0;
        if (db > -60.0) ++sounding;
        std::printf ("%s %d:%.0f", c % 10 == 0 ? "\n " : "", c + 1, db);
    }
    std::printf ("\n%d inputs with sound\n", sounding);
    check (a->disposeBuffers() == ASE_OK, "disposeBuffers");
    a->Release();
    check (canUnload == nullptr || canUnload() == S_OK, "DLL can unload (no objects left)");
    FreeLibrary (m);
    CoUninitialize();
    std::printf ("emberline driver test: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
