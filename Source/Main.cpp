// EMBERLINE Bridge (EMBERLINE = EMBER16 network audio over VBAN): a desktop app that receives the SP-16's network audio (EMBER16 > UTILITY > NETWORK AUDIO > VBAN SEND)
// and plays it on the chosen audio device: an interface, or a virtual cable (BlackHole on Mac, VB-Cable on Windows,
// Voicemeeter's inputs) so a DAW can record each stream's channels. Licence: AGPL-3.0, as EMBER16.
#include <JuceHeader.h>
#include "Receiver.h"

namespace ui
{
const juce::Colour bg (0xff0f1012), panel (0xff191b1f), line (0xff2c2f35), text (0xfff3ede7), dim (0xff8b8079), ember (0xffff7a1a);
}

class StreamRow final : public juce::Component
{
public:
    explicit StreamRow (std::shared_ptr<bridge::Stream> st) : s (std::move (st))
    {
        addAndMakeVisible (on);
        on.setToggleState (s->enabled.load(), juce::dontSendNotification);
        on.onClick = [this] { s->enabled.store (on.getToggleState()); };
        for (auto* b : { &down, &up }) { addAndMakeVisible (*b); b->setColour (juce::TextButton::buttonColourId, ui::line); }
        down.onClick = [this] { s->outFirst.store (juce::jmax (0, s->outFirst.load() - 1)); repaint(); };
        up.onClick = [this] { s->outFirst.store (s->outFirst.load() + 1); repaint(); };
    }
    std::shared_ptr<bridge::Stream> s;
    void tick()
    {
        for (int c = 0; c < s->channels && c < 16; ++c) { const float p = s->takePeak (c); lv[c] = std::max (p, lv[c] * 0.85f); }
        repaint();
    }
    void resized() override
    {
        on.setBounds (8, 10, 24, 24);
        down.setBounds (getWidth() - 74, 10, 30, 24); up.setBounds (getWidth() - 40, 10, 30, 24);
    }
    void paint (juce::Graphics& g) override
    {
        g.setColour (ui::panel); g.fillRoundedRectangle (getLocalBounds().toFloat(), 4.0f);
        const bool alive = s->alive();
        g.setColour (alive ? ui::text : ui::dim); g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
        g.drawText (s->name, 40, 6, 200, 18, juce::Justification::left);
        g.setFont (juce::FontOptions (12.5f)); g.setColour (ui::dim);
        g.drawText (s->from + "  " + juce::String (s->channels) + " ch  " + juce::String (s->inRate / 1000.0, 1) + " kHz"
                    + (alive ? "" : "  (no signal)"), 40, 24, 260, 16, juce::Justification::left);
        const int first = s->outFirst.load();
        g.setColour (ui::text);
        g.drawText ("outputs " + juce::String (first + 1) + "-" + juce::String (first + s->channels), getWidth() - 220, 10, 140, 24, juce::Justification::right);
        // meters
        const int mx = 310, mw = juce::jmax (60, getWidth() - 560), n = juce::jmin (16, s->channels), bw = juce::jmax (2, (mw - (n - 1) * 3) / n);
        for (int c = 0; c < n; ++c)
        {
            const int x = mx + c * (bw + 3);
            g.setColour (ui::line); g.fillRect (x, 8, bw, 30);
            const float db = juce::Decibels::gainToDecibels (lv[c], -60.0f), f = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
            g.setColour (db > -1.0f ? juce::Colours::red : ui::ember); g.fillRect ((float) x, 8.0f + 30.0f * (1.0f - f), (float) bw, 30.0f * f);
        }
        g.setColour (ui::dim);
        g.drawText ("buffer " + juce::String (s->fillMs.load(), 1) + " ms   drift " + juce::String ((int) std::lrint (s->ratioPpm.load())) + " ppm   lost "
                    + juce::String (s->lost.load()) + "   gaps " + juce::String (s->underruns.load()),
                    mx, 40, getWidth() - mx - 8, 14, juce::Justification::left);
    }
private:
    juce::ToggleButton on;
    juce::TextButton down { "<" }, up { ">" };
    float lv[16] {};
};

