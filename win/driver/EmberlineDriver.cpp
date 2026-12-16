// EMBERLINE Windows driver: the SP-16's network audio (EMBER16's EMBERLINE / VBAN) as an ASIO input device, for hosts
// that combine devices (VB-Audio Matrix, Voicemeeter, ...). The driver receives the network audio itself, with the same
// receiver as the EMBERLINE Bridge (Source/Receiver.h: jitter buffer, resampling to this device's rate, one clock per
// SP-16), and is paced like hardware: by a real output device's clock through WASAPI (it plays silence into it), or a
// timer if none opens. Every buffer period it fills the input buffers and calls the host's bufferSwitch.
//
// In-process rules (this runs inside someone else's audio app): nothing in DllMain but the module handle, no GUI, no
// locks or allocation on the clock thread's audio path, the thread joined before stop() returns, every COM entry point
// guarded. Built with the Steinberg ASIO SDK under its GPLv3 option; ASIO is a trademark of Steinberg Media
// Technologies GmbH. AGPL-3.0, as the Bridge.
#define EMBERLINE_FAST_RESAMPLER 1
#include "JuceHeader.h"
#include "../../Source/Receiver.h"
#include "EmberlineDriver.h"
#include <objbase.h>
#include <mmsystem.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propsys.h>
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
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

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

// HKCU\Software\EMBER16\EMBERLINE: ClockMode (DWORD, 0 = WASAPI device clock, 1 = timer), ClockDevice (string: part of
// the name of the output that sets the pace; empty = the default output, or the first real one)
DWORD readDword (const char* name, DWORD fallback)
{
    DWORD v = 0, size = sizeof v, type = 0;
    HKEY k = nullptr;
    DWORD r = fallback;
    if (RegOpenKeyExA (HKEY_CURRENT_USER, "Software\\EMBER16\\EMBERLINE", 0, KEY_READ, &k) == ERROR_SUCCESS)
    {
        if (RegQueryValueExA (k, name, nullptr, &type, (LPBYTE) &v, &size) == ERROR_SUCCESS && type == REG_DWORD) r = v;
        RegCloseKey (k);
    }
    return r;
}
juce::String readString (const char* name)
{
    char buf[256] = ""; DWORD size = sizeof buf - 1, type = 0;
    HKEY k = nullptr;
    juce::String r;
    if (RegOpenKeyExA (HKEY_CURRENT_USER, "Software\\EMBER16\\EMBERLINE", 0, KEY_READ, &k) == ERROR_SUCCESS)
    {
        if (RegQueryValueExA (k, name, nullptr, &type, (LPBYTE) buf, &size) == ERROR_SUCCESS && type == REG_SZ) r = juce::String (buf).trim();
        RegCloseKey (k);
    }
    return r;
}

// virtual / loopback outputs never set the pace: VB-Audio Matrix's own devices would make the driver wait on the host
// that waits on the driver
bool isVirtualOutput (const juce::String& n)
{
    for (auto* v : { "VB-Audio", "VAIO", "Voicemeeter", "CABLE", "Matrix", "EMBERLINE", "Virtual" })
        if (n.containsIgnoreCase (v)) return true;
    return false;
}

