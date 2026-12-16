// EMBERLINE Bridge: RECORD. One take = one dated folder with a 24-bit WAV per SP-16 track (stereo) plus the master, at
// the stream's own rate (44.1 kHz from EMBER16), written from the raw input before any resampling, so the files are the
// SP-16's own audio and every file of a take starts on the same sample. Writing runs on a background thread
// (juce::AudioFormatWriter::ThreadedWriter); the audio thread only copies into its FIFO.
#pragma once
#include <JuceHeader.h>
#include "Receiver.h"

namespace bridge
{
// the file name of pair p of a stream: SP16-T05-08 pair 1 -> "Track 06", SP16-MASTER -> "Master", SP16-OUTS -> "Main" /
// "Out 3-4" ..., anything else -> "<name> <pair>"
inline juce::String pairName (const juce::String& stream, int p)
{
    if (stream == "SP16-MASTER") return "Master";
    if (stream == "SP16-BUSES") return p == 0 ? juce::String ("FX Return") : p == 1 ? juce::String ("Phones") : juce::String ("Input");
    if (stream == "SP16-OUTS") return p == 0 ? juce::String ("Main") : "Out " + juce::String (2 * p + 1) + "-" + juce::String (2 * p + 2);
    if (stream.startsWith ("SP16-T") && stream.length() >= 8)
    {
        const int first = stream.substring (6, 8).getIntValue();
        if (first > 0) return "Track " + juce::String (first + p).paddedLeft ('0', 2);
    }
    // [spante] DriftOS: DRIFTOS-T09-16 pad 2 -> "Track 11" (mono), DRIFTOS-T09-12 pair 2 -> "Track 11" (stereo), DRIFTOS-MIXES -> "Master" / "FX Return" / "Phones"
    if (stream == "DRIFTOS-MIXES") return p == 0 ? juce::String ("Master") : p == 1 ? juce::String ("FX Return") : p == 2 ? juce::String ("Phones") : juce::String ("Input");
    if (stream.startsWith ("DRIFTOS-T") && stream.length() >= 11)
    {
        const int first = stream.substring (9, 11).getIntValue();
        if (first > 0) return "Track " + juce::String (first + p).paddedLeft ('0', 2);
    }
    return stream + " " + juce::String (p + 1);
}

class Take
{
public:
    struct Sink final : Stream::RecSink
    {
        std::vector<std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter>> pairs;
        std::vector<std::pair<int, int>> chans;              // per file: the stream's channels (L, R; mono: L == R)
        std::atomic<int> dropped { 0 };
        void write (const float* const* ch, int numCh, int n) override
        {
            for (size_t p = 0; p < pairs.size(); ++p)
            {
                if (pairs[p] == nullptr) continue;
                const int l = juce::jmin (numCh - 1, chans[p].first), r = juce::jmin (numCh - 1, chans[p].second);
                const float* two[2] = { ch[l], ch[r] };
                if (! pairs[p]->write (two, n)) dropped.fetch_add (1);
            }
        }
    };

    explicit Take (const juce::File& parent)
    {
        folder = parent.getChildFile (juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S"));
        ok = folder.createDirectory().wasOk();
        thread.startThread();
    }
    ~Take()
    {
        sinks.clear();                                       // each writer flushes and closes its file
        thread.stopThread (3000);
    }
    bool valid() const { return ok; }
    const juce::File& getFolder() const { return folder; }
    int files() const { return nFiles; }
    int dropped() const { int d = 0; for (auto& s : sinks) d += s->dropped.load(); return d; }

    // a sink writing every pair of this stream (UI thread, before the take starts)
    Stream::RecSink* add (const Stream& s)
    {
        auto sink = std::make_unique<Sink>();
        juce::WavAudioFormat wav;
        for (int p = 0; p < s.pairs(); ++p)
        {
            const int ch = s.chL (p) != s.chR (p) ? 2 : 1;          // a stereo pair, or a mono track / lone channel
            sink->chans.push_back ({ s.chL (p), s.chR (p) });
            auto file = folder.getChildFile (pairName (s.name, p) + ".wav");
            for (int k = 2; file.exists(); ++k) file = folder.getChildFile (pairName (s.name, p) + " (" + juce::String (k) + ").wav");
            std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream> (file);
            if (! static_cast<juce::FileOutputStream*> (out.get())->openedOk()) { sink->pairs.push_back (nullptr); continue; }
            auto w = wav.createWriterFor (out, juce::AudioFormatWriterOptions().withSampleRate (s.inRate).withNumChannels (ch).withBitsPerSample (24));
            if (w == nullptr) { sink->pairs.push_back (nullptr); continue; }
            sink->pairs.push_back (std::make_unique<juce::AudioFormatWriter::ThreadedWriter> (w.release(), thread, 2 * s.inRate));
            ++nFiles;
        }
        sinks.push_back (std::move (sink));
        return sinks.back().get();
    }

private:
    juce::File folder;
    bool ok = false;
    int nFiles = 0;
    juce::TimeSliceThread thread { "emberline rec" };
    std::vector<std::unique_ptr<Sink>> sinks;
};
}