class MainComponent final : public juce::Component, private juce::AudioIODeviceCallback, private juce::Timer
{
public:
    MainComponent()
    {
        setOpaque (true);
        const auto err = devices.initialise (0, 8, nullptr, true);
        if (err.isNotEmpty()) status = err;
        devices.addAudioCallback (this);
        selector = std::make_unique<juce::AudioDeviceSelectorComponent> (devices, 0, 0, 2, 64, false, false, false, false);
        addAndMakeVisible (*selector);
        latency.setRange (3.0, 60.0, 0.5); latency.setValue (10.0, juce::dontSendNotification); latency.setTextValueSuffix (" ms");
        latency.setSliderStyle (juce::Slider::LinearHorizontal); latency.setTextBoxStyle (juce::Slider::TextBoxRight, false, 70, 22);
        latency.setColour (juce::Slider::thumbColourId, ui::ember); latency.setColour (juce::Slider::trackColourId, ui::ember.withAlpha (0.5f));
        latency.onValueChange = [this] { targetMs.store (latency.getValue()); };
        addAndMakeVisible (latency);
        addAndMakeVisible (viewport); viewport.setViewedComponent (&list, false); viewport.setScrollBarsShown (true, false);
        setSize (900, 640);
        startTimerHz (20);
    }
    ~MainComponent() override { devices.removeAudioCallback (this); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::bg);
        g.setColour (ui::ember); g.fillRect (24, 22, 6, 28);
        g.setColour (ui::text); g.setFont (juce::FontOptions (26.0f, juce::Font::bold)); g.drawText ("EMBERLINE Bridge", 40, 18, 400, 34, juce::Justification::left);
        g.setColour (ui::dim); g.setFont (juce::FontOptions (13.0f));
        g.drawText (rx.listening() ? "Listening for the SP-16: VBAN on port " + juce::String (rx.port()) + (rx.rtpListening() ? ", AES67 (RTP 5004, SAP announcements)" : ", AES67 port 5004 busy")
                                   : "Port " + juce::String (rx.port()) + " is in use: close Voicemeeter's VBAN input or other VBAN apps",
                    40, 52, 700, 18, juce::Justification::left);
        g.setColour (ui::text); g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
        g.drawText ("Latency", 24, latency.getY(), 90, latency.getHeight(), juce::Justification::left);
        g.drawText ("Streams from the SP-16", 24, viewport.getY() - 24, 400, 20, juce::Justification::left);
        if (rows.empty())
        {
            g.setColour (ui::dim); g.setFont (juce::FontOptions (13.5f));
            g.drawFittedText ("Nothing yet. On the SP-16: UTILITY > NETWORK AUDIO > VBAN SEND = OUTPUTS or TRACKS. The SP-16 and this computer need to be on the same network.",
                              viewport.getBounds().reduced (8), juce::Justification::topLeft, 3);
        }
        if (status.isNotEmpty()) { g.setColour (juce::Colours::orange); g.drawText (status, 24, getHeight() - 24, getWidth() - 48, 18, juce::Justification::left); }
    }
    void resized() override
    {
        selector->setBounds (16, 80, getWidth() - 32, 170);
        latency.setBounds (120, 262, getWidth() - 144, 26);
        viewport.setBounds (16, 330, getWidth() - 32, getHeight() - 360);
        layoutRows();
    }

private:
    juce::AudioDeviceManager devices;
    bridge::Receiver rx;
    std::unique_ptr<juce::AudioDeviceSelectorComponent> selector;
    juce::Slider latency;
    juce::Viewport viewport;
    juce::Component list;
    std::vector<std::unique_ptr<StreamRow>> rows;
    std::atomic<double> targetMs { 10.0 };
    double rate = 48000.0;
    juce::String status;

    void layoutRows()
    {
        const int w = viewport.getWidth() - viewport.getScrollBarThickness() - 4;
        list.setSize (w, juce::jmax (10, (int) rows.size() * 64));
        for (size_t i = 0; i < rows.size(); ++i) rows[i]->setBounds (0, (int) i * 64, w, 58);
    }
    void timerCallback() override
    {
        const auto v = rx.streams();
        bool changed = v.size() != rows.size();
        for (size_t i = 0; ! changed && i < v.size(); ++i) changed = rows[i]->s != v[i];
        if (changed)
        {
            rows.clear(); list.removeAllChildren();
            for (auto& s : v) { rows.push_back (std::make_unique<StreamRow> (s)); list.addAndMakeVisible (*rows.back()); }
            layoutRows(); repaint();
        }
        for (auto& r : rows) r->tick();
        // testing: EMBER16_BRIDGE_SNAPSHOT=<file.png> saves a picture of the window after EMBER16_BRIDGE_SNAPSHOT_SECS (6) s
        static const int snapAt = 20 * juce::jmax (1, juce::SystemStats::getEnvironmentVariable ("EMBER16_BRIDGE_SNAPSHOT_SECS", "6").getIntValue());
        if (++ticks == snapAt)
            if (const auto f = juce::SystemStats::getEnvironmentVariable ("EMBER16_BRIDGE_SNAPSHOT", {}); f.isNotEmpty())
            {
                juce::FileOutputStream o { juce::File (f) };
                if (o.openedOk()) { o.setPosition (0); o.truncate(); juce::PNGImageFormat().writeImageToStream (createComponentSnapshot (getLocalBounds(), true, 1.0f), o); }
            }
    }
    int ticks = 0;
    // audio
    void audioDeviceAboutToStart (juce::AudioIODevice* d) override { rate = d->getCurrentSampleRate(); }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* out, int nOut, int n, const juce::AudioIODeviceCallbackContext&) override
    {
        for (int c = 0; c < nOut; ++c) if (out[c] != nullptr) juce::FloatVectorOperations::clear (out[c], n);
        rx.render (out, nOut, n, rate, targetMs.load());
    }
};

class BridgeApp final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "EMBERLINE Bridge"; }
    const juce::String getApplicationVersion() override { return "0.1.0"; }
    void initialise (const juce::String&) override
    {
        juce::LookAndFeel::getDefaultLookAndFeel().setColour (juce::ResizableWindow::backgroundColourId, ui::bg);
        window = std::make_unique<Window>();
        window->setUsingNativeTitleBar (true);
        window->setContentOwned (new MainComponent(), true);
        window->setResizable (true, true);
        window->centreWithSize (window->getWidth(), window->getHeight());
        window->setVisible (true);
    }
    void shutdown() override { window.reset(); }
    void systemRequestedQuit() override { quit(); }
private:
    struct Window final : juce::DocumentWindow
    {
        Window() : juce::DocumentWindow ("EMBERLINE Bridge", ui::bg, juce::DocumentWindow::allButtons) {}
        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION (BridgeApp)
