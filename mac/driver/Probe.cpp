// MIT OR Apache-2.0 (as the driver)
// EMBERLINE driver probe: loads the built plug-in in this process (no coreaudiod, no install) and checks what DAWs and
// the Bridge rely on: name / UID, 40 ch float at 48 kHz, the rate is fixed, and audio written to the output at sample
// time T is read back on the input at the same T, every channel, while a slot never written reads as silence.
// After DriftNet's mac/driver/Probe.cpp by hdslave (MIT OR Apache-2.0).
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static int fails = 0;
static void check (bool ok, const char* what) { std::printf ("%s %s\n", ok ? "ok  " : "FAIL", what); if (! ok) ++fails; }

int main (int argc, char** argv)
{
    if (argc != 2) { std::fprintf (stderr, "usage: probe <Emberline.driver>\n"); return 2; }
    constexpr UInt32 channels = 40, frames = 64;
    auto url = CFURLCreateFromFileSystemRepresentation (nullptr, reinterpret_cast<const UInt8*> (argv[1]), (CFIndex) std::strlen (argv[1]), true);
    auto bundle = CFPlugInCreate (nullptr, url);
    auto types = bundle ? CFPlugInFindFactoriesForPlugInTypeInPlugIn (kAudioServerPlugInTypeUUID, bundle) : nullptr;
    check (types != nullptr && CFArrayGetCount (types) == 1, "one AudioServerPlugIn factory");
    if (types == nullptr || CFArrayGetCount (types) != 1) return 1;
    auto object = static_cast<AudioServerPlugInDriverRef> (CFPlugInInstanceCreate (nullptr, static_cast<CFUUIDRef> (CFArrayGetValueAtIndex (types, 0)), kAudioServerPlugInTypeUUID));
    AudioServerPlugInDriverRef d = nullptr;
    check (object != nullptr && (*object)->QueryInterface (object, CFUUIDGetUUIDBytes (kAudioServerPlugInDriverInterfaceUUID), reinterpret_cast<void**> (&d)) == S_OK, "driver interface");
    if (d == nullptr) return 1;
    auto& api = **d;
    AudioServerPlugInHostInterface host {};
    check (api.Initialize (d, &host) == noErr, "Initialize");
    auto get = [&] (AudioObjectID id, UInt32 key, auto& v, UInt32 scope = kAudioObjectPropertyScopeGlobal)
    {
        AudioObjectPropertyAddress a { key, scope, kAudioObjectPropertyElementMain };
        UInt32 n = sizeof v;
        return api.GetPropertyData (d, id, 0, &a, 0, nullptr, n, &n, &v) == noErr && n == sizeof v;
    };
    AudioObjectID dev = 0, in = 0, out = 0;
    check (get (kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList, dev), "one device");
    check (get (dev, kAudioDevicePropertyStreams, in, kAudioObjectPropertyScopeInput)
           && get (dev, kAudioDevicePropertyStreams, out, kAudioObjectPropertyScopeOutput) && in != out, "an input and an output stream");
    CFStringRef name = nullptr, uid = nullptr, maker = nullptr;
    check (get (dev, kAudioObjectPropertyName, name) && CFEqual (name, CFSTR ("EMBERLINE")), "device name EMBERLINE");
    check (get (dev, kAudioDevicePropertyDeviceUID, uid) && CFEqual (uid, CFSTR ("com.ember16.emberline.device")), "UID com.ember16.emberline.device");
    check (get (dev, kAudioObjectPropertyManufacturer, maker) && CFEqual (maker, CFSTR ("EMBER16")), "manufacturer EMBER16");
    bool fmtOk = true;
    for (auto s : { in, out })
    {
        AudioStreamBasicDescription f {};
        fmtOk = fmtOk && get (s, kAudioStreamPropertyVirtualFormat, f) && f.mSampleRate == 48000 && f.mChannelsPerFrame == channels
                && f.mFormatID == kAudioFormatLinearPCM && f.mFormatFlags == kAudioFormatFlagsNativeFloatPacked;
    }
    check (fmtOk, "40 channels, 32-bit float, 48 kHz on both streams");
    {
        AudioObjectPropertyAddress a { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
        Float64 r48 = 48000, r44 = 44100;
        check (api.SetPropertyData (d, dev, 0, &a, 0, nullptr, sizeof r48, &r48) == noErr
               && api.SetPropertyData (d, dev, 0, &a, 0, nullptr, sizeof r44, &r44) != noErr, "the rate stays 48 kHz (48000 accepted, 44100 refused)");
    }
    check (api.StartIO (d, dev, 1) == noErr, "StartIO");
    // write 50 callbacks at output times T, read the input at the same T: every channel back, exactly
    std::vector<float> w (frames * channels), r (frames * channels);
    AudioServerPlugInIOCycleInfo cycle {};
    bool same = true, silentGap = true;
    for (int b = 0; b < 50; ++b)
    {
        const double T = 1000.0 + frames * b;
        for (UInt32 i = 0; i < frames; ++i) for (UInt32 c = 0; c < channels; ++c) w[i * channels + c] = std::sin (0.01f * (float) (T + i)) * (float) (c + 1) / 64.0f;
        cycle.mOutputTime.mSampleTime = T; cycle.mInputTime.mSampleTime = T;
        api.DoIOOperation (d, dev, out, 1, kAudioServerPlugInIOOperationWriteMix, frames, &cycle, w.data(), nullptr);
        std::fill (r.begin(), r.end(), 9.0f);
        api.DoIOOperation (d, dev, in, 1, kAudioServerPlugInIOOperationReadInput, frames, &cycle, r.data(), nullptr);
        same = same && std::memcmp (w.data(), r.data(), w.size() * sizeof (float)) == 0;
    }
    cycle.mInputTime.mSampleTime = 900000.0;                                   // never written: silence, not old audio
    std::fill (r.begin(), r.end(), 9.0f);
    api.DoIOOperation (d, dev, in, 1, kAudioServerPlugInIOOperationReadInput, frames, &cycle, r.data(), nullptr);
    for (float v : r) silentGap = silentGap && v == 0.0f;
    check (same, "output -> input at the same sample time: all 40 channels identical (50 callbacks)");
    check (silentGap, "a sample time never written reads as silence");
    check (api.StopIO (d, dev, 1) == noErr, "StopIO");
    std::printf ("emberline probe: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
