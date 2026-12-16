// EMBERLINE Windows driver: the SP-16's network audio (EMBER16's EMBERLINE / VBAN) as an ASIO input device, for hosts
// that combine devices (VB-Audio Matrix, Voicemeeter, ...). The driver receives the network audio itself, with the same
// receiver as the EMBERLINE Bridge (Source/Receiver.h: jitter buffer, resampling to this device's rate, one clock per
// SP-16), and is paced by its own steady clock thread like hardware: every buffer period it fills the input buffers and
// calls the host's bufferSwitch.
//
// In-process rules (this runs inside someone else's audio app): nothing in DllMain but the module handle, no GUI, no
// locks or allocation on the clock thread's audio path, the thread joined before stop() returns, every COM entry point
// guarded. Built with the Steinberg ASIO SDK under its GPLv3 option; ASIO is a trademark of Steinberg Media
// Technologies GmbH. AGPL-3.0, as the Bridge.
#include "JuceHeader.h"
#include "../../Source/Receiver.h"
#include "EmberlineDriver.h"
#include <objbase.h>
#include <mmsystem.h>
#include <avrt.h>
#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"
#include <atomic>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "avrt.lib")

static HMODULE g_module = nullptr;
static std::atomic<long> g_objects { 0 }, g_locks { 0 };

namespace
{
const char* channelName (int c, bool input)
{
    static char names[emberline::kInputs][32];
    static bool made = false;
    if (! made)
    {
        for (int i = 0; i < emberline::kInputs; ++i)
        {
            const char* side = i % 2 ? "R" : "L";
            if (i < 2) wsprintfA (names[i], "Master %s", side);
            else if (i < 34) wsprintfA (names[i], "Track %d %s", (i - 2) / 2 + 1, side);
            else if (i < 36) wsprintfA (names[i], "FX Return %s", side);
            else if (i < 38) wsprintfA (names[i], "Phones %s", side);
            else wsprintfA (names[i], "Input %s", side);
        }
        made = true;
    }
    if (! input) return c == 0 ? "Unused L" : "Unused R";
    return c >= 0 && c < emberline::kInputs ? names[c] : "";
}

// SP-16 streams onto the 40 inputs, in the Mac device's / Bridge's order (every pair on)
void layOut (bridge::Receiver& rx)
{
    for (auto& s : rx.streams())
    {
        int first = -1;
        if (s->name == "SP16-MASTER" || s->name == "SP16-OUTS") first = 0;
        else if (s->name.startsWith ("SP16-T") && s->name.substring (6, 8).getIntValue() > 0) first = 2 * s->name.substring (6, 8).getIntValue();
        else if (s->name == "SP16-BUSES") first = 34;
        if (first >= 0 && s->outFirst.load() != first) s->outFirst.store (first);
    }
}

double readReceiveMs()
{
    DWORD v = 0, size = sizeof v, type = 0;
    HKEY k = nullptr;
    double ms = 5.0;
    if (RegOpenKeyExA (HKEY_CURRENT_USER, "Software\\EMBER16\\EMBERLINE", 0, KEY_READ, &k) == ERROR_SUCCESS)
    {
        if (RegQueryValueExA (k, "ReceiveMs", nullptr, &type, (LPBYTE) &v, &size) == ERROR_SUCCESS && type == REG_DWORD && v >= 2 && v <= 200) ms = (double) v;
        RegCloseKey (k);
    }
    return ms;
}
} // namespace

class EmberlineDriver final : public IASIO
{
public:
    EmberlineDriver() { ++g_objects; }
    virtual ~EmberlineDriver() { shutdown(); --g_objects; }

    // IUnknown (ASIO hosts ask for the driver's own CLSID as the interface)
    HRESULT STDMETHODCALLTYPE QueryInterface (REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == CLSID_Emberline) { *ppv = static_cast<IASIO*> (this); AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG) ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { const long r = --refs; if (r == 0) delete this; return (ULONG) r; }

