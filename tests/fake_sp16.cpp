// a fake SP-16 for trying EMBERLINE Bridge: sends VBAN like EMBER16 (OUTPUTS: SP16-OUTS 8 ch, or TRACKS) in real time
// usage: fake_sp16 [seconds] [tracks] [host]
#include <JuceHeader.h>
#include <cmath>
#include "vban_send.h"   // a copy of EMBER16's sender (juce/app/Vban.h in the EMBER16 source), for testing
int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    const int secs = argc > 1 ? std::atoi (argv[1]) : 8;
    const bool tracks = argc > 2 && std::atoi (argv[2]) != 0;
    vban::Tap tap (tracks ? vban::Tracks : vban::Outputs, argc > 3 ? argv[3] : "127.0.0.1");
    float L[64], R[64], o[6][64], tl[64], tr[64];
    const float* outs[6] = { o[0], o[1], o[2], o[3], o[4], o[5] };
    double ph = 0; const double t0 = juce::Time::getMillisecondCounterHiRes();
    for (long b = 0; b < (long) secs * 44100 / 64; ++b)
    {
        for (int i = 0; i < 64; ++i, ph += 2 * M_PI * 330.0 / 44100.0)
        {
            const float x = 0.01f * (float) std::sin (ph);                    // quiet
            L[i] = x; R[i] = x; for (int c = 0; c < 6; ++c) o[c][i] = x * (float) (c + 1) * 8.0f; tl[i] = x * 10.0f; tr[i] = x * 5.0f;
        }
        for (int t = 0; t < 16; ++t) tap.trackPiece (t, 0, tl, tr, 64, (float) (t + 1) / 16.0f);
        tap.pushBlock (L, R, outs, 6, 64);
        const double due = t0 + (double) (b + 1) * 64.0 * 1000.0 / 44100.0;
        while (juce::Time::getMillisecondCounterHiRes() < due) juce::Thread::sleep (1);
    }
    return 0;
}
