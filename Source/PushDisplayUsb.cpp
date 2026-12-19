// Push 2's display on the computer: see PushDisplayUsb.h. No JUCE here (IOKit's MacTypes.h and JUCE's Point clash).
#include "PushDisplayUsb.h"
#include "PushUsbSelect.h"
#include <algorithm>
#if defined (__APPLE__)
 #include <CoreFoundation/CoreFoundation.h>
 #include <IOKit/IOCFPlugIn.h>
 #include <IOKit/IOKitLib.h>
 #include <IOKit/usb/IOUSBLib.h>
#elif defined (_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
 #include <setupapi.h>
 #include <winusb.h>
#elif defined (BRIDGE_LIBUSB)
 #include <libusb.h>
#endif

namespace push2
{
struct UsbDisplay::Impl
{
    ~Impl() { close(); }
    bool isOpen() const { return open_; }
    const std::string& error() const { return err; }
    // header + 327,680 shaped bytes, in 16 KB pieces (the docs' recommended buffer size)
    bool sendFrame (const uint16_t* px)
    {
        if (! open_) return false;
        buf.resize (16 + kFrameBytes);
        std::memcpy (buf.data(), kFrameHeader, 16);
        encodeFrame (px, buf.data() + 16);
        if (! write (buf.data(), 16)) return fail ("header write failed");
        for (int off = 0; off < kFrameBytes; off += 16384)
            if (! write (buf.data() + 16 + off, std::min (16384, kFrameBytes - off))) return fail ("frame write failed");
        return true;
    }

#if defined (__APPLE__)
    bool open()
    {
        if (open_) return true;
        CFMutableDictionaryRef match = IOServiceMatching (kIOUSBDeviceClassName);
        if (match == nullptr) return failOpen ("no IOKit");
        int vid = kVid, pid = kPid;
        CFNumberRef v = CFNumberCreate (kCFAllocatorDefault, kCFNumberIntType, &vid), p = CFNumberCreate (kCFAllocatorDefault, kCFNumberIntType, &pid);
        CFDictionarySetValue (match, CFSTR (kUSBVendorID), v);
        CFDictionarySetValue (match, CFSTR (kUSBProductID), p);
        CFRelease (v); CFRelease (p);
        io_service_t dev = IOServiceGetMatchingService (0, match);                 // 0 = the default main port
        if (dev == 0) return failOpen ("no Push 2 on USB");
        IOCFPlugInInterface** plug = nullptr; SInt32 score = 0;
        kern_return_t kr = IOCreatePlugInInterfaceForService (dev, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
        IOObjectRelease (dev);
        if (kr != KERN_SUCCESS || plug == nullptr) return failOpen ("USB device plug-in failed");
        IOUSBDeviceInterface** d = nullptr;
        (*plug)->QueryInterface (plug, CFUUIDGetUUIDBytes (kIOUSBDeviceInterfaceID), (LPVOID*) &d);
        (*plug)->Release (plug);
        if (d == nullptr) return failOpen ("USB device interface failed");
        IOUSBFindInterfaceRequest req;
        req.bInterfaceClass = req.bInterfaceSubClass = req.bInterfaceProtocol = req.bAlternateSetting = kIOUSBFindInterfaceDontCare;
        io_iterator_t it = 0;
        (*d)->CreateInterfaceIterator (d, &req, &it);
        (*d)->Release (d);
        for (io_service_t s; (s = IOIteratorNext (it)) != 0;)
        {
            IOCFPlugInInterface** ip = nullptr;
            kr = IOCreatePlugInInterfaceForService (s, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &ip, &score);
            IOObjectRelease (s);
            if (kr != KERN_SUCCESS || ip == nullptr) continue;
            IOUSBInterfaceInterface** i = nullptr;
            (*ip)->QueryInterface (ip, CFUUIDGetUUIDBytes (kIOUSBInterfaceInterfaceID), (LPVOID*) &i);
            (*ip)->Release (ip);
            if (i == nullptr) continue;
            UInt8 num = 0xff;
            (*i)->GetInterfaceNumber (i, &num);
            if (num != 0) { (*i)->Release (i); continue; }
            kr = (*i)->USBInterfaceOpen (i);
            if (kr != kIOReturnSuccess)
            {
                (*i)->Release (i);
                IOObjectRelease (it);
                return failOpen (kr == kIOReturnExclusiveAccess ? "held by another app (Live?)" : "interface open failed");
            }
            UInt8 eps = 0;
            (*i)->GetNumEndpoints (i, &eps);
            for (UInt8 pr = 1; pr <= eps; ++pr)
            {
                UInt8 dir, number, type, interval; UInt16 maxPacket;
                if ((*i)->GetPipeProperties (i, pr, &dir, &number, &type, &maxPacket, &interval) == kIOReturnSuccess && dir == kUSBOut && number == 1)
                    pipe = pr;
            }
            if (pipe == 0) { (*i)->USBInterfaceClose (i); (*i)->Release (i); IOObjectRelease (it); return failOpen ("no bulk OUT endpoint 1"); }
            intf = i;
            break;
        }
        IOObjectRelease (it);
        if (intf == nullptr) return failOpen ("display interface not found");
        open_ = true; err.clear();
        return true;
    }
    void close()
    {
        if (intf != nullptr) { (*intf)->USBInterfaceClose (intf); (*intf)->Release (intf); intf = nullptr; }
        open_ = false; pipe = 0;
    }
    bool write (const uint8_t* p, int n) { return (*intf)->WritePipeTO (intf, pipe, (void*) p, (UInt32) n, 1000, 1000) == kIOReturnSuccess; }
    IOUSBInterfaceInterface** intf = nullptr;
    UInt8 pipe = 0;
#elif defined (_WIN32)
    // WinUSB (Ableton's "Push 2 Display" driver, installed with Live): SetupAPI finds interface 0, CreateFile +
    // WinUsb_Initialize open it. The handle is exclusive: while Live runs it has it, and CreateFile says access denied.
    static std::string narrow (const wchar_t* w)
    {
        std::string s;
        for (; w != nullptr && *w != 0; ++w) s += (*w < 128) ? (char) *w : '?';   // paths and GUIDs are ASCII
        return s;
    }
    static std::wstring widen (const std::string& s) { return std::wstring (s.begin(), s.end()); }
    struct SetupApiSource final : DeviceSource
    {
        std::vector<std::string> interfacePaths (const std::string& guid) override
        {
            std::vector<std::string> out;
            GuidBytes b;
            if (! parseGuid (guid, b)) return out;
            GUID g; g.Data1 = b.d1; g.Data2 = b.d2; g.Data3 = b.d3;
            std::memcpy (g.Data4, b.d4, 8);
            HDEVINFO set = SetupDiGetClassDevsW (&g, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
            if (set == INVALID_HANDLE_VALUE) return out;
            SP_DEVICE_INTERFACE_DATA ifd {}; ifd.cbSize = sizeof ifd;
            for (DWORD i = 0; SetupDiEnumDeviceInterfaces (set, nullptr, &g, i, &ifd); ++i)
            {
                DWORD need = 0;
                SetupDiGetDeviceInterfaceDetailW (set, &ifd, nullptr, 0, &need, nullptr);
                if (need < sizeof (SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
                std::vector<uint8_t> mem (need);
                auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*> (mem.data());
                det->cbSize = sizeof (SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                if (SetupDiGetDeviceInterfaceDetailW (set, &ifd, det, need, nullptr, nullptr)) out.push_back (narrow (det->DevicePath));
            }
            SetupDiDestroyDeviceInfoList (set);
            return out;
        }
        std::vector<std::string> displayDeviceGuids (bool& present) override
        {
            std::vector<std::string> out;
            present = false;
            HDEVINFO set = SetupDiGetClassDevsW (nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
            if (set == INVALID_HANDLE_VALUE) return out;
            SP_DEVINFO_DATA dev {}; dev.cbSize = sizeof dev;
            for (DWORD i = 0; SetupDiEnumDeviceInfo (set, i, &dev); ++i)
            {
                wchar_t id[512];
                if (! SetupDiGetDeviceInstanceIdW (set, &dev, id, 512, nullptr) || ! isDisplayPath (narrow (id))) continue;
                present = true;
                HKEY k = SetupDiOpenDevRegKey (set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
                if (k == INVALID_HANDLE_VALUE) continue;
                for (const wchar_t* name : { L"DeviceInterfaceGUIDs", L"DeviceInterfaceGUID" })
                {
                    wchar_t v[1024] {}; DWORD type = 0, bytes = sizeof v - 2 * sizeof (wchar_t);
                    if (RegQueryValueExW (k, name, nullptr, &type, (LPBYTE) v, &bytes) != ERROR_SUCCESS) continue;
                    std::string m;
                    for (DWORD c = 0; c < bytes / sizeof (wchar_t); ++c) m += (v[c] != 0 && v[c] < 128) ? (char) v[c] : '\0';
                    for (auto& g : splitMultiSz (m)) out.push_back (g);
                }
                RegCloseKey (k);
            }
            SetupDiDestroyDeviceInfoList (set);
            return out;
        }
    };
    bool open()
    {
        if (open_) return true;
        SetupApiSource src;
        std::string path, e;
        if (! findDisplayPath (src, path, e)) return failOpen (e);
        file = CreateFileW (widen (path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (file == INVALID_HANDLE_VALUE) return failOpen (openErrorText ("open", GetLastError()));
        if (! WinUsb_Initialize (file, &wu))
        {
            const DWORD le = GetLastError();
            CloseHandle (file); file = INVALID_HANDLE_VALUE; wu = nullptr;
            return failOpen (openErrorText ("WinUSB init", le));
        }
        ULONG timeout = 1000;                                       // ms: a stalled write never blocks the thread
        WinUsb_SetPipePolicy (wu, 0x01, PIPE_TRANSFER_TIMEOUT, sizeof timeout, &timeout);
        open_ = true; err.clear();
        return true;
    }
    void close()
    {
        if (wu != nullptr) { WinUsb_Free (wu); wu = nullptr; }
        if (file != INVALID_HANDLE_VALUE) { CloseHandle (file); file = INVALID_HANDLE_VALUE; }
        open_ = false;
    }
    bool write (const uint8_t* p, int n)
    {
        ULONG done = 0;
        return WinUsb_WritePipe (wu, 0x01, (PUCHAR) p, (ULONG) n, &done, nullptr) && done == (ULONG) n;
    }
    HANDLE file = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE wu = nullptr;
#elif defined (BRIDGE_LIBUSB)
    bool open()
    {
        if (open_) return true;
        if (ctx == nullptr && libusb_init (&ctx) != 0) return failOpen ("libusb init failed");
        h = libusb_open_device_with_vid_pid (ctx, kVid, kPid);
        if (h == nullptr) return failOpen ("no Push 2 on USB (or no WinUSB driver)");
        const int r = libusb_claim_interface (h, 0);
        if (r != 0) { libusb_close (h); h = nullptr; return failOpen (r == LIBUSB_ERROR_BUSY ? "held by another app (Live?)" : "claim failed"); }
        open_ = true; err.clear();
        return true;
    }
    void close()
    {
        if (h != nullptr) { libusb_release_interface (h, 0); libusb_close (h); h = nullptr; }
        open_ = false;
    }
    bool write (const uint8_t* p, int n) { int done = 0; return libusb_bulk_transfer (h, 0x01, (unsigned char*) p, n, &done, 1000) == 0 && done == n; }
    libusb_context* ctx = nullptr;
    libusb_device_handle* h = nullptr;
#else
    bool open() { return failOpen ("not built with USB display support on this system"); }
    void close() { open_ = false; }
    bool write (const uint8_t*, int) { return false; }
#endif
    bool failOpen (const std::string& e) { err = e; return false; }
    bool fail (const char* e) { err = e; close(); return false; }
    bool open_ = false;
    std::string err;
    std::vector<uint8_t> buf;
};
UsbDisplay::UsbDisplay() : impl (new Impl) {}
UsbDisplay::~UsbDisplay() { delete impl; }
bool UsbDisplay::open() { return impl->open(); }
void UsbDisplay::close() { impl->close(); }
bool UsbDisplay::isOpen() const { return impl->isOpen(); }
const std::string& UsbDisplay::error() const { return impl->error(); }
bool UsbDisplay::sendFrame (const uint16_t* px) { return impl->sendFrame (px); }
} // namespace push2