    // IASIO
    ASIOBool init (void*) override
    {
        try
        {
            if (rx == nullptr)
            {
                rx = std::make_unique<bridge::Receiver>();
                if (! rx->listening())
                {
                    setError ("UDP port 6980 is in use: turn off VBAN in VB-Audio Matrix / Voicemeeter, or close the EMBERLINE Bridge.");
                    rx.reset();
                    return ASIOFalse;
                }
                layoutThread = std::thread ([this] { layoutLoop(); });
            }
            return ASIOTrue;
        }
        catch (...) { setError ("EMBERLINE could not start its network receiver."); rx.reset(); return ASIOFalse; }
    }
    void getDriverName (char* name) override { lstrcpynA (name, EMBERLINE_DRIVER_NAME, 32); }
    long getDriverVersion() override { return 1; }
    void getErrorMessage (char* s) override { lstrcpynA (s, error, 124); }
    ASIOError start() override
    {
        if (cb == nullptr || bufSize <= 0) return ASE_NotPresent;
        if (running.load()) return ASE_OK;
        running.store (true);
        samplePos = 0; switches = 0;
        clock = std::thread ([this] { clockLoop(); });
        return ASE_OK;
    }
    ASIOError stop() override
    {
        running.store (false);
        if (clock.joinable()) clock.join();                    // no callback after stop() returns
        return ASE_OK;
    }
    ASIOError getChannels (long* in, long* out) override { if (in) *in = emberline::kInputs; if (out) *out = emberline::kOutputs; return ASE_OK; }
    ASIOError getLatencies (long* in, long* out) override
    {
        const long b = bufSize > 0 ? bufSize : 128;
        if (in) *in = b + (long) std::lround (receiveMs * 0.001 * rate);  // a period + the receive buffer
        if (out) *out = b;
        return ASE_OK;
    }
    ASIOError getBufferSize (long* minS, long* maxS, long* pref, long* gran) override
    {
        if (minS) *minS = 32; if (maxS) *maxS = 2048; if (pref) *pref = 128; if (gran) *gran = -1;   // powers of two
        return ASE_OK;
    }
    ASIOError canSampleRate (ASIOSampleRate r) override { return r == 44100.0 || r == 48000.0 || r == 88200.0 || r == 96000.0 ? ASE_OK : ASE_NoClock; }
    ASIOError getSampleRate (ASIOSampleRate* r) override { if (r) *r = rate; return ASE_OK; }
    ASIOError setSampleRate (ASIOSampleRate r) override
    {
        if (canSampleRate (r) != ASE_OK) return ASE_NoClock;
        if (r == rate) return ASE_OK;
        const bool was = running.load();
        if (was) stop();
        rate = r;
        if (was) start();
        if (cb != nullptr && cb->sampleRateDidChange != nullptr) cb->sampleRateDidChange (rate);
        return ASE_OK;
    }
    ASIOError getClockSources (ASIOClockSource* c, long* n) override
    {
        if (c == nullptr || n == nullptr || *n < 1) return ASE_InvalidParameter;
        c->index = 0; c->associatedChannel = -1; c->associatedGroup = -1; c->isCurrentSource = ASIOTrue;
        lstrcpynA (c->name, "Internal (network)", 32);
        *n = 1; return ASE_OK;
    }
    ASIOError setClockSource (long ref) override { return ref == 0 ? ASE_OK : ASE_InvalidParameter; }
    ASIOError getSamplePosition (ASIOSamples* pos, ASIOTimeStamp* ts) override
    {
        if (! running.load()) return ASE_SPNotAdvancing;
        const auto p = lastPos.load(); const auto t = lastTimeNs.load();
        if (pos) { pos->hi = (unsigned long) (p >> 32); pos->lo = (unsigned long) (p & 0xffffffffu); }
        if (ts) { ts->hi = (unsigned long) (t >> 32); ts->lo = (unsigned long) (t & 0xffffffffu); }
        return ASE_OK;
    }
    ASIOError getChannelInfo (ASIOChannelInfo* info) override
    {
        if (info == nullptr) return ASE_InvalidParameter;
        const bool in = info->isInput != ASIOFalse;
        if (info->channel < 0 || info->channel >= (in ? emberline::kInputs : emberline::kOutputs)) return ASE_InvalidParameter;
        info->isActive = ASIOFalse;
        for (auto& b : bufs) if (b.input == in && b.channel == info->channel) info->isActive = ASIOTrue;
        info->channelGroup = 0; info->type = ASIOSTInt32LSB;
        lstrcpynA (info->name, channelName ((int) info->channel, in), 32);
        return ASE_OK;
    }
    ASIOError createBuffers (ASIOBufferInfo* infos, long num, long size, ASIOCallbacks* callbacks) override
    {
        if (infos == nullptr || callbacks == nullptr || num <= 0 || size < 16 || size > 8192) return ASE_InvalidParameter;
        if (running.load()) stop();
        disposeBuffers();
        try
        {
            for (long i = 0; i < num; ++i)
            {
                const bool in = infos[i].isInput != ASIOFalse;
                if (infos[i].channelNum < 0 || infos[i].channelNum >= (in ? emberline::kInputs : emberline::kOutputs)) { disposeBuffers(); return ASE_InvalidParameter; }
                Buf b; b.input = in; b.channel = (int) infos[i].channelNum;
                b.mem[0].assign ((size_t) size, 0); b.mem[1].assign ((size_t) size, 0);
                bufs.push_back (std::move (b));
            }
            for (long i = 0; i < num; ++i) { infos[i].buffers[0] = bufs[(size_t) i].mem[0].data(); infos[i].buffers[1] = bufs[(size_t) i].mem[1].data(); }
            scratch.assign ((size_t) emberline::kInputs, std::vector<float> ((size_t) size, 0.0f));
            scratchPtr.clear(); for (auto& s : scratch) scratchPtr.push_back (s.data());
        }
        catch (...) { disposeBuffers(); return ASE_HWMalfunction; }
        bufSize = size; cb = callbacks;
        timeInfo = cb->asioMessage != nullptr && cb->asioMessage (kAsioSelectorSupported, kAsioSupportsTimeInfo, nullptr, nullptr) == 1
                   && cb->asioMessage (kAsioSupportsTimeInfo, 0, nullptr, nullptr) == 1;
        return ASE_OK;
    }
    ASIOError disposeBuffers() override
    {
        if (running.load()) stop();
        bufs.clear(); cb = nullptr; bufSize = 0;
        return ASE_OK;
    }
    ASIOError controlPanel() override { return ASE_NotPresent; }
    ASIOError future (long selector, void*) override
    {
        if (selector == kAsioCanTimeInfo || selector == kAsioCanTimeCode) return selector == kAsioCanTimeInfo ? ASE_SUCCESS : ASE_NotPresent;
        return ASE_NotPresent;
    }
    ASIOError outputReady() override { return ASE_NotPresent; }

private:
    struct Buf { bool input = true; int channel = 0; std::vector<int32_t> mem[2]; };
    std::atomic<long> refs { 1 };
    std::unique_ptr<bridge::Receiver> rx;
    std::vector<Buf> bufs;
    std::vector<std::vector<float>> scratch;
    std::vector<float*> scratchPtr;
    ASIOCallbacks* cb = nullptr;
    long bufSize = 0;
    double rate = 48000.0, receiveMs = readReceiveMs();
    bool timeInfo = false;
    std::atomic<bool> running { false }, layoutRun { true };
    std::thread clock, layoutThread;
    long long samplePos = 0, switches = 0;
    std::atomic<long long> lastPos { 0 }, lastTimeNs { 0 };
    std::atomic<long long> lateCount { 0 }, maxLateUs { 0 };
    char error[124] = "";
    ASIOTime asioTime {};