template <typename T> struct Com
{
    T* p = nullptr;
    ~Com() { if (p != nullptr) p->Release(); }
    T* operator->() const { return p; }
    T** put() { if (p != nullptr) { p->Release(); p = nullptr; } return &p; }
};
bool writeDword (const char* name, DWORD v)
{
    HKEY k = nullptr;
    if (RegCreateKeyExA (HKEY_CURRENT_USER, "Software\\EMBER16\\EMBERLINE", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const bool ok = RegSetValueExA (k, name, 0, REG_DWORD, (const BYTE*) &v, sizeof v) == ERROR_SUCCESS;
    RegCloseKey (k);
    return ok;
}
bool writeString (const char* name, const juce::String& v)
{
    HKEY k = nullptr;
    if (RegCreateKeyExA (HKEY_CURRENT_USER, "Software\\EMBER16\\EMBERLINE", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const char* t = v.toRawUTF8();
    const bool ok = RegSetValueExA (k, name, 0, REG_SZ, (const BYTE*) t, (DWORD) lstrlenA (t) + 1) == ERROR_SUCCESS;
    RegCloseKey (k);
    return ok;
}

// the real outputs (what the clock can follow), by friendly name; the caller has COM initialised
juce::StringArray realOutputs()
{
    juce::StringArray names;
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED (CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator), (void**) &en))) return names;
    IMMDeviceCollection* all = nullptr; UINT count = 0;
    if (SUCCEEDED (en->EnumAudioEndpoints (eRender, DEVICE_STATE_ACTIVE, &all))) all->GetCount (&count);
    static const PROPERTYKEY kName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
    for (UINT i = 0; i < count; ++i)
    {
        IMMDevice* d = nullptr;
        if (FAILED (all->Item (i, &d))) continue;
        IPropertyStore* ps = nullptr;
        if (SUCCEEDED (d->OpenPropertyStore (STGM_READ, &ps)))
        {
            PROPVARIANT v; PropVariantInit (&v);
            if (SUCCEEDED (ps->GetValue (kName, &v)) && v.vt == VT_LPWSTR)
            {
                const juce::String n (v.pwszVal);
                if (! isVirtualOutput (n)) names.addIfNotAlreadyThere (n);
            }
            PropVariantClear (&v); ps->Release();
        }
        d->Release();
    }
    if (all) all->Release();
    en->Release();
    names.sort (true);
    return names;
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
        receiveMs = readReceiveMs();                            // the settings window may have changed it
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
        // BufferSize (DWORD, HKCU\Software\EMBER16\EMBERLINE): offered as the only size, so hosts without a way to pick
        // one (VB-Audio Matrix asks the driver's control panel) use it. Default 128.
        DWORD b = readDword ("BufferSize", 128);
        if (b < 32 || b > 2048) b = 128;
        if (minS) *minS = (long) b; if (maxS) *maxS = (long) b; if (pref) *pref = (long) b; if (gran) *gran = 0;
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
    // [panel] the settings window: its own thread and message loop, so the host's UI never waits on it
    ASIOError controlPanel() override
    {
        if (HWND w = panelWnd.load()) { ShowWindow (w, SW_SHOWNORMAL); SetForegroundWindow (w); return ASE_OK; }
        if (panelThread.joinable()) panelThread.join();
        try { panelThread = std::thread ([this] { panelLoop(); }); } catch (...) { return ASE_HWMalfunction; }
        return ASE_OK;
    }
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
    std::atomic<long long> fillUsSum { 0 }, fillUsMax { 0 };
    std::atomic<long long> hostUsSum { 0 }, hostUsMax { 0 }, hostCalls { 0 }, dryTicks { 0 };   // [diag] time in the host's bufferSwitch; clock output ran empty
    char error[124] = "";
    char clockInfo[1024] = "";                 // what paces the driver (clock thread writes, then bumps clockInfoSeq)
    std::atomic<int> clockInfoSeq { 0 };
    LARGE_INTEGER qpf {}, qpc0 {};
    long long tgt0Ns = 0;
    bool usingMmcss = false;
    std::thread panelThread;
    std::atomic<HWND> panelWnd { nullptr };
    HWND pBuf = nullptr, pCush = nullptr, pClock = nullptr, pStatus = nullptr, pNote = nullptr;
    HFONT pFont = nullptr, pBold = nullptr;
    long long pLastSwitches = 0; double pLastT = 0.0;
    static constexpr int kBufSizes[] = { 64, 128, 256, 512, 1024 };
    static constexpr int kCushions[] = { 5, 10, 15, 20, 30, 40 };

    enum { idBuf = 101, idCush, idClock, idStatus, idApply, idClose, idNote, idTimer = 1 };

    static LRESULT CALLBACK panelProc (HWND h, UINT m, WPARAM wp, LPARAM lp)
    {
        if (m == WM_NCCREATE) SetWindowLongPtrW (h, GWLP_USERDATA, (LONG_PTR) ((CREATESTRUCTW*) lp)->lpCreateParams);
        auto* self = (EmberlineDriver*) GetWindowLongPtrW (h, GWLP_USERDATA);
        if (self != nullptr)
        {
            switch (m)
            {
                case WM_CREATE: self->panelBuild (h); return 0;
                case WM_TIMER: self->panelStatus(); return 0;
                case WM_COMMAND:
                    if (LOWORD (wp) == idApply) { self->panelApply(); return 0; }
                    if (LOWORD (wp) == idClose || LOWORD (wp) == IDCANCEL) { DestroyWindow (h); return 0; }
                    break;
                case WM_CTLCOLORSTATIC: SetBkMode ((HDC) wp, TRANSPARENT); return (LRESULT) GetSysColorBrush (COLOR_WINDOW);
                case WM_CLOSE: DestroyWindow (h); return 0;
                case WM_DESTROY: KillTimer (h, idTimer); self->panelWnd.store (nullptr); PostQuitMessage (0); return 0;
                default: break;
            }
        }
        if (m == WM_DESTROY) PostQuitMessage (0);                                 // cut loose from a deleted driver
        return DefWindowProcW (h, m, wp, lp);
    }

    void panelLoop()
    {
        const bool com = SUCCEEDED (CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED));
        static const wchar_t* cls = L"EmberlineDriverSettings";
        WNDCLASSEXW wc { sizeof wc };
        wc.lpfnWndProc = panelProc; wc.hInstance = g_module; wc.lpszClassName = cls;
        wc.hCursor = LoadCursor (nullptr, IDC_ARROW); wc.hbrBackground = GetSysColorBrush (COLOR_WINDOW);
        RegisterClassExW (&wc);                                                   // fails harmlessly when registered
        RECT r { 0, 0, 520, 470 };
        AdjustWindowRectEx (&r, WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, WS_EX_DLGMODALFRAME);
        HWND h = CreateWindowExW (WS_EX_DLGMODALFRAME, cls, L"EMBERLINE settings", WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                  CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, g_module, this);
        // after this point the loop must not touch the driver object: the host may delete it during a reset request
        HFONT f1 = pFont, f2 = pBold; pFont = nullptr; pBold = nullptr;
        if (h != nullptr)
        {
            panelWnd.store (h);
            ShowWindow (h, SW_SHOWNORMAL); SetForegroundWindow (h);
            MSG msg;
            while (GetMessageW (&msg, nullptr, 0, 0) > 0)
                if (! IsDialogMessageW (h, &msg)) { TranslateMessage (&msg); DispatchMessageW (&msg); }
        }
        if (f1) DeleteObject (f1);
        if (f2) DeleteObject (f2);
        if (com) CoUninitialize();
    }

    HWND panelCtl (HWND p, const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int hgt, int id, HFONT f)
    {
        HWND c = CreateWindowExW (0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, hgt, p, (HMENU) (INT_PTR) id, g_module, nullptr);
        SendMessageW (c, WM_SETFONT, (WPARAM) f, TRUE);
        return c;
    }

    void panelBuild (HWND h)
    {
        pFont = CreateFontW (-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        pBold = CreateFontW (-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HFONT mono = pFont;
        const int lx = 20, cx = 200, cw = 300;
        panelCtl (h, L"STATIC", L"The SP-16's network audio (EMBERLINE) as 40 inputs.", 0, lx, 14, 480, 20, -1, pFont);

        panelCtl (h, L"STATIC", L"Buffer size", 0, lx, 52, 170, 20, -1, pBold);
        pBuf = panelCtl (h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, cx, 48, cw, 200, idBuf, pFont);
        const int bufNow = (int) readDword ("BufferSize", 128);
        for (int i = 0; i < 5; ++i)
        {
            const juce::String t = juce::String (kBufSizes[i]) + " samples (" + juce::String (kBufSizes[i] * 1000.0 / rate, 1) + " ms)";
            SendMessageW (pBuf, CB_ADDSTRING, 0, (LPARAM) t.toWideCharPointer());
            if (kBufSizes[i] == bufNow) SendMessageW (pBuf, CB_SETCURSEL, i, 0);
        }
        if (SendMessageW (pBuf, CB_GETCURSEL, 0, 0) < 0) SendMessageW (pBuf, CB_SETCURSEL, 1, 0);

        panelCtl (h, L"STATIC", L"Network cushion", 0, lx, 90, 170, 20, -1, pBold);
        pCush = panelCtl (h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, cx, 86, cw, 200, idCush, pFont);
        const int cushNow = (int) std::lround (readReceiveMs());
        for (int i = 0; i < 6; ++i)
        {
            const juce::String t = juce::String (kCushions[i]) + " ms" + (kCushions[i] == 10 ? "  (recommended)" : "");
            SendMessageW (pCush, CB_ADDSTRING, 0, (LPARAM) t.toWideCharPointer());
            if (kCushions[i] == cushNow) SendMessageW (pCush, CB_SETCURSEL, i, 0);
        }
        if (SendMessageW (pCush, CB_GETCURSEL, 0, 0) < 0) SendMessageW (pCush, CB_SETCURSEL, 1, 0);
        panelCtl (h, L"STATIC", L"More rides out network hiccups; less is quicker. Raise it if you hear gaps.", 0, cx, 114, cw, 36, -1, pFont);

        panelCtl (h, L"STATIC", L"Clock", 0, lx, 160, 170, 20, -1, pBold);
        pClock = panelCtl (h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, cx, 156, cw, 240, idClock, pFont);
        SendMessageW (pClock, CB_ADDSTRING, 0, (LPARAM) L"Automatic (the default output)");
        const juce::String want = readString ("ClockDevice");
        int sel = 0;
        const auto outs = realOutputs();
        for (int i = 0; i < outs.size(); ++i)
        {
            SendMessageW (pClock, CB_ADDSTRING, 0, (LPARAM) outs[i].toWideCharPointer());
            if (want.isNotEmpty() && sel == 0 && outs[i].containsIgnoreCase (want)) sel = i + 1;
        }
        SendMessageW (pClock, CB_SETCURSEL, sel, 0);
        panelCtl (h, L"STATIC", L"An output this app is not also using through ASIO (e.g. the motherboard's), so its pace is exact.", 0, cx, 184, cw, 36, -1, pFont);

        panelCtl (h, L"STATIC", L"Now", 0, lx, 232, 170, 20, -1, pBold);
        pStatus = panelCtl (h, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_BORDER, lx, 256, 480, 150, idStatus, mono);

        pNote = panelCtl (h, L"STATIC", L"", 0, lx, 424, 280, 36, idNote, pFont);
        panelCtl (h, L"BUTTON", L"Apply", BS_DEFPUSHBUTTON | WS_TABSTOP, 310, 424, 90, 30, idApply, pFont);
        panelCtl (h, L"BUTTON", L"Close", BS_PUSHBUTTON | WS_TABSTOP, 410, 424, 90, 30, idClose, pFont);
        pLastSwitches = switches; pLastT = juce::Time::getMillisecondCounterHiRes();
        panelStatus();
        SetTimer (h, idTimer, 500, nullptr);
    }

    void panelStatus()
    {
        if (pStatus == nullptr) return;
        juce::String t;
        const double now = juce::Time::getMillisecondCounterHiRes();
        const long long sw = switches;
        const double perSec = now > pLastT + 100.0 ? (double) (sw - pLastSwitches) * 1000.0 / (now - pLastT) : 0.0;
        pLastSwitches = sw; pLastT = now;
        juce::String clock (clockInfo);
        if (clock.contains ("chosen ")) clock = clock.fromFirstOccurrenceOf ("chosen ", false, false);
        if (! running.load()) t << "Not running (the host has not started the driver).\r\n";
        else
        {
            t << "Clock: " << clock.upToFirstOccurrenceOf (", buffer", false, false) << "\r\n";
            t << "Pace " << juce::String (rx != nullptr ? rx->devRateNow.load() : 0.0, 0) << " Hz, "
              << juce::String (perSec, 0) << " buffers/s of " << juce::String (rate / juce::jmax (1L, bufSize), 0)
              << ", work " << juce::String (hostCalls.load() > 0 ? fillUsSum.load() / 1000.0 / hostCalls.load() : 0.0, 2)
              << " ms of " << juce::String (bufSize * 1000.0 / rate, 2) << " per buffer\r\n";
        }
        if (rx != nullptr)
        {
            bool any = false;
            for (auto& s : rx->streams())
            {
                if (! s->alive()) continue;
                if (! any) { t << "\r\n"; any = true; }
                t << s->name.paddedRight (' ', 13) << " cushion " << juce::String (s->fillMs.load(), 1).paddedLeft (' ', 5) << " ms   gaps "
                  << s->underruns.load() << "   lost " << s->lost.load();
                if (s->leader == nullptr && s->groupLag.load() > 0) t << "   (last stream " << juce::String (s->groupLag.load() * 1000.0 / s->inRate, 1) << " ms behind)";
                t << "\r\n";
            }
            if (! any) t << "\r\nNo SP-16 audio. On the SP-16: UTILITY > NETWORK AUDIO, SEND TO this computer.\r\n";
        }
        // keep the scroll position while it updates
        const int first = (int) SendMessageW (pStatus, EM_GETFIRSTVISIBLELINE, 0, 0);
        SetWindowTextW (pStatus, t.toWideCharPointer());
        SendMessageW (pStatus, EM_LINESCROLL, 0, first);
    }

    void panelApply()
    {
        const int b = (int) SendMessageW (pBuf, CB_GETCURSEL, 0, 0), c = (int) SendMessageW (pCush, CB_GETCURSEL, 0, 0);
        const int k = (int) SendMessageW (pClock, CB_GETCURSEL, 0, 0);
        bool ok = true;
        if (b >= 0) ok = writeDword ("BufferSize", (DWORD) kBufSizes[b]) && ok;
        if (c >= 0) ok = writeDword ("ReceiveMs", (DWORD) kCushions[c]) && ok;
        juce::String dev;
        if (k > 0)
        {
            const int len = (int) SendMessageW (pClock, CB_GETLBTEXTLEN, k, 0);
            std::vector<wchar_t> buf ((size_t) juce::jmax (1, len + 1), 0);
            SendMessageW (pClock, CB_GETLBTEXT, k, (LPARAM) buf.data());
            dev = juce::String (buf.data());
        }
        ok = writeString ("ClockDevice", dev) && ok;
        // ask the host to restart the driver with them (ASIO kAsioResetRequest). The note is written first and nothing
        // of this object is used after the request: a host may delete the driver before the call returns
        ASIOCallbacks* const host = cb;
        const bool canReset = ok && host != nullptr && host->asioMessage != nullptr && host->asioMessage (kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1;
        SetWindowTextW (pNote, ! ok ? L"Could not save the settings."
                               : canReset ? L"Saved. The app is restarting the driver."
                                          : L"Saved. Restart the driver in your app (or reopen the app).");
        if (canReset) host->asioMessage (kAsioResetRequest, 0, nullptr, nullptr);
    }
    ASIOTime asioTime {};

    void setError (const char* e) { lstrcpynA (error, e, 124); }
    void shutdown()
    {
        if (panelThread.joinable() && panelThread.get_id() == std::this_thread::get_id())
        {   // the host deleted the driver from inside the reset request sent by the settings window (on its thread):
            // cut the window loose from this object and let the thread end on its own
            if (HWND w = panelWnd.exchange (nullptr)) { SetWindowLongPtrW (w, GWLP_USERDATA, 0); DestroyWindow (w); }
            panelThread.detach();
        }
        else
        {
            if (HWND w = panelWnd.load()) PostMessageW (w, WM_CLOSE, 0, 0);
            if (panelThread.joinable()) panelThread.join();
        }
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
        int tick = 0, seenClock = 0;
        while (layoutRun.load())
        {
            if (clockInfoSeq.load() != seenClock)
            {
                seenClock = clockInfoSeq.load();
                log.appendText (juce::Time::getCurrentTime().toString (true, true, true, true) + " | clock: " + juce::String (clockInfo) + "\n");
            }
            if (rx != nullptr) layOut (*rx);
            Sleep (200);
            if (++tick % 10 == 0 && rx != nullptr && running.load())
            {
                juce::String line;
                line << juce::Time::getCurrentTime().toString (true, true, true, true) << " | rate " << rate << " block " << bufSize
                     << " switches " << switches << " late " << lateCount.load() << " max late " << maxLateUs.load() / 1000.0 << " ms"
                     << " | fill avg " << juce::String (hostCalls.load() > 0 ? fillUsSum.load() / 1000.0 / hostCalls.load() : 0.0, 3) << " ms max "
                     << juce::String (fillUsMax.exchange (0) / 1000.0, 2) << " ms (budget " << juce::String (bufSize * 1000.0 / rate, 2) << ")"
                     << " | host avg " << juce::String (hostCalls.load() > 0 ? hostUsSum.load() / 1000.0 / hostCalls.load() : 0.0, 3) << " ms max "
                     << juce::String (hostUsMax.exchange (0) / 1000.0, 2) << " ms, dry ticks " << dryTicks.load()
                     << " | measured " << juce::String (rx->devRateNow.load(), 1) << " burst " << juce::String (rx->devBurstMs.load(), 1) << " ms";
                for (auto& s : rx->streams())
                    if (s->alive())
                        line << " | " << s->name << (s->leader == nullptr ? " lead lag " + juce::String (s->groupLag.load() * 1000.0 / s->inRate, 1) : juce::String()) << " fill " << juce::String (s->fillMs.load(), 1) << " ppm " << juce::String (s->ratioPpm.load(), 0)
                             << " gaps " << s->underruns.load() << " resync " << s->resyncs.load() << " lost " << s->lost.load();
                log.appendText (line + "\n");
            }
        }
    }

    void setClockInfo (const juce::String& t) { lstrcpynA (clockInfo, t.toRawUTF8(), (int) sizeof clockInfo); ++clockInfoSeq; }

    // the clock thread: paced by a real output device through WASAPI (its hardware clock), or, if none can be opened,
    // by the performance counter and a timer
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
        // MMCSS "Pro Audio" (ClockMmcss = 0: a plain time-critical thread instead). The late wake-ups once blamed on it
        // were the thread running out of CPU in the resampler
        DWORD task = 0;
        HANDLE mm = nullptr;
        if (readDword ("ClockMmcss", 1) != 0)
        {
            mm = AvSetMmThreadCharacteristicsA ("Pro Audio", &task);
            if (mm != nullptr) AvSetMmThreadPriority (mm, AVRT_PRIORITY_CRITICAL);
        }
        usingMmcss = mm != nullptr;
        if (mm == nullptr) SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        QueryPerformanceFrequency (&qpf); QueryPerformanceCounter (&qpc0);
        tgt0Ns = (long long) timeGetTime() * 1000000LL;                   // ASIO system time: timeGetTime() based, ns
        const bool com = SUCCEEDED (CoInitializeEx (nullptr, COINIT_MULTITHREADED));
        bool done = false;
        if (readDword ("ClockMode", 0) == 0) done = wasapiLoop();
        else setClockInfo ("timer (ClockMode = 1)");
        if (! done && running.load()) timerLoop();
        if (com) CoUninitialize();
        timeEndPeriod (1);
        if (mm != nullptr) AvRevertMmThreadCharacteristics (mm);
    }

    // one buffer period: fill the inputs and hand them to the host
    void fire (const LARGE_INTEGER& now)
    {
        const long index = (long) (switches & 1);
        LARGE_INTEGER f0; QueryPerformanceCounter (&f0);
        fill (index);
        LARGE_INTEGER f1; QueryPerformanceCounter (&f1);
        const long long fillUs = (f1.QuadPart - f0.QuadPart) * 1000000LL / qpf.QuadPart;
        fillUsSum += fillUs;
        if (fillUs > fillUsMax.load()) fillUsMax.store (fillUs);
        const long long nowNs = tgt0Ns + (now.QuadPart - qpc0.QuadPart) * 1000000000LL / qpf.QuadPart;
        lastPos.store (samplePos); lastTimeNs.store (nowNs);
        LARGE_INTEGER h0; QueryPerformanceCounter (&h0);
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
        LARGE_INTEGER h1; QueryPerformanceCounter (&h1);
        const long long hostUs = (h1.QuadPart - h0.QuadPart) * 1000000LL / qpf.QuadPart;
        hostUsSum += hostUs; ++hostCalls;
        if (hostUs > hostUsMax.load()) hostUsMax.store (hostUs);
        samplePos += bufSize; ++switches;
    }

    // [wasapi] the pace of a real output: plays silence into it, event-driven (shared mode, the smallest period the
    // device allows near our buffer). Every event says how many frames the device consumed; those frames, converted to
    // our rate, are owed to the host as buffer periods. The ticks come from the device's own crystal through the audio
    // engine, not from a timer Windows can delay. Returns true when stopped normally, false if WASAPI could not run
    // (the caller falls back to the timer).
    bool wasapiLoop()
    {
        Com<IMMDeviceEnumerator> en;
        if (FAILED (CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator), (void**) en.put())))
        { setClockInfo ("timer (no Windows audio device list)"); return false; }
        const juce::String want = readString ("ClockDevice");
        Com<IMMDevice> dev;
        juce::String devName;
        auto nameOf = [] (IMMDevice* d) -> juce::String
        {
            Com<IPropertyStore> ps; juce::String n;
            static const PROPERTYKEY kName = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };  // PKEY_Device_FriendlyName
            if (SUCCEEDED (d->OpenPropertyStore (STGM_READ, ps.put())))
            {
                PROPVARIANT v; PropVariantInit (&v);
                if (SUCCEEDED (ps->GetValue (kName, &v)) && v.vt == VT_LPWSTR) n = juce::String (v.pwszVal);
                PropVariantClear (&v);
            }
            return n;
        };
        // candidates: the named output, or every real one; the one with the shortest shared-mode period wins (ties: the
        // default output), since a 10 ms device owes the host several buffers per tick
        juce::String defaultName, survey;
        {
            Com<IMMDevice> d;
            if (SUCCEEDED (en->GetDefaultAudioEndpoint (eRender, eConsole, d.put()))) defaultName = nameOf (d.p);
        }
        {
            Com<IMMDeviceCollection> all; UINT count = 0;
            if (SUCCEEDED (en->EnumAudioEndpoints (eRender, DEVICE_STATE_ACTIVE, all.put()))) all->GetCount (&count);
            double bestMs = 1.0e9;
            for (UINT i = 0; i < count; ++i)
            {
                Com<IMMDevice> d;
                if (FAILED (all->Item (i, d.put()))) continue;
                const auto n = nameOf (d.p);
                if (want.isNotEmpty() ? ! n.containsIgnoreCase (want) : isVirtualOutput (n)) continue;
                double ms = 10.0;                                             // without IAudioClient3: the classic 10 ms
                {
                    Com<IAudioClient3> c3;
                    if (SUCCEEDED (d->Activate (__uuidof (IAudioClient3), CLSCTX_ALL, nullptr, (void**) c3.put())))
                    {
                        WAVEFORMATEX* f = nullptr;
                        UINT32 def = 0, fund = 0, mn = 0, mx = 0;
                        if (SUCCEEDED (c3->GetMixFormat (&f)) && f != nullptr)
                        {
                            if (SUCCEEDED (c3->GetSharedModeEnginePeriod (f, &def, &fund, &mn, &mx)) && mn > 0) ms = mn * 1000.0 / f->nSamplesPerSec;
                            CoTaskMemFree (f);
                        }
                    }
                }
                survey << (survey.isEmpty() ? "" : "; ") << n << " " << juce::String (ms, 2) << " ms";
                if (ms < bestMs - 0.01 || (std::abs (ms - bestMs) <= 0.01 && n == defaultName))
                { bestMs = ms; dev.put(); dev.p = d.p; d.p = nullptr; devName = n; }
            }
        }
        if (dev.p == nullptr) { setClockInfo ("timer (no output device" + (want.isNotEmpty() ? " matching \"" + want + "\")" : juce::String (")"))); return false; }

        Com<IAudioClient> ac; Com<IAudioClient3> ac3;
        if (FAILED (dev->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, (void**) ac.put())))
        { setClockInfo ("timer (could not open " + devName + ")"); return false; }
        ac->QueryInterface (__uuidof (IAudioClient3), (void**) ac3.put());
        WAVEFORMATEX* fmt = nullptr;
        if (FAILED (ac->GetMixFormat (&fmt)) || fmt == nullptr) { setClockInfo ("timer (no format for " + devName + ")"); return false; }
        const double engineRate = (double) fmt->nSamplesPerSec;
        UINT32 period = 0;
        HRESULT hr = E_FAIL;
        if (false && ac3.p != nullptr)
        {   // low-latency shared mode (off: every device measured had a 10 ms minimum anyway, and its buffer is only
            // about two periods, so a late wake-up loses ticks): the period nearest our buffer the device allows (a multiple of its fundamental)
            UINT32 def = 0, fund = 0, mn = 0, mx = 0;
            if (SUCCEEDED (ac3->GetSharedModeEnginePeriod (fmt, &def, &fund, &mn, &mx)) && fund > 0)
            {
                const UINT32 target = (UINT32) std::lround (bufSize * engineRate / rate);
                period = juce::jlimit (mn, mx, juce::jmax (mn, target / fund * fund));
                hr = ac3->InitializeSharedAudioStream (AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, fmt, nullptr);
            }
        }
        if (FAILED (hr))
        {   // plain shared mode: the engine's period (usually 10 ms: several buffers per event)
            ac.put(); ac3.put();
            if (FAILED (dev->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, (void**) ac.put()))) { CoTaskMemFree (fmt); setClockInfo ("timer (could not reopen " + devName + ")"); return false; }
            // a 100 ms buffer: kept full of silence, so a wake-up up to ~90 ms late still counts every frame played
            hr = ac->Initialize (AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 1000000, 0, fmt, nullptr);
            REFERENCE_TIME dp = 0, mp = 0;
            if (SUCCEEDED (hr) && SUCCEEDED (ac->GetDevicePeriod (&dp, &mp))) period = (UINT32) std::llround (dp * engineRate / 1.0e7);
        }
        CoTaskMemFree (fmt);
        IAudioClient* client = ac.p;                                       // (ac3, when used, is the same object)
        if (FAILED (hr)) { setClockInfo ("timer (" + devName + " refused a shared stream)"); return false; }
        HANDLE ev = CreateEventW (nullptr, FALSE, FALSE, nullptr);
        Com<IAudioRenderClient> rc;
        UINT32 total = 0;
        if (ev == nullptr || FAILED (client->SetEventHandle (ev)) || FAILED (client->GetBufferSize (&total))
            || FAILED (client->GetService (__uuidof (IAudioRenderClient), (void**) rc.put())))
        { if (ev) CloseHandle (ev); setClockInfo ("timer (" + devName + ": no event stream)"); return false; }
        auto writeSilence = [&] (UINT32 n) { BYTE* d = nullptr; if (n > 0 && SUCCEEDED (rc->GetBuffer (n, &d))) rc->ReleaseBuffer (n, AUDCLNT_BUFFERFLAGS_SILENT); };
        writeSilence (total);                                              // pre-filled: the first event is not a burst
        if (FAILED (client->Start())) { CloseHandle (ev); setClockInfo ("timer (" + devName + " would not start)"); return false; }
        setClockInfo ("outputs: " + survey + " | chosen WASAPI \"" + devName + "\", buffer " + juce::String ((int) total) + " frames, " + (usingMmcss ? "MMCSS" : "time-critical") + ", event every " + juce::String (period) + " frames at " + juce::String ((int) engineRate)
                      + " Hz (" + juce::String (period * 1000.0 / engineRate, 2) + " ms), ASIO buffer " + juce::String (bufSize) + " at " + juce::String ((int) rate));
        // [even] the device's events (every 10 ms here) only add CREDIT: the frames it played, at our rate. The buffers
        // themselves go out one per buffer period on a high-resolution timer, like a real card's interrupts: a host
        // that resamples us to its own clock (VB-Audio Matrix) got 4 at once then nothing for 10 ms, which crackled.
        // Never ahead of the credit (the pace stays the device's); a backlog over 2 buffers goes out at once.
        const double ratio = rate / engineRate, expectUs = period * 1.0e6 / engineRate;
        const double periodTicks = (double) bufSize / rate * (double) qpf.QuadPart;
        HANDLE timer = CreateWaitableTimerExW (nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (timer == nullptr) timer = CreateWaitableTimerW (nullptr, FALSE, nullptr);
        double owed = 0.0, nextDue = 0.0;
        LARGE_INTEGER last; QueryPerformanceCounter (&last);
        bool ok = true;
        auto credit = [&]() -> bool
        {
            LARGE_INTEGER now; QueryPerformanceCounter (&now);
            const long long gapUs = (now.QuadPart - last.QuadPart) * 1000000LL / qpf.QuadPart; last = now;
            const long long lateUs = gapUs - (long long) expectUs;
            if (lateUs > maxLateUs.load()) maxLateUs.store (lateUs);
            UINT32 pad = 0;
            if (FAILED (client->GetCurrentPadding (&pad))) return false;
            if (pad == 0) ++dryTicks;                                    // the device had nothing left: frames went uncounted
            const UINT32 nfree = total - pad;
            writeSilence (nfree);
            owed += nfree * ratio;
            // only a real stall (over 100 ms) is skipped instead of handed over
            if (owed > 0.1 * rate + bufSize) { ++lateCount; owed = std::fmod (owed, (double) bufSize); }
            return true;
        };
        while (running.load())
        {
            LARGE_INTEGER now; QueryPerformanceCounter (&now);
            if (owed >= bufSize)
            {
                if (nextDue <= 0.0) nextDue = (double) now.QuadPart;
                const double left = nextDue - (double) now.QuadPart;
                if (left <= 0.0 || owed >= 2.0 * bufSize)
                {   // due (or behind): one buffer now, the next one a period later
                    fire (now); owed -= bufSize;
                    nextDue = juce::jmax (nextDue + periodTicks, (double) now.QuadPart - periodTicks);
                    continue;
                }
                LARGE_INTEGER rel; rel.QuadPart = -(long long) (left * 1.0e7 / (double) qpf.QuadPart);   // 100 ns, relative
                HANDLE hs[2] = { ev, timer };
                DWORD w = WAIT_TIMEOUT;
                if (timer != nullptr && SetWaitableTimer (timer, &rel, 0, nullptr, nullptr, FALSE)) w = WaitForMultipleObjects (2, hs, FALSE, 200);
                else { Sleep (1); continue; }
                if (w == WAIT_OBJECT_0) { if (! credit()) { ok = false; break; } }
                else if (w != WAIT_OBJECT_0 + 1) { ok = false; break; }
                continue;
            }
            // no credit: wait for the device
            if (WaitForSingleObject (ev, 200) != WAIT_OBJECT_0) { ok = false; break; }   // the device stopped / vanished
            if (! credit()) { ok = false; break; }
        }
        if (timer != nullptr) CloseHandle (timer);
        client->Stop();
        CloseHandle (ev);
        if (! ok && running.load()) { setClockInfo ("timer (" + devName + " stopped delivering)"); return false; }
        return true;
    }

    // the timer clock: a steady pace from the performance counter, one buffer period per step (never drifting: each
    // deadline is computed from the start, not from the last wake-up)
    void timerLoop()
    {
        HANDLE timer = CreateWaitableTimerExW (nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (timer == nullptr) timer = CreateWaitableTimerW (nullptr, FALSE, nullptr);
        LARGE_INTEGER q0; QueryPerformanceCounter (&q0);
        const double periodTicks = (double) bufSize / rate * (double) qpf.QuadPart;
        long long k = 0;
        while (running.load())
        {
            const long long due = q0.QuadPart + (long long) std::llround ((double) (k + 1) * periodTicks);
            for (;;)
            {
                LARGE_INTEGER now; QueryPerformanceCounter (&now);
                const long long left = due - now.QuadPart;
                if (left <= 0) break;
                const long long leftUs = left * 1000000LL / qpf.QuadPart;
                // no busy-waiting: MMCSS demotes a "Pro Audio" thread that burns CPU. The high-resolution timer wakes
                // us at the deadline; within 0.2 ms of it we fire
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
            const long long lateUs = (now.QuadPart - due) * 1000000LL / qpf.QuadPart;
            if (lateUs > maxLateUs.load()) maxLateUs.store (lateUs);
            if (lateUs > 1000000LL * 4 * bufSize / (long long) rate)
            {   // far behind (the PC stalled): skip ahead instead of firing a burst of buffers
                ++lateCount;
                k = (long long) ((double) (now.QuadPart - q0.QuadPart) / periodTicks);
                continue;
            }
            fire (now); ++k;
        }
        if (timer != nullptr) CloseHandle (timer);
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