    void setError (const char* e) { lstrcpynA (error, e, 124); }
    void shutdown()
    {
        stop();
        layoutRun.store (false);
        if (layoutThread.joinable()) layoutThread.join();
        disposeBuffers();
        rx.reset();
    }

    // background: keep the streams on their inputs, and every ~2 s a line of numbers in %APPDATA%\EMBERLINE\driver.log
    void layoutLoop()
    {
        auto log = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("EMBERLINE").getChildFile ("driver.log");
        log.getParentDirectory().createDirectory();
        if (log.getSize() > 1000000) log.moveFileTo (log.getSiblingFile ("driver.old.log"));
        log.appendText (juce::Time::getCurrentTime().toString (true, true, true, true) + " | EMBERLINE driver loaded, receive buffer "
                        + juce::String (receiveMs, 1) + " ms\n");
        int tick = 0;
        while (layoutRun.load())
        {
            if (rx != nullptr) layOut (*rx);
            Sleep (200);
            if (++tick % 10 == 0 && rx != nullptr && running.load())
            {
                juce::String line;
                line << juce::Time::getCurrentTime().toString (true, true, true, true) << " | rate " << rate << " block " << bufSize
                     << " switches " << switches << " late " << lateCount.load() << " max late " << maxLateUs.load() / 1000.0 << " ms"
                     << " | measured " << juce::String (rx->devRateNow.load(), 1) << " burst " << juce::String (rx->devBurstMs.load(), 1) << " ms";
                for (auto& s : rx->streams())
                    if (s->alive())
                        line << " | " << s->name << " fill " << juce::String (s->fillMs.load(), 1) << " ppm " << juce::String (s->ratioPpm.load(), 0)
                             << " gaps " << s->underruns.load() << " resync " << s->resyncs.load() << " lost " << s->lost.load();
                log.appendText (line + "\n");
            }
        }
    }

    // the device clock: a steady pace from the performance counter, one buffer period per step (never drifting: each
    // deadline is computed from the start, not from the last wake-up)
    void clockLoop()
    {
        // Windows 11 throttles timers of processes it deems in the background (an occluded or minimised host window,
        // a console): ask for full speed and honoured timer resolution, as pro audio apps do (measured on WORK-STUDIO:
        // without it the clock woke up to 12 ms late, 41.5 kHz instead of 48)
        {
            THREAD_POWER_THROTTLING_STATE t {};
            t.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION; t.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED; t.StateMask = 0;
            SetThreadInformation (GetCurrentThread(), ThreadPowerThrottling, &t, sizeof t);
            PROCESS_POWER_THROTTLING_STATE p {};
            p.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
            p.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 0x4 /* PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION */;
            p.StateMask = 0;
            SetProcessInformation (GetCurrentProcess(), ProcessPowerThrottling, &p, sizeof p);
        }
        timeBeginPeriod (1);
        DWORD task = 0;
        HANDLE mm = AvSetMmThreadCharacteristicsA ("Pro Audio", &task);
        if (mm != nullptr) AvSetMmThreadPriority (mm, AVRT_PRIORITY_CRITICAL);
        else SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HANDLE timer = CreateWaitableTimerExW (nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (timer == nullptr) timer = CreateWaitableTimerW (nullptr, FALSE, nullptr);
        LARGE_INTEGER f, q0; QueryPerformanceFrequency (&f); QueryPerformanceCounter (&q0);
        const long long tgt0Ns = (long long) timeGetTime() * 1000000LL;     // ASIO system time: timeGetTime() based, ns
        const double periodTicks = (double) bufSize / rate * (double) f.QuadPart;
        long long k = 0;
        while (running.load())
        {
            const long long due = q0.QuadPart + (long long) std::llround ((double) (k + 1) * periodTicks);
            for (;;)
            {
                LARGE_INTEGER now; QueryPerformanceCounter (&now);
                const long long left = due - now.QuadPart;
                if (left <= 0) break;
                const long long leftUs = left * 1000000LL / f.QuadPart;
                // no busy-waiting: MMCSS demotes a "Pro Audio" thread that burns CPU (measured: 12 ms stalls, ~12 a
                // second, on the desktop only). The high-resolution timer wakes us at the deadline; within 0.2 ms of
                // it we fire (a hair early is harmless: the pace stays tied to the start, not to the last wake-up)
                if (leftUs <= 200) break;
                if (timer != nullptr)
                {
                    LARGE_INTEGER rel; rel.QuadPart = -(long long) ((leftUs - 100) * 10);    // 100 ns units, relative
                    SetWaitableTimer (timer, &rel, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject (timer, 50);
                }
                else Sleep (1);
                if (! running.load()) break;
            }
            if (! running.load()) break;
            LARGE_INTEGER now; QueryPerformanceCounter (&now);
            const long long lateUs = (now.QuadPart - due) * 1000000LL / f.QuadPart;
            if (lateUs > maxLateUs.load()) maxLateUs.store (lateUs);
            if (lateUs > 1000000LL * 4 * bufSize / (long long) rate)
            {   // far behind (the PC stalled): skip ahead instead of firing a burst of buffers
                ++lateCount;
                k = (long long) ((double) (now.QuadPart - q0.QuadPart) / periodTicks);
                continue;
            }
            const long index = (long) (switches & 1);
            fill (index);
            const long long nowNs = tgt0Ns + (now.QuadPart - q0.QuadPart) * 1000000000LL / f.QuadPart;
            lastPos.store (samplePos); lastTimeNs.store (nowNs);
            if (timeInfo && cb->bufferSwitchTimeInfo != nullptr)
            {
                asioTime = {};
                auto& ti = asioTime.timeInfo;
                ti.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid;
                ti.sampleRate = rate; ti.speed = 1.0;
                ti.samplePosition.hi = (unsigned long) ((unsigned long long) samplePos >> 32); ti.samplePosition.lo = (unsigned long) (samplePos & 0xffffffffLL);
                ti.systemTime.hi = (unsigned long) ((unsigned long long) nowNs >> 32); ti.systemTime.lo = (unsigned long) (nowNs & 0xffffffffLL);
                cb->bufferSwitchTimeInfo (&asioTime, index, ASIOTrue);
            }
            else cb->bufferSwitch (index, ASIOTrue);
            samplePos += bufSize; ++switches; ++k;
        }
        if (timer != nullptr) CloseHandle (timer);
        timeEndPeriod (1);
        if (mm != nullptr) AvRevertMmThreadCharacteristics (mm);
    }

    // one buffer period of the SP-16 into the input buffers of half `index` (outputs are ignored)
    void fill (long index)
    {
        const int n = (int) bufSize;
        for (auto& s : scratch) std::fill (s.begin(), s.begin() + n, 0.0f);
        rx->render (scratchPtr.data(), emberline::kInputs, n, rate, receiveMs);
        for (auto& b : bufs)
        {
            if (! b.input) continue;
            const float* src = scratch[(size_t) b.channel].data();
            int32_t* dst = b.mem[index].data();
            for (int i = 0; i < n; ++i)
            {
                const float x = src[i] > 1.0f ? 1.0f : src[i] < -1.0f ? -1.0f : src[i];
                dst[i] = (int32_t) std::lrint ((double) x * 2147483647.0);
            }
        }
    }
};

// -- COM plumbing: class factory, registration
class Factory final : public IClassFactory
{
public:
    HRESULT STDMETHODCALLTYPE QueryInterface (REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { ++g_locks; return 2; }
    ULONG STDMETHODCALLTYPE Release() override { --g_locks; return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance (IUnknown* outer, REFIID riid, void** ppv) override
    {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (outer != nullptr) return CLASS_E_NOAGGREGATION;
        EmberlineDriver* d = nullptr;
        try { d = new EmberlineDriver(); } catch (...) { return E_OUTOFMEMORY; }
        const HRESULT hr = d->QueryInterface (riid, ppv);
        d->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer (BOOL lock) override { if (lock) ++g_locks; else --g_locks; return S_OK; }
};
static Factory g_factory;

static bool setKey (HKEY root, const char* path, const char* name, const char* value)
{
    HKEY k = nullptr;
    if (RegCreateKeyExA (root, path, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const bool ok = RegSetValueExA (k, name, 0, REG_SZ, (const BYTE*) value, (DWORD) lstrlenA (value) + 1) == ERROR_SUCCESS;
    RegCloseKey (k);
    return ok;
}

extern "C" BOOL WINAPI DllMain (HINSTANCE h, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) { g_module = h; DisableThreadLibraryCalls (h); }
    return TRUE;
}
STDAPI DllGetClassObject (REFCLSID clsid, REFIID riid, LPVOID* ppv)
{
    if (ppv == nullptr) return E_POINTER;
    *ppv = nullptr;
    if (clsid != CLSID_Emberline) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface (riid, ppv);
}
STDAPI DllCanUnloadNow() { return g_objects.load() == 0 && g_locks.load() == 0 ? S_OK : S_FALSE; }
STDAPI DllRegisterServer()
{
    char path[MAX_PATH] = "";
    if (GetModuleFileNameA (g_module, path, MAX_PATH) == 0) return E_FAIL;
    const bool ok = setKey (HKEY_CLASSES_ROOT, "CLSID\\" EMBERLINE_CLSID_STRING, nullptr, EMBERLINE_DRIVER_NAME)
                 && setKey (HKEY_CLASSES_ROOT, "CLSID\\" EMBERLINE_CLSID_STRING "\\InprocServer32", nullptr, path)
                 && setKey (HKEY_CLASSES_ROOT, "CLSID\\" EMBERLINE_CLSID_STRING "\\InprocServer32", "ThreadingModel", "Apartment")
                 && setKey (HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO\\" EMBERLINE_DRIVER_NAME, "CLSID", EMBERLINE_CLSID_STRING)
                 && setKey (HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO\\" EMBERLINE_DRIVER_NAME, "Description", EMBERLINE_DRIVER_NAME);
    return ok ? S_OK : E_FAIL;   // (SELFREG_E_CLASS would need olectl.h)
}
STDAPI DllUnregisterServer()
{
    RegDeleteKeyA (HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO\\" EMBERLINE_DRIVER_NAME);
    RegDeleteKeyA (HKEY_CLASSES_ROOT, "CLSID\\" EMBERLINE_CLSID_STRING "\\InprocServer32");
    RegDeleteKeyA (HKEY_CLASSES_ROOT, "CLSID\\" EMBERLINE_CLSID_STRING);
    return S_OK;
}
