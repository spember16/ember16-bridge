// EMBERLINE Bridge (EMBERLINE = EMBER16's network audio over VBAN): a desktop app that receives the SP-16's network
// audio (EMBER16 > UTILITY > NETWORK AUDIO) and plays it on the chosen audio device: an interface, or a virtual cable
// (BlackHole on Mac, VB-Cable on Windows) so a DAW can record each track. It can also record every track to WAV itself.
// Look: the EMBER16 brand (charcoal, one ember-orange accent, Barlow / Barlow Condensed); the 16 tracks are shown as the
// SP-16's 4 x 4 pads. Licence: AGPL-3.0, as EMBER16. Fonts: Barlow, SIL Open Font License 1.1 (Resources/fonts/OFL.txt).
#include <JuceHeader.h>
#include <set>
#include "Receiver.h"
#include "Recorder.h"
#include "Spante.h"
#include "PushForward.h"

namespace ui
{
const juce::Colour bg (0xff121316), bg2 (0xff17191d), surface (0xff1c1e23), raised (0xff24272d), line (0xff2e3138),
    text (0xffeeeae3), muted (0xff9a9ea6), dim (0xff6b6f77), accent (0xffe8622c), ink (0xfff08552), pad (0xff2a2c31),
    padLit (0xff4b2e21), ok (0xff8fdcaa), warn (0xfff1c672), warnBg (0xff2a1f14), warnLine (0xff5a3f1c), rec (0xffe5484d),
    padOff (0xff3a3d44);

struct Fonts
{
    juce::Typeface::Ptr regular, medium, semi, condSemi, condBold;
    static Fonts& get() { static Fonts f; return f; }
private:
    Fonts()
    {
        auto load = [] (const char* d, int n) { return juce::Typeface::createSystemTypefaceFor (d, (size_t) n); };
        regular = load (BinaryData::BarlowRegular_ttf, BinaryData::BarlowRegular_ttfSize);
        medium = load (BinaryData::BarlowMedium_ttf, BinaryData::BarlowMedium_ttfSize);
        semi = load (BinaryData::BarlowSemiBold_ttf, BinaryData::BarlowSemiBold_ttfSize);
        condSemi = load (BinaryData::BarlowCondensedSemiBold_ttf, BinaryData::BarlowCondensedSemiBold_ttfSize);
        condBold = load (BinaryData::BarlowCondensedBold_ttf, BinaryData::BarlowCondensedBold_ttfSize);
    }
};
// sizes are CSS-like pixel sizes (the mock-ups'), JUCE heights are about 1.2 x that
inline juce::Font body (float px) { return juce::Font (juce::FontOptions (Fonts::get().regular).withHeight (px * 1.2f)); }
inline juce::Font bodySemi (float px) { return juce::Font (juce::FontOptions (Fonts::get().semi).withHeight (px * 1.2f)); }
inline juce::Font cond (float px) { return juce::Font (juce::FontOptions (Fonts::get().condSemi).withHeight (px * 1.2f)); }
inline juce::Font condBold (float px) { return juce::Font (juce::FontOptions (Fonts::get().condBold).withHeight (px * 1.2f)); }
inline juce::Font mono (float px) { return juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), px * 1.2f, juce::Font::plain)); }
inline juce::Font spaced (juce::Font f, float k) { return f.withExtraKerningFactor (k); }
inline float width (const juce::Font& f, const juce::String& s) { return juce::GlyphArrangement::getStringWidth (f, s); }
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }
const char* const kArrow = "\xe2\x86\x92 ", * const kDash = "\xe2\x80\x93", * const kDot = "\xc2\xb7";

// the brand mark: the SP-16's 4 x 4 pads, one lit
inline void mark (juce::Graphics& g, float x, float y, float cell, float gap, int lit = 3)
{
    for (int i = 0; i < 16; ++i)
    {
        const float px = x + (float) (i % 4) * (cell + gap), py = y + (float) (i / 4) * (cell + gap);
        if (i == lit)
        {
            g.setColour (accent.withAlpha (0.35f)); g.fillRoundedRectangle (px - 1.5f, py - 1.5f, cell + 3.0f, cell + 3.0f, cell * 0.35f);
            g.setColour (accent);
        }
        else g.setColour (padOff);
        g.fillRoundedRectangle (px, py, cell, cell, cell * 0.25f);
    }
}
inline void heading (juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c = muted)
{
    g.setColour (c); g.setFont (spaced (cond (13.5f), 0.12f)); g.drawText (s, r, juce::Justification::centredLeft);
}

class Lnf final : public juce::LookAndFeel_V4
{
public:
    Lnf()
    {
        setDefaultSansSerifTypeface (Fonts::get().regular);
        setColour (juce::ResizableWindow::backgroundColourId, bg);
        setColour (juce::ComboBox::textColourId, text);
        setColour (juce::ComboBox::backgroundColourId, surface);
        setColour (juce::ComboBox::outlineColourId, line);
        setColour (juce::ComboBox::arrowColourId, muted);
        setColour (juce::PopupMenu::backgroundColourId, raised);
        setColour (juce::PopupMenu::textColourId, text);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, padLit);
        setColour (juce::PopupMenu::highlightedTextColourId, text);
        setColour (juce::PopupMenu::headerTextColourId, muted);
        setColour (juce::TextButton::textColourOffId, muted);
        setColour (juce::TextButton::textColourOnId, text);
        setColour (juce::ScrollBar::thumbColourId, line);
        setColour (juce::TooltipWindow::backgroundColourId, raised);
        setColour (juce::TooltipWindow::textColourId, text);
        setColour (juce::TooltipWindow::outlineColourId, line);
    }
    void drawComboBox (juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box) override
    {
        const bool plain = box.getProperties()["plain"];
        const auto r = juce::Rectangle<float> (0.5f, 0.5f, (float) w - 1.0f, (float) h - 1.0f);
        if (! plain)
        {
            g.setColour (surface); g.fillRoundedRectangle (r, 8.0f);
            g.setColour (box.hasKeyboardFocus (true) ? accent.withAlpha (0.7f) : line); g.drawRoundedRectangle (r, 8.0f, 1.0f);
        }
        juce::Path a; const float cx = (float) w - (plain ? 8.0f : 16.0f), cy = (float) h * 0.5f;
        a.startNewSubPath (cx - 4.0f, cy - 2.0f); a.lineTo (cx, cy + 2.0f); a.lineTo (cx + 4.0f, cy - 2.0f);
        g.setColour (muted); g.strokePath (a, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    juce::Font getComboBoxFont (juce::ComboBox& box) override { return box.getProperties()["plain"] ? bodySemi (13.5f) : body (13.5f); }
    void positionComboBoxText (juce::ComboBox& box, juce::Label& l) override
    {
        const bool plain = box.getProperties()["plain"];
        l.setBounds (plain ? 0 : 6, 0, box.getWidth() - (plain ? 18 : 34), box.getHeight());
        l.setFont (getComboBoxFont (box));
        l.setJustificationType (plain ? juce::Justification::centredRight : juce::Justification::centredLeft);
    }
    juce::Font getPopupMenuFont() override { return body (13.5f); }
    void drawPopupMenuBackground (juce::Graphics& g, int w, int h) override { g.fillAll (raised); g.setColour (line); g.drawRect (0, 0, w, h); }
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float, juce::Slider::SliderStyle, juce::Slider&) override
    {
        const float cy = (float) y + (float) h * 0.5f;
        g.setColour (raised); g.fillRoundedRectangle ((float) x, cy - 2.0f, (float) w, 4.0f, 2.0f);
        g.setColour (accent); g.fillRoundedRectangle ((float) x, cy - 2.0f, pos - (float) x, 4.0f, 2.0f);
        g.setColour (accent.withAlpha (0.35f)); g.fillEllipse (pos - 10.0f, cy - 10.0f, 20.0f, 20.0f);
        g.setColour (text); g.fillEllipse (pos - 7.0f, cy - 7.0f, 14.0f, 14.0f);
    }
    int getSliderThumbRadius (juce::Slider&) override { return 10; }
    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool, bool) override
    {   // a pill switch, its label to the right
        const bool on = b.getToggleState();
        const auto r = juce::Rectangle<float> (0.0f, ((float) b.getHeight() - 17.0f) * 0.5f, 30.0f, 17.0f);
        g.setColour (on ? accent : raised); g.fillRoundedRectangle (r, 8.5f);
        g.setColour (on ? bg : muted); g.fillEllipse (on ? r.getRight() - 15.0f : r.getX() + 2.0f, r.getY() + 2.0f, 13.0f, 13.0f);
        if (b.getButtonText().isNotEmpty())
        {
            g.setColour (on ? text : muted); g.setFont (body (13.0f));
            g.drawText (b.getButtonText(), 40, 0, b.getWidth() - 40, b.getHeight(), juce::Justification::centredLeft);
        }
    }
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
    {
        const auto r = b.getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (down ? raised : surface); g.fillRoundedRectangle (r, 6.0f);
        g.setColour (over ? accent.withAlpha (0.6f) : line); g.drawRoundedRectangle (r, 6.0f, 1.0f);
    }
    juce::Font getTextButtonFont (juce::TextButton&, int) override { return body (12.5f); }
};
}

// ---- settings (remembered between runs) ---------------------------------------------------------------------------
struct Settings
{
    juce::ApplicationProperties props;
    Settings()
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "EMBERLINE Bridge"; o.filenameSuffix = "settings"; o.folderName = "EMBERLINE Bridge";
        o.osxLibrarySubFolder = "Application Support";
        props.setStorageParameters (o);
    }
    juce::PropertiesFile& f() { return *props.getUserSettings(); }
};

// ---- one pad: a track (or an output pair) of a stream -------------------------------------------------------------
struct PadHost
{
    virtual ~PadHost() = default;
    virtual bool isSolo (const juce::String& key) const = 0;
    virtual bool isMuted (const juce::String& key) const = 0;
    virtual void toggleSolo (const juce::String& key) = 0;
    virtual void toggleMute (const juce::String& key) = 0;
    virtual void routeMenu (std::shared_ptr<bridge::Stream> s, int pair, juce::Component& near) = 0;
};

// the S (solo) and M (mute) buttons of a pad or strip
inline void smButtons (juce::Graphics& g, juce::Rectangle<int> sR, juce::Rectangle<int> mR, bool solo, bool mute)
{
    using namespace ui;
    auto one = [&] (juce::Rectangle<int> r, const char* t, bool on, juce::Colour onFill, juce::Colour onText)
    {
        const auto f = r.toFloat().reduced (0.5f);
        g.setColour (on ? onFill : juce::Colours::black.withAlpha (0.18f)); g.fillRoundedRectangle (f, 5.0f);
        g.setColour (on ? onFill : juce::Colours::white.withAlpha (0.14f)); g.drawRoundedRectangle (f, 5.0f, 1.0f);
        g.setColour (on ? onText : muted); g.setFont (condBold (12.5f)); g.drawText (t, r, juce::Justification::centred);
    };
    one (sR, "S", solo, accent, bg);
    one (mR, "M", mute, warn, bg);
}

// a row's name: SP16-T01-04 -> "T01-04", DRIFTOS-T09-16 / -T09-12 -> "TRACKS 9-16" / "TRACKS 9-12", DRIFTOS-MIXES -> "MIXES"
inline juce::String rowName (const juce::String& stream)
{
    if (stream.startsWith ("SP16-")) return stream.substring (5);
    if (stream.startsWith ("DRIFTOS-T") && stream.length() >= 14)
        return "TRACKS " + juce::String (stream.substring (9, 11).getIntValue()) + "-" + juce::String (stream.substring (12, 14).getIntValue());
    return stream.fromFirstOccurrenceOf ("-", false, false);
}
// the first track number of a track row (SP16-T05-08 -> 5, DRIFTOS-T09-16 -> 9), else 0
inline int firstTrack (const juce::String& stream)
{
    if (stream.startsWith ("SP16-T") && stream.length() >= 8) return stream.substring (6, 8).getIntValue();
    if (stream.startsWith ("DRIFTOS-T") && stream.length() >= 11) return stream.substring (9, 11).getIntValue();
    return 0;
}

inline juce::String routeText (const bridge::Stream& s, int p)
{
    const int d = s.pairDest (p);
    if (d < 0 || ! s.enabled.load()) return "off";
    if (s.pairMono[p].load() || s.singleOut (p)) return ui::u8 (ui::kArrow) + juce::String (d + 1) + (s.mono ? juce::String() : juce::String (" mono"));
    return ui::u8 (ui::kArrow) + juce::String (d + 1) + ui::u8 (ui::kDash) + juce::String (d + 2);
}

class Pad final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Pad (PadHost& h, std::shared_ptr<bridge::Stream> st, int p, juce::String lbl, bool card)
        : s (std::move (st)), host (h), pair (p), label (std::move (lbl)), big (card)
    {
        key = s->name + "/" + juce::String (pair);
        setTooltip ("S = solo, M = mute. Click the outputs (or right-click the pad) to route it or fold it to mono.");
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
    }
    std::shared_ptr<bridge::Stream> s;
    juce::String key;
    void tick()
    {
        const float a = s->takePeak (s->chL (pair)), b = s->chR (pair) != s->chL (pair) ? s->takePeak (s->chR (pair)) : a;
        lv[0] = std::max (a, lv[0] * 0.86f); lv[1] = std::max (b, lv[1] * 0.86f);
        repaint();
    }
    void paint (juce::Graphics& g) override
    {
        using namespace ui;
        const auto r = getLocalBounds().toFloat().reduced (1.0f);
        const bool on = s->enabled.load() && s->alive(), isMuted = host.isMuted (key), solo = host.isSolo (key);
        const float level = juce::jmax (lv[0], lv[1]);
        const float db = juce::Decibels::gainToDecibels (level, -60.0f), f = juce::jlimit (0.0f, 1.0f, (db + 48.0f) / 48.0f);
        const bool lit = on && ! isMuted && f > 0.02f;
        g.setColour (lit ? padLit : pad); g.fillRoundedRectangle (r, 12.0f);
        if (lit)
        {   // the glow rises from the bottom with the level, as the unit's pads light
            juce::ColourGradient glow (accent.withAlpha (0.25f + 0.7f * f), r.getCentreX(), r.getBottom() + r.getHeight() * 0.1f,
                                       accent.withAlpha (0.0f), r.getCentreX(), r.getY() - r.getHeight() * 0.1f, true);
            g.setGradientFill (glow); g.fillRoundedRectangle (r, 12.0f);
        }
        if (solo)
        {
            g.setColour (accent.withAlpha (0.35f)); g.drawRoundedRectangle (r.expanded (0.5f), 12.0f, 4.0f);
            g.setColour (ink); g.drawRoundedRectangle (r, 12.0f, 1.5f);
        }
        const float pxN = big ? 20.0f : 22.0f;
        g.setColour (on && ! isMuted ? text : dim); g.setFont (condBold (pxN));
        const int tx = 11, ty = 8;
        const float nw = width (g.getCurrentFont(), label);
        g.drawText (label, tx, ty, (int) nw + 4, (int) (pxN * 1.2f), juce::Justification::centredLeft);
        const auto rt = isMuted ? juce::String ("muted") : routeText (*s, pair);
        g.setFont (body (11.5f)); g.setColour (lit ? juce::Colour (0xffd7a58c) : muted);
        mBtn = { getWidth() - 9 - 22, ty + 1, 22, 20 }; sBtn = mBtn.translated (-26, 0);
        if (big) routeArea = { tx, ty + (int) (pxN * 1.2f) + 2, getWidth() - 2 * tx, 16 };
        else routeArea = { tx + (int) nw + 6, ty + 4, juce::jmax (10, sBtn.getX() - tx - (int) nw - 10), 18 };
        g.drawText (rt, routeArea, juce::Justification::centredLeft);
        smButtons (g, sBtn, mBtn, solo, isMuted);
        // stereo meter bars
        const float mh = big ? juce::jmin (70.0f, r.getHeight() * 0.45f) : juce::jmin (26.0f, r.getHeight() * 0.32f);
        const float mx = r.getX() + 11.0f, mw = r.getWidth() - 22.0f, my = r.getBottom() - 9.0f - mh, bw = (mw - 3.0f) * 0.5f;
        for (int i = 0; i < 2; ++i)
        {
            const float bx = mx + (float) i * (bw + 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.07f)); g.fillRoundedRectangle (bx, my, bw, mh, 2.0f);
            const float d2 = juce::Decibels::gainToDecibels (lv[i], -60.0f), h2 = juce::jlimit (0.0f, 1.0f, (d2 + 48.0f) / 48.0f) * mh;
            if (h2 > 0.5f && ! isMuted && on) { g.setColour (d2 > -0.5f ? rec : accent); g.fillRoundedRectangle (bx, my + mh - h2, bw, h2, 2.0f); }
        }
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (! getLocalBounds().contains (e.getPosition())) return;
        if (sBtn.expanded (2).contains (e.getPosition())) host.toggleSolo (key);
        else if (mBtn.expanded (2).contains (e.getPosition())) host.toggleMute (key);
        else if (e.mods.isPopupMenu() || routeArea.expanded (4).contains (e.getPosition())) host.routeMenu (s, pair, *this);
    }
private:
    PadHost& host;
    const int pair;
    const juce::String label;
    const bool big;
    float lv[2] {};
    juce::Rectangle<int> routeArea, sBtn, mBtn;
};

// the left label of a row (one stream): on / off, its name, move all its outputs by one pair
class RowLabel final : public juce::Component
{
public:
    RowLabel (std::shared_ptr<bridge::Stream> st, std::function<void()> changed) : s (std::move (st)), onChange (std::move (changed))
    {
        addAndMakeVisible (on); addAndMakeVisible (left); addAndMakeVisible (right);
        on.setToggleState (s->enabled.load(), juce::dontSendNotification);
        on.onClick = [this] { s->enabled.store (on.getToggleState()); onChange(); };
        left.onClick = [this] { shift (-2); };
        right.onClick = [this] { shift (2); };
        left.setTooltip ("Move this row's outputs down one pair"); right.setTooltip ("Move this row's outputs up one pair");
        on.setTooltip ("Play this stream");
    }
    void resized() override
    {
        on.setBounds (0, 0, 34, 22);
        left.setBounds (0, getHeight() - 22, 26, 20); right.setBounds (30, getHeight() - 22, 26, 20);
    }
    void paint (juce::Graphics& g) override
    {
        using namespace ui;
        g.setFont (spaced (cond (12.5f), 0.08f)); g.setColour (s->enabled.load() ? muted : dim);
        g.drawText (rowName (s->name) + (s->enabled.load() ? "" : "  OFF"), 0, 26, getWidth(), 18, juce::Justification::centredLeft);
    }
    std::shared_ptr<bridge::Stream> s;
private:
    juce::ToggleButton on;
    juce::TextButton left { ui::u8 ("\xe2\x97\x80") }, right { ui::u8 ("\xe2\x96\xb6") };
    std::function<void()> onChange;
    void shift (int d)
    {
        s->outFirst.store (juce::jmax (0, s->outFirst.load() + d));
        for (int p = 0; p < s->pairs(); ++p)
        {
            const int v = s->pairOut[p].load();
            if (v != bridge::Stream::kFollow && v >= 0) s->pairOut[p].store (juce::jmax (0, v + d));
        }
        onChange();
    }
};

// the master as a wide stereo strip
class MasterStrip final : public juce::Component
{
public:
    MasterStrip (PadHost& h, std::shared_ptr<bridge::Stream> st) : s (std::move (st)), host (h) { setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    std::shared_ptr<bridge::Stream> s;
    void tick() { for (int c = 0; c < 2; ++c) lv[c] = std::max (s->takePeak (juce::jmin (c, s->channels - 1)), lv[c] * 0.86f); repaint(); }
    void paint (juce::Graphics& g) override
    {
        using namespace ui;
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (surface); g.fillRoundedRectangle (r, 12.0f);
        g.setColour (host.isSolo (s->name + "/0") ? ink : line); g.drawRoundedRectangle (r, 12.0f, 1.0f);
        const bool isMuted = host.isMuted (s->name + "/0");
        g.setColour (text); g.setFont (condBold (20.0f)); g.drawText ("MAIN", 16, 8, 90, 24, juce::Justification::centredLeft);
        g.setColour (muted); g.setFont (body (11.5f)); g.drawText (isMuted ? "muted" : "stereo", 16, 32, 90, 16, juce::Justification::centredLeft);
        const float mx = 120.0f, mw = (float) getWidth() - 320.0f;
        for (int c = 0; c < 2; ++c)
        {
            const float y = (float) getHeight() * 0.5f - 8.0f + (float) c * 10.0f;
            g.setColour (raised); g.fillRoundedRectangle (mx, y, mw, 7.0f, 3.5f);
            const float db = juce::Decibels::gainToDecibels (lv[c], -60.0f), f = isMuted ? 0.0f : juce::jlimit (0.0f, 1.0f, (db + 48.0f) / 48.0f);
            if (f > 0.0f)
            {
                juce::ColourGradient gr (juce::Colour (0xff5a2a16), mx, y, juce::Colour (0xffffb27a), mx + mw, y, false);
                gr.addColour (0.7, accent);
                g.setGradientFill (gr); g.fillRoundedRectangle (mx, y, mw * f, 7.0f, 3.5f);
            }
        }
        const auto t = isMuted ? juce::String ("MUTED") : routeText (*s, 0).replace (u8 (kArrow), "OUT ").toUpperCase();
        g.setFont (spaced (cond (13.0f), 0.08f));
        const float tw = width (g.getCurrentFont(), t) + 18.0f;
        chip = juce::Rectangle<float> ((float) getWidth() - 16.0f - tw, (float) getHeight() * 0.5f - 13.0f, tw, 26.0f);
        g.setColour (juce::Colour (0xff5a3322)); g.drawRoundedRectangle (chip, 6.0f, 1.0f);
        g.setColour (ink); g.drawText (t, chip, juce::Justification::centred);
        mBtn = { (int) chip.getX() - 12 - 24, getHeight() / 2 - 11, 24, 22 }; sBtn = mBtn.translated (-28, 0);
        smButtons (g, sBtn, mBtn, host.isSolo (s->name + "/0"), isMuted);
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (sBtn.expanded (2).contains (e.getPosition())) host.toggleSolo (s->name + "/0");
        else if (mBtn.expanded (2).contains (e.getPosition())) host.toggleMute (s->name + "/0");
        else if (chip.contains (e.position) || e.mods.isPopupMenu()) host.routeMenu (s, 0, *this);
    }
private:
    PadHost& host;
    float lv[2] {};
    juce::Rectangle<float> chip;
    juce::Rectangle<int> sBtn, mBtn;
};

// ---- the streams area: master strip, track pads (one row per stream), or the outputs ------------------------------
class StreamsView final : public juce::Component
{
public:
    explicit StreamsView (PadHost& h) : host (h) {}
    std::function<void()> onChange;
    void rebuild (const std::vector<std::shared_ptr<bridge::Stream>>& v)
    {
        pads.clear(); labels.clear(); master.reset(); removeAllChildren();
        auto streams = v;
        std::sort (streams.begin(), streams.end(), [] (auto& a, auto& b) { return a->name == "SP16-OUTS" ? false : b->name == "SP16-OUTS" ? true : a->name < b->name; });
        for (auto& s : streams)
        {
            if (s->name == "SP16-MASTER") { master = std::make_unique<MasterStrip> (host, s); addAndMakeVisible (*master); continue; }
            labels.push_back (std::make_unique<RowLabel> (s, [this] { if (onChange) onChange(); repaint(); }));
            addAndMakeVisible (*labels.back());
            const bool outs = s->name == "SP16-OUTS";
            for (int p = 0; p < s->pairs(); ++p)
            {
                juce::String lbl;
                if (outs) lbl = p == 0 ? juce::String ("MAIN") : "OUT " + juce::String (2 * p + 1) + ui::u8 (ui::kDash) + juce::String (2 * p + 2);
                else if (s->name == "SP16-BUSES") lbl = p == 0 ? juce::String ("FX RETURN") : p == 1 ? juce::String ("PHONES") : juce::String ("INPUT");   // EMBER16 1.x
                else if (s->name == "DRIFTOS-MIXES") lbl = p == 0 ? juce::String ("MASTER") : p == 1 ? juce::String ("FX RETURN") : p == 2 ? juce::String ("PHONES") : juce::String ("INPUT");
                else if (firstTrack (s->name) > 0) lbl = juce::String (firstTrack (s->name) + p);
                else lbl = juce::String (p + 1);
                pads.push_back (std::make_unique<Pad> (host, s, p, lbl, outs));
                addAndMakeVisible (*pads.back());
            }
        }
        resized(); repaint();
    }
    int idealHeight (int w) { return layout (w, false); }
    void resized() override { layout (getWidth(), true); }
    void tick() { if (master) master->tick(); for (auto& p : pads) p->tick(); }
    void paint (juce::Graphics& g) override
    {
        for (auto& h : headings)
        {
            ui::heading (g, h.title, h.r, ui::text);
            g.setColour (ui::muted); g.setFont (ui::body (12.0f)); g.drawText (h.note, h.r, juce::Justification::centredRight);
        }
    }
private:
    PadHost& host;
    std::unique_ptr<MasterStrip> master;
    std::vector<std::unique_ptr<RowLabel>> labels;
    std::vector<std::unique_ptr<Pad>> pads;
    struct Heading { juce::String title, note; juce::Rectangle<int> r; };
    std::vector<Heading> headings;

    int layout (int w, bool apply)
    {
        if (apply) headings.clear();
        int y = 0;
        auto addHeading = [&] (const juce::String& t, const juce::String& n) { if (apply) headings.push_back ({ t, n, { 0, y, w, 20 } }); y += 28; };
        if (master)
        {
            addHeading ("MASTER", "VBAN " + juce::String (master->s->inRate / 1000.0, 1) + " kHz from " + master->s->from);
            if (apply) master->setBounds (0, y, w, 58);
            y += 58 + 18;
        }
        bool trackHead = false, outHead = false;
        size_t pi = 0;
        for (size_t li = 0; li < labels.size(); ++li)
        {
            auto& s = labels[li]->s;
            const bool outs = s->name == "SP16-OUTS";
            if (outs && ! outHead) { if (trackHead) y += 8; addHeading ("OUTPUTS", "the SP-16's 8 outputs (OUTPUT ASSIGN on the unit)"); outHead = true; }
            if (! outs && ! trackHead) { addHeading ("TRACKS", "S solo  " + ui::u8 (ui::kDot) + "  M mute  " + ui::u8 (ui::kDot) + "  click the outputs to route"); trackHead = true; }
            const int rowH = outs ? 150 : 86, labelW = 100, gap = 10, n = s->pairs();
            const int padW = (w - labelW - gap * 3) / 4;
            if (apply) labels[li]->setBounds (0, y + (rowH - 70) / 2, labelW - 8, 70);
            for (int p = 0; p < n && pi < pads.size(); ++p, ++pi)
                if (apply) pads[pi]->setBounds (labelW + (p % 4) * (padW + gap), y + (p / 4) * (rowH + gap), padW, rowH);
            y += ((n + 3) / 4) * (rowH + gap);
        }
        return y;
    }
};

// ---- the first-run / waiting screen --------------------------------------------------------------------------------
class WaitingView final : public juce::Component
{
public:
    void paint (juce::Graphics& g) override
    {
        using namespace ui;
        const int x = 26, w = juce::jmin (getWidth() - 2 * x, 640);
        int y = juce::jmax (8, getHeight() / 2 - 230);
        const int lit = (int) (juce::Time::getMillisecondCounter() / 180 % 16);
        mark (g, (float) x, (float) y, 7.0f, 3.0f, lit);
        g.setColour (muted); g.setFont (body (13.5f)); g.drawText ("Listening on the network...", x + 46, y + 6, 300, 20, juce::Justification::centredLeft);
        y += 52;
        g.setColour (text); g.setFont (condBold (34.0f)); g.drawText ("Send your SP-16's audio here", x, y, w, 44, juce::Justification::centredLeft);
        y += 52;
        g.setColour (muted); g.setFont (body (14.5f));
        g.drawFittedText ("The SP-16 and this computer need to be on the same network. A cable is best; Wi-Fi works with a bigger receive buffer.", x, y, w, 44, juce::Justification::topLeft, 2);
        y += 60;
        const juce::String titles[3] = { "On the SP-16, open UTILITY > NETWORK AUDIO", "Pick this computer in SEND TO", "Choose where it plays" };
        const juce::String notes[3] = { "Set SEND to TRACKS (16 tracks + master) or OUTPUTS (the 8 outputs).",
                                        "It shows as " + juce::SystemStats::getComputerName().toUpperCase() + " (BRIDGE). The pads light up as soon as audio arrives.",
                                        "Pick an audio device on the left: your interface, or a virtual cable for your DAW. DriftOS: pick it at the top right." };
        for (int i = 0; i < 3; ++i)
        {
            const auto r = juce::Rectangle<float> ((float) x, (float) y, (float) w, 58.0f);
            g.setColour (surface); g.fillRoundedRectangle (r, 10.0f);
            g.setColour (line); g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);
            g.setColour (pad); g.fillRoundedRectangle ((float) x + 14.0f, (float) y + 16.0f, 26.0f, 26.0f, 7.0f);
            g.setColour (ink); g.setFont (condBold (15.0f)); g.drawText (juce::String (i + 1), x + 14, y + 16, 26, 26, juce::Justification::centred);
            g.setColour (text); g.setFont (bodySemi (14.5f)); g.drawText (titles[i], x + 54, y + 9, w - 64, 20, juce::Justification::centredLeft);
            g.setColour (muted); g.setFont (body (12.5f)); g.drawText (notes[i], x + 54, y + 30, w - 64, 18, juce::Justification::centredLeft);
            y += 68;
        }
    }
};

// ---- the record button (top bar) ---------------------------------------------------------------------------------
class RecButton final : public juce::Component, public juce::SettableTooltipClient
{
public:
    std::function<void()> onClick;
    bool recording = false; double since = 0.0;
    RecButton() { setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    void paint (juce::Graphics& g) override
    {
        using namespace ui;
        const auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (recording ? juce::Colour (0xff3a1517) : bg); g.fillRoundedRectangle (r, 8.0f);
        g.setColour (recording ? rec.withAlpha (0.8f) : (isMouseOver() ? muted : line)); g.drawRoundedRectangle (r, 8.0f, 1.0f);
        const float cy = r.getCentreY();
        g.setColour (rec);
        if (recording) g.fillRoundedRectangle (13.0f, cy - 5.0f, 10.0f, 10.0f, 2.0f); else g.fillEllipse (13.0f, cy - 5.0f, 10.0f, 10.0f);
        g.setColour (text); g.setFont (spaced (cond (13.5f), 0.12f));
        g.drawText (recording ? "STOP" : "REC", 31, 0, 40, getHeight(), juce::Justification::centredLeft);
        g.setColour (muted); g.setFont (mono (11.5f));
        juce::String t = "stems to WAV";
        if (recording) { const int s = (int) (juce::Time::getMillisecondCounterHiRes() * 0.001 - since); t = juce::String (s / 60).paddedLeft ('0', 2) + ":" + juce::String (s % 60).paddedLeft ('0', 2); }
        g.drawText (t, recording ? 74 : 66, 0, getWidth() - 76, getHeight(), juce::Justification::centredLeft);
    }
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }
    void mouseUp (const juce::MouseEvent& e) override { if (getLocalBounds().contains (e.getPosition()) && onClick) onClick(); }
};

// ---- the window ----------------------------------------------------------------------------------------------------
class MainComponent final : public juce::Component, public PadHost, private juce::AudioIODeviceCallback, private juce::Timer,
                            private juce::ChangeListener
{
public:
    MainComponent()
    {
        setOpaque (true);
        auto& f = settings.f();
        std::unique_ptr<juce::XmlElement> saved (f.getXmlValue ("audioDevice"));   // the saved device, all its outputs on
        const auto err = devices.initialise (0, 2, saved.get(), true);
        if (err.isNotEmpty()) deviceError = err;
       #if JUCE_MAC
        if (saved == nullptr) useEmberlineDevice();                               // first run: the EMBERLINE device if installed
       #endif
        enableAllOutputs();
        devices.addAudioCallback (this);
        devices.addChangeListener (this);

        for (auto* b : { &typeBox, &deviceBox, &rateBox, &bufferBox }) addAndMakeVisible (*b);
        typeBox.onChange = [this] { devices.setCurrentAudioDeviceType (typeBox.getText(), true); enableAllOutputs(); saveDevice(); refreshDeviceBoxes(); };
        deviceBox.onChange = [this] { auto s = devices.getAudioDeviceSetup(); s.outputDeviceName = deviceBox.getText(); s.inputDeviceName = {}; applySetup (s); };
        rateBox.onChange = [this] { auto s = devices.getAudioDeviceSetup(); s.sampleRate = rateBox.getText().getDoubleValue() * 1000.0; applySetup (s); };
        bufferBox.onChange = [this] { auto s = devices.getAudioDeviceSetup(); s.bufferSize = bufferBox.getText().getIntValue(); applySetup (s); };

        latency.setSliderStyle (juce::Slider::LinearHorizontal); latency.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        latency.setRange (3.0, 60.0, 0.5); latency.setValue (f.getDoubleValue ("receiveMs", 10.0), juce::dontSendNotification);
        targetMs.store (latency.getValue());
        latency.onValueChange = [this] { targetMs.store (latency.getValue()); settings.f().setValue ("receiveMs", latency.getValue()); repaint(); };
        addAndMakeVisible (latency);

        recEnable.setButtonText ("Record to WAV");
        recEnable.setToggleState (f.getBoolValue ("recordEnabled", true), juce::dontSendNotification);
        recEnable.setTooltip ("Show the REC button (record every track and the master to WAV)");
        recEnable.onClick = [this]
        {
            settings.f().setValue ("recordEnabled", recEnable.getToggleState());
            if (! recEnable.getToggleState() && take) stopRecording();
            recBtn.setVisible (recEnable.getToggleState()); folderBtn.setVisible (recEnable.getToggleState()); repaint();
        };
        addAndMakeVisible (recEnable);
        recFolder = juce::File (f.getValue ("recordFolder", juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("EMBERLINE").getFullPathName()));
        folderBtn.setButtonText ("Change folder");
        folderBtn.onClick = [this] { chooseFolder(); };
        addChildComponent (folderBtn); folderBtn.setVisible (recEnable.getToggleState());

        recBtn.onClick = [this] { if (take) stopRecording(); else startRecording(); };
        recBtn.setTooltip ("Record every track and the master to WAV files (the SP-16's own rate, 24-bit), one folder per take");
        addChildComponent (recBtn); recBtn.setVisible (recEnable.getToggleState());

        // [push2] Push 2 -> EMBER16 (Live's User button flips Push between Live and EMBER16)
        pushEnable.setButtonText ("Push 2 to EMBER16");
        pushEnable.setTooltip ("Press User on Push 2: Push plays EMBER16 over the network (LEDs too); press User again for Live. "
                               "In Live, set the Push 2 User Port's Track / Sync / Remote to off.");
        pushEnable.setToggleState (f.getBoolValue ("push2", false), juce::dontSendNotification);
        pushStandalone.setButtonText ("Push without Live");
        pushStandalone.setTooltip ("Live is not running: the Bridge puts Push in User mode itself, and Push's display shows EMBER16");
        pushStandalone.setToggleState (f.getBoolValue ("push2Standalone", false), juce::dontSendNotification);
        pushEnable.onClick = pushStandalone.onClick = [this]
        {
            settings.f().setValue ("push2", pushEnable.getToggleState());
            settings.f().setValue ("push2Standalone", pushStandalone.getToggleState());
            applyPush();
        };
        addAndMakeVisible (pushEnable); addAndMakeVisible (pushStandalone);

        sourceBox.getProperties().set ("plain", true);
        sourceBox.onChange = [this] { pickSource(); };
        sourceBox.setTooltip ("Which SP-16 to play: any EMBER16, one by its address, or a DriftOS unit (picking it starts its audio)");
        addAndMakeVisible (sourceBox);
        rx.setOnlyFrom (f.getValue ("onlyFrom", {}));
        if (f.getBoolValue ("driftos")) { rx.setSpanteSource (rx.getOnlyFrom()); spante.choose (rx.getOnlyFrom()); }   // your last pick

        streamsView.onChange = [this] { saveRouting(); };
        view.setViewedComponent (&streamsView, false); view.setScrollBarsShown (true, false);
        addChildComponent (view); addAndMakeVisible (waiting);

        refreshDeviceBoxes(); refreshSources();
        applyPush();
        setSize (980, 790);
        startTimerHz (25);
    }
    ~MainComponent() override
    {
        if (take) stopRecording();
        devices.removeChangeListener (this);
        devices.removeAudioCallback (this);
        saveRouting();
        settings.props.saveIfNeeded();
    }

    // PadHost
    bool isSolo (const juce::String& k) const override { return solo.count (k) > 0; }
    bool isMuted (const juce::String& k) const override { return mutes.count (k) > 0; }
    void toggleSolo (const juce::String& k) override { if (! solo.erase (k)) solo.insert (k); applyGains(); }
    void toggleMute (const juce::String& k) override { if (! mutes.erase (k)) mutes.insert (k); applyGains(); saveRouting(); }
    void routeMenu (std::shared_ptr<bridge::Stream> s, int pair, juce::Component& near) override
    {
        const juce::String key = s->name + "/" + juce::String (pair);
        const bool mono = s->pairMono[pair].load() || s->singleOut (pair);
        const int n = juce::jmax (2, outputCount()), cur = s->pairDest (pair);
        juce::PopupMenu m, outs;
        m.addSectionHeader (bridge::pairName (s->name, pair).toUpperCase() + "  " + ui::u8 (ui::kDot) + "  " + s->name);
        if (mono) for (int c = 0; c < n; ++c) outs.addItem (1000 + c, "Output " + juce::String (c + 1), true, c == cur);
        else for (int c = 0; c + 1 < n; c += 2) outs.addItem (1000 + c, "Outputs " + juce::String (c + 1) + ui::u8 (ui::kDash) + juce::String (c + 2), true, c == cur);
        m.addSubMenu ("Play on", outs);
        m.addItem (2, "Not played (off)", true, cur < 0);
        m.addSeparator();
        if (! s->singleOut (pair)) m.addItem (3, s->mono ? "One output only" : "Mono (fold L + R)", true, s->pairMono[pair].load());
        m.addItem (4, "Mute", true, isMuted (key));
        m.addItem (5, "Solo", true, isSolo (key));
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&near), [this, s, pair, key] (int r)
        {
            if (r >= 1000) s->pairOut[pair].store (r - 1000);
            else if (r == 2) s->pairOut[pair].store (-1);
            else if (r == 3) s->pairMono[pair].store (! s->pairMono[pair].load());
            else if (r == 4) { if (! mutes.erase (key)) mutes.insert (key); }
            else if (r == 5) { toggleSolo (key); return; }
            else return;
            applyGains(); saveRouting();
        });
    }

    void paint (juce::Graphics& g) override
    {
        using namespace ui;
        g.fillAll (bg);
        juce::ColourGradient glow (accent.withAlpha (0.09f), (float) getWidth() * 0.78f, (float) getHeight() * 0.18f,
                                   accent.withAlpha (0.0f), (float) getWidth() * 0.78f + 520.0f, (float) getHeight() * 0.18f, true);
        g.setGradientFill (glow); g.fillRect (getLocalBounds());
        // top bar: mark + EMBER|LINE wordmark + BRIDGE, status on the right
        mark (g, 22.0f, 21.0f, 6.0f, 2.5f);
        g.setFont (spaced (condBold (27.0f), 0.06f));
        const float ew = width (g.getCurrentFont(), "EMBER"), lw = width (g.getCurrentFont(), "LINE");
        g.setColour (text); g.drawText ("EMBER", 62, 14, (int) ew + 4, 36, juce::Justification::centredLeft);
        g.setColour (accent); g.drawText ("LINE", 62 + (int) ew, 14, (int) lw + 8, 36, juce::Justification::centredLeft);
        g.setColour (muted); g.setFont (spaced (cond (15.0f), 0.14f)); g.drawText ("BRIDGE", 62 + (int) (ew + lw) + 12, 18, 80, 32, juce::Justification::centredLeft);
        const int sx = sourceBox.getX() + sourceBox.getWidth() - sourceTextW - 26;
        g.setFont (body (13.0f));
        const juce::String st = anyAlive ? "Receiving from" : (shown.empty() ? "Waiting for" : "No audio from");
        const float stw = width (g.getCurrentFont(), st);
        g.setColour (muted); g.drawText (st, sx - (int) stw - 4, 0, (int) stw + 2, 64, juce::Justification::centredLeft);
        const float dx = (float) sx - stw - 20.0f;
        g.setColour ((anyAlive ? ok : warn).withAlpha (0.15f)); g.fillEllipse (dx - 4.0f, 28.0f, 16.0f, 16.0f);
        g.setColour (anyAlive ? ok : warn); g.fillEllipse (dx, 32.0f, 8.0f, 8.0f);
        g.setColour (line); g.fillRect (0, 63, getWidth(), 1);
        // side column
        g.setColour (bg2); g.fillRect (sideArea);
        g.setColour (line); g.fillRect (sideArea.getRight(), sideArea.getY(), 1, sideArea.getHeight());
        heading (g, "OUTPUT", { 18, 80, 200, 18 });
        g.setColour (muted); g.setFont (body (12.0f));
        if (typeBox.isVisible()) g.drawText ("Driver", typeBox.getX(), typeBox.getY() - 19, 200, 16, juce::Justification::centredLeft);
        g.drawText ("Audio device", deviceBox.getX(), deviceBox.getY() - 19, 200, 16, juce::Justification::centredLeft);
        g.drawText ("Sample rate", rateBox.getX(), rateBox.getY() - 19, 120, 16, juce::Justification::centredLeft);
        g.drawText ("Buffer", bufferBox.getX(), bufferBox.getY() - 19, 120, 16, juce::Justification::centredLeft);
        const int ly = latency.getY() - 64;
        heading (g, "RECEIVE BUFFER", { 18, ly, 200, 18 });
        g.setColour (text); g.setFont (cond (30.0f));
        const auto ms = juce::String (latency.getValue(), std::fmod (latency.getValue(), 1.0) != 0.0 ? 1 : 0);
        const float msw = width (g.getCurrentFont(), ms);
        g.drawText (ms, 18, ly + 22, (int) msw + 4, 38, juce::Justification::centredLeft);
        g.setColour (muted); g.setFont (cond (16.0f)); g.drawText ("ms", 18 + (int) msw + 4, ly + 32, 30, 26, juce::Justification::centredLeft);
        g.setFont (body (12.0f)); g.drawText (gapsRecent > 0 ? "gaps: raised it" : (anyAlive ? "steady, no gaps" : ""), 18, ly + 34, sideArea.getWidth() - 36, 20, juce::Justification::centredRight);
        g.setColour (dim); g.setFont (mono (10.5f));
        const int sy = latency.getBottom() + 2;
        g.drawText ("3", 18, sy, 30, 14, juce::Justification::centredLeft);
        g.drawText ("60", sideArea.getWidth() - 48, sy, 30, 14, juce::Justification::centredRight);
        g.setFont (body (12.0f));
        g.drawFittedText ("Lower is tighter. Raise it if you hear gaps on Wi-Fi.", 18, sy + 18, sideArea.getWidth() - 36, 32, juce::Justification::topLeft, 2);
        heading (g, "RECORD", { 18, recEnable.getY() - 26, 200, 18 });
        if (recEnable.getToggleState())
        {
            g.setColour (muted); g.setFont (body (11.5f));
            g.drawFittedText (recFolder.getFullPathName().replace (juce::File::getSpecialLocation (juce::File::userHomeDirectory).getFullPathName(), "~"),
                              18, folderBtn.getY() - 21, sideArea.getWidth() - 36, 18, juce::Justification::centredLeft, 1, 0.8f);
        }
        heading (g, "PUSH 2", { 18, pushEnable.getY() - 26, 200, 18 });         // [push2]
        if (pushEnable.getToggleState())
        {
            g.setColour (muted); g.setFont (body (11.5f));
            g.drawFittedText (pushStatus, 18, pushStandalone.getBottom() + 2, sideArea.getWidth() - 36, 30, juce::Justification::topLeft, 2, 0.8f);
        }
        // health box
        const auto hb = juce::Rectangle<float> (18.0f, (float) sideArea.getBottom() - 112.0f, (float) sideArea.getWidth() - 36.0f, 98.0f);
        g.setColour (line); g.drawRoundedRectangle (hb, 10.0f, 1.0f);
        const juce::String labels[4] = { "Clock drift", "Packets lost", "Gaps", "Streams on" };
        const juce::String values[4] = { anyAlive ? juce::String (driftPpm >= 0 ? "+" : "") + juce::String (driftPpm) + " ppm" : u8 (kDash),
                                         juce::String (lostTotal), juce::String (gapsTotal), juce::String (streamsOn) + " of " + juce::String (streamsAll) };
        for (int i = 0; i < 4; ++i)
        {
            const float x = hb.getX() + 12.0f + (float) (i % 2) * (hb.getWidth() * 0.5f), y = hb.getY() + 10.0f + (float) (i / 2) * 44.0f;
            g.setColour (muted); g.setFont (body (11.5f)); g.drawText (labels[i], (int) x, (int) y, 110, 16, juce::Justification::centredLeft);
            const bool good = (i == 1 && lostTotal == 0) || (i == 2 && gapsTotal == 0);
            g.setColour (good ? ok : text); g.setFont (mono (14.0f)); g.drawText (values[i], (int) x, (int) y + 16, 120, 20, juce::Justification::centredLeft);
        }
        // warning / info bar under the streams
        if (notice.isNotEmpty())
        {
            const auto r = noticeArea.toFloat();
            g.setColour (noticeInfo ? surface : warnBg); g.fillRoundedRectangle (r, 10.0f);
            g.setColour (noticeInfo ? line : warnLine); g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);
            g.setColour (noticeInfo ? text : warn); g.setFont (body (13.0f));
            g.drawFittedText (notice, noticeArea.reduced (14, 6), juce::Justification::centredLeft, 2);
        }
        // footer
        g.setColour (line); g.fillRect (0, getHeight() - 34, getWidth(), 1);
        g.setFont (body (12.0f)); g.setColour (dim);
        juce::String foot = "VBAN port " + juce::String (rx.port());
        if (auto* d = devices.getCurrentAudioDevice())
        {
            const double devMs = (d->getOutputLatencyInSamples() + d->getCurrentBufferSizeSamples()) * 1000.0 / juce::jmax (1.0, d->getCurrentSampleRate());
            foot << "      Latency: receive buffer " << juce::String (latency.getValue(), 1) << " ms + device " << juce::String (devMs, 1) << " ms";
        }
        g.drawText (foot, 22, getHeight() - 33, getWidth() / 2 + 120, 32, juce::Justification::centredLeft);
        g.drawText ("EMBERLINE  " + u8 (kDot) + "  network audio over VBAN", getWidth() / 2, getHeight() - 33, getWidth() / 2 - 22, 32, juce::Justification::centredRight);
    }

    void resized() override
    {
        const int sideW = 250;
        sideArea = { 0, 64, sideW, getHeight() - 64 - 34 };
        sourceBox.setBounds (getWidth() - 22 - 230, 18, 230, 28);
        recBtn.setBounds (getWidth() - 22 - 230 - 200 - 176, 16, 176, 32);
        int y = 122;
        typeBox.setVisible (devices.getAvailableDeviceTypes().size() > 1);
        if (typeBox.isVisible()) { typeBox.setBounds (18, y, sideW - 36, 32); y += 58; }
        deviceBox.setBounds (18, y, sideW - 36, 32); y += 58;
        rateBox.setBounds (18, y, (sideW - 44) / 2, 32); bufferBox.setBounds (18 + (sideW - 44) / 2 + 8, y, (sideW - 44) / 2, 32); y += 40;
        y += 92;
        latency.setBounds (14, y, sideW - 28, 22); y += 80;
        y += 30;
        recEnable.setBounds (18, y, sideW - 36, 24); y += 54;
        folderBtn.setBounds (18, y, 110, 24); y += 70;
        pushEnable.setBounds (18, y, sideW - 36, 24); y += 28;                 // [push2]
        pushStandalone.setBounds (18, y, sideW - 36, 24);
        const auto main = juce::Rectangle<int> (sideW + 1, 64, getWidth() - sideW - 1, getHeight() - 64 - 34).reduced (22, 16);
        noticeArea = notice.isNotEmpty() ? main.withTop (main.getBottom() - 52) : juce::Rectangle<int>();
        const auto area = notice.isNotEmpty() ? main.withTrimmedBottom (62) : main;
        view.setBounds (area.withTrimmedRight (-12));
        waiting.setBounds (area);
        layoutStreams();
    }

private:
    Settings settings;
    juce::AudioDeviceManager devices;
    bridge::Receiver rx;
    bridge::SpanteControl spante;             // [spante] DriftOS units: find, start, keep alive
    juce::ComboBox typeBox, deviceBox, rateBox, bufferBox, sourceBox;
    juce::Slider latency;
    juce::ToggleButton recEnable, pushEnable, pushStandalone;
    push2::Forward push;                      // [push2]
    juce::String pushStatus;
    juce::TextButton folderBtn;
    RecButton recBtn;
    juce::Viewport view;
    StreamsView streamsView { *this };
    WaitingView waiting;
    juce::TooltipWindow tips { this, 700 };
    juce::Rectangle<int> sideArea, noticeArea;
    std::atomic<double> targetMs { 10.0 };
    double rate = 48000.0;
    juce::String deviceError, notice;
    bool noticeInfo = false;
    std::vector<std::shared_ptr<bridge::Stream>> shown;
    std::set<juce::String> solo, mutes;
    std::unique_ptr<bridge::Take> take;
    juce::File recFolder, lastTake;
    double lastTakeAt = -100.0, lastAliveAt = 0.0;
    bool anyAlive = false;
    int driftPpm = 0, lostTotal = 0, gapsTotal = 0, gapsRecent = 0, streamsOn = 0, streamsAll = 0, ticks = 0, sourceTextW = 120;
    std::vector<std::pair<double, int>> gapHistory;
    juce::StringArray sourceIps;
    std::vector<bool> sourceDrift;            // per sourceIps entry: a DriftOS unit (SPante) rather than EMBER16

    int outputCount() const
    {
        if (auto* d = devices.getCurrentAudioDevice()) return d->getActiveOutputChannels().countNumberOfSetBits();
        return 2;
    }

    // -- devices
    // Mac: the EMBERLINE device (mac/driver, 40 ch loopback for DAWs) as the output, when it is installed
    void useEmberlineDevice()
    {
        if (auto* t = devices.getCurrentDeviceTypeObject())
            for (auto& n : t->getDeviceNames (false))
                if (n == "EMBERLINE")
                {
                    auto s = devices.getAudioDeviceSetup();
                    s.outputDeviceName = n; s.inputDeviceName = {};
                    devices.setAudioDeviceSetup (s, true);
                    return;
                }
    }
    void enableAllOutputs()
    {
        auto* d = devices.getCurrentAudioDevice();
        if (d == nullptr) return;
        auto s = devices.getAudioDeviceSetup();
        const int n = d->getOutputChannelNames().size();
        if (s.outputChannels.countNumberOfSetBits() == n && ! s.useDefaultOutputChannels) return;
        s.useDefaultOutputChannels = false; s.outputChannels.clear(); s.outputChannels.setRange (0, n, true);
        s.useDefaultInputChannels = false; s.inputChannels.clear();
        devices.setAudioDeviceSetup (s, true);
    }
    void applySetup (juce::AudioDeviceManager::AudioDeviceSetup s)
    {
        deviceError = devices.setAudioDeviceSetup (s, true);
        enableAllOutputs(); saveDevice(); refreshDeviceBoxes(); repaint();
    }
    void saveDevice() { if (auto x = devices.createStateXml()) settings.f().setValue ("audioDevice", x.get()); }
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refreshDeviceBoxes(); repaint(); }
    void refreshDeviceBoxes()
    {
        typeBox.clear (juce::dontSendNotification);
        int id = 1;
        for (auto* t : devices.getAvailableDeviceTypes()) typeBox.addItem (t->getTypeName(), id++);
        typeBox.setText (devices.getCurrentAudioDeviceType(), juce::dontSendNotification);
        deviceBox.clear (juce::dontSendNotification);
        if (auto* t = devices.getCurrentDeviceTypeObject())
        {
            id = 1;
            for (auto& n : t->getDeviceNames (false)) deviceBox.addItem (n, id++);
        }
        auto* d = devices.getCurrentAudioDevice();
        deviceBox.setText (d != nullptr ? d->getName() : juce::String ("No audio device"), juce::dontSendNotification);
        rateBox.clear (juce::dontSendNotification); bufferBox.clear (juce::dontSendNotification);
        if (d != nullptr)
        {
            auto khz = [] (double r) { return juce::String (r / 1000.0, std::fmod (r, 1000.0) != 0.0 ? 1 : 0) + " kHz"; };
            id = 1;
            for (auto r : d->getAvailableSampleRates()) rateBox.addItem (khz (r), id++);
            rateBox.setText (khz (d->getCurrentSampleRate()), juce::dontSendNotification);
            id = 1;
            for (auto b : d->getAvailableBufferSizes()) bufferBox.addItem (juce::String (b), id++);
            bufferBox.setText (juce::String (d->getCurrentBufferSizeSamples()), juce::dontSendNotification);
        }
    }

    // -- which SP-16
    void refreshSources()
    {
        const auto only = rx.getOnlyFrom();
        const auto drift = spante.chosen();
        juce::StringArray ips, driftIps;
        for (auto& u : spante.units()) driftIps.addIfNotAlreadyThere (u.ip);
        if (drift.isNotEmpty()) driftIps.addIfNotAlreadyThere (drift);
        for (auto& sender : rx.senders()) if (! driftIps.contains (sender.first)) ips.addIfNotAlreadyThere (sender.first);
        if (only.isNotEmpty() && drift.isEmpty()) ips.addIfNotAlreadyThere (only);
        ips.sort (true); driftIps.sort (true);
        juce::StringArray all (ips); all.addArray (driftIps);
        std::vector<bool> kinds ((size_t) ips.size(), false);
        kinds.resize ((size_t) all.size(), true);
        if (all == sourceIps && kinds == sourceDrift && sourceBox.getNumItems() > 0) return;
        sourceIps = all; sourceDrift = kinds;
        sourceBox.clear (juce::dontSendNotification);
        sourceBox.addItem ("any SP-16", 1);
        for (int i = 0; i < all.size(); ++i) sourceBox.addItem ((kinds[(size_t) i] ? "DriftOS  " : "SP-16  ") + all[i], 2 + i);
        int sel = 1;
        for (int i = 0; i < all.size(); ++i)
            if (drift.isNotEmpty() ? (kinds[(size_t) i] && all[i] == drift) : (! kinds[(size_t) i] && all[i] == only)) sel = 2 + i;
        sourceBox.setSelectedId (sel, juce::dontSendNotification);
        sourceTextW = (int) ui::width (ui::bodySemi (13.5f), sourceBox.getText());
        repaint (0, 0, getWidth(), 64);
    }
    void pickSource()
    {
        const int id = sourceBox.getSelectedId();
        const auto ip = id >= 2 ? sourceIps[id - 2] : juce::String();
        const bool drift = id >= 2 && (size_t) (id - 2) < sourceDrift.size() && sourceDrift[(size_t) (id - 2)];
        // [spante] a DriftOS unit only sends on request: picking it selects it (and reserves it); anything else releases it
        rx.setSpanteSource (drift ? ip : juce::String());
        spante.choose (drift ? ip : juce::String());
        rx.setOnlyFrom (ip);
        settings.f().setValue ("onlyFrom", ip);
        settings.f().setValue ("driftos", drift);
        sourceTextW = (int) ui::width (ui::bodySemi (13.5f), sourceBox.getText());
        repaint (0, 0, getWidth(), 64);
    }

    // -- routing / mute (remembered per stream name)
    void applySaved (bridge::Stream& s)
    {
        // first time: the SP-16's own order (master on 1-2, track n on outputs 2n+1 .. 2n+2, the 8 outputs on 1-8)
        if (s.name == "SP16-MASTER" || s.name == "SP16-OUTS") s.outFirst.store (0);
        // EMBER16's SP16-BUSES (FX return, phones, dry input): after the 16 tracks (outputs 35-40), off until routed
        else if (s.name == "SP16-BUSES") { s.outFirst.store (34); for (int p = 0; p < 3; ++p) s.pairOut[p].store (-1); }
        else if (s.name.startsWith ("SP16-T") && s.name.substring (6, 8).getIntValue() > 0) s.outFirst.store (2 * s.name.substring (6, 8).getIntValue());
        // [spante] DriftOS, the same order: master on 1-2 (FX return, phones and the dry input off: one mix at a time),
        // track n on 2n+1 .. 2n+2
        else if (s.name == "DRIFTOS-MIXES") { s.outFirst.store (0); for (int p = 1; p < 4; ++p) s.pairOut[p].store (-1); }
        else if (s.name.startsWith ("DRIFTOS-T") && firstTrack (s.name) > 0) s.outFirst.store (2 * firstTrack (s.name));
        std::unique_ptr<juce::XmlElement> x (settings.f().getXmlValue ("routing"));
        if (x == nullptr) return;
        for (auto* e : x->getChildWithTagNameIterator ("stream"))
        {
            if (e->getStringAttribute ("name") != s.name) continue;
            s.enabled.store (e->getBoolAttribute ("enabled", true));
            s.outFirst.store (e->getIntAttribute ("outFirst", s.outFirst.load()));
            for (auto* p : e->getChildWithTagNameIterator ("pair"))
            {
                const int i = p->getIntAttribute ("i", -1);
                if (i < 0 || i >= s.pairs()) continue;
                s.pairOut[i].store (p->getIntAttribute ("out", bridge::Stream::kFollow));
                s.pairMono[i].store (p->getBoolAttribute ("mono"));
                if (p->getBoolAttribute ("mute")) mutes.insert (s.name + "/" + juce::String (i));
            }
        }
    }
    void saveRouting()
    {
        std::unique_ptr<juce::XmlElement> old (settings.f().getXmlValue ("routing"));
        juce::XmlElement x ("routing");
        std::set<juce::String> done;
        for (auto& s : shown)
        {
            if (done.count (s->name)) continue;
            auto* e = x.createNewChildElement ("stream");
            e->setAttribute ("name", s->name); e->setAttribute ("enabled", s->enabled.load()); e->setAttribute ("outFirst", s->outFirst.load());
            for (int p = 0; p < s->pairs(); ++p)
            {
                auto* q = e->createNewChildElement ("pair");
                q->setAttribute ("i", p); q->setAttribute ("out", s->pairOut[p].load()); q->setAttribute ("mono", s->pairMono[p].load());
                q->setAttribute ("mute", isMuted (s->name + "/" + juce::String (p)));
            }
            done.insert (s->name);
        }
        if (old != nullptr)                                                // keep the streams not seen this run
            for (auto* e : old->getChildWithTagNameIterator ("stream"))
                if (done.count (e->getStringAttribute ("name")) == 0) x.addChildElement (new juce::XmlElement (*e));
        settings.f().setValue ("routing", &x);
    }
    void applyGains()
    {
        for (auto& s : shown)
            for (int p = 0; p < s->pairs(); ++p)
            {
                const auto k = s->name + "/" + juce::String (p);
                s->pairGain[p].store ((solo.empty() ? ! isMuted (k) : isSolo (k)) ? 1.0f : 0.0f);
            }
        streamsView.repaint();
        for (auto* c : streamsView.getChildren()) c->repaint();
    }

    // -- record
    void chooseFolder()
    {
        auto fc = std::make_shared<juce::FileChooser> ("Folder for recordings", recFolder);
        fc->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this, fc] (const juce::FileChooser& c)
        {
            if (c.getResult() == juce::File()) return;
            recFolder = c.getResult(); settings.f().setValue ("recordFolder", recFolder.getFullPathName()); repaint();
        });
    }
    void startRecording()
    {
        if (devices.getCurrentAudioDevice() == nullptr) { setNotice ("Pick an audio device first: recording runs with the audio.", false); return; }
        if (shown.empty()) { setNotice ("Nothing to record yet: no audio from the SP-16.", false); return; }
        recFolder.createDirectory();
        take = std::make_unique<bridge::Take> (recFolder);
        if (! take->valid()) { setNotice ("Can't write to " + recFolder.getFullPathName() + ". Pick another folder.", false); take.reset(); return; }
        for (auto& s : shown) s->recPending.store (take->add (*s));
        rx.requestRecord (true);
        recBtn.recording = true; recBtn.since = juce::Time::getMillisecondCounterHiRes() * 0.001; recBtn.repaint();
    }
    void stopRecording()
    {
        rx.requestRecord (false);
        for (int i = 0; i < 100 && rx.recording() && devices.getCurrentAudioDevice() != nullptr; ++i) juce::Thread::sleep (5);
        for (auto& s : rx.streams()) s->recPending.store (nullptr);
        for (auto& s : shown) s->recPending.store (nullptr);
        if (take)
        {
            lastTake = take->getFolder();
            const int files = take->files(), dropped = take->dropped();
            take.reset();
            lastTakeAt = juce::Time::getMillisecondCounterHiRes() * 0.001;
            setNotice ("Saved " + juce::String (files) + " WAV files to " + lastTake.getFullPathName().replace (juce::File::getSpecialLocation (juce::File::userHomeDirectory).getFullPathName(), "~")
                       + (dropped ? "  (the disk was too slow: some audio is missing)" : "") + ".  Click to show them.", true);
        }
        recBtn.recording = false; recBtn.repaint();
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (noticeInfo && noticeArea.contains (e.getPosition()) && lastTake.isDirectory()) lastTake.revealToUser();
    }
    void setNotice (const juce::String& t, bool info)
    {
        if (t == notice && info == noticeInfo) return;
        notice = t; noticeInfo = info; resized(); repaint();
    }

    // -- the streams area
    void layoutStreams()
    {
        const int w = view.getWidth() - 12;
        streamsView.setSize (juce::jmax (100, w), juce::jmax (10, streamsView.idealHeight (w)));
    }
    void timerCallback() override
    {
        ++ticks;
        auto v = rx.streams();
        bool changed = v.size() != shown.size();
        for (size_t i = 0; ! changed && i < v.size(); ++i) changed = shown[i] != v[i];
        if (changed)
        {
            if (take) stopRecording();                                     // the streams changed under the take
            for (auto& s : v) if (std::find (shown.begin(), shown.end(), s) == shown.end()) applySaved (*s);
            shown = v;
            streamsView.rebuild (v); applyGains(); layoutStreams();
            waiting.setVisible (shown.empty()); view.setVisible (! shown.empty());
            repaint();
        }
        streamsView.tick();
        if (waiting.isVisible()) waiting.repaint();
        if (recBtn.recording) recBtn.repaint();
        if (ticks % 12 == 1) health();
        if (ticks % 12 == 5 && push.running() && push.status() != pushStatus) { pushStatus = push.status(); repaint (sideArea); }
    }
    // [push2] (re)start the forwarding to the picked SP-16 ("" = the first EMBER16 that answers on the LAN)
    void applyPush()
    {
        push.stop();
        pushStatus.clear();
        if (pushEnable.getToggleState()) push.start (rx.getOnlyFrom(), pushStandalone.getToggleState());
        pushStandalone.setEnabled (pushEnable.getToggleState());
        repaint();
    }
    // [latency] every ~2 s: what each part of the chain adds right now (the measured receive buffer, not the slider),
    // so the SP-16 -> app delay can be read without an audio interface. Written to <app data>/EMBERLINE Bridge/latency.log
    void writeLatencyLog()
    {
        auto* d = devices.getCurrentAudioDevice();
        if (d == nullptr) return;
        const double sr = juce::jmax (1.0, d->getCurrentSampleRate());
        const int buf = d->getCurrentBufferSizeSamples(), outLat = d->getOutputLatencyInSamples();
        juce::String line = juce::Time::getCurrentTime().formatted ("%H:%M:%S") + "  device \"" + d->getName() + "\" "
            + juce::String ((int) sr) + " Hz, buffer " + juce::String (buf) + " (" + juce::String (buf * 1000.0 / sr, 2)
            + " ms), reported out latency " + juce::String (outLat * 1000.0 / sr, 2) + " ms, receive target "
            + juce::String (latency.getValue(), 1) + " ms, audio load " + juce::String (juce::roundToInt (devices.getCpuUsage() * 100.0))
            + " %, too late " + juce::String (devices.getXRunCount());
        for (auto& s : shown)
            if (s->alive())
                line << "\n    " << s->name << " (" << s->from << ", " << s->inRate << " Hz): buffer now "
                     << juce::String (s->fillMs.load(), 2) << " ms, drift " << juce::String (s->ratioPpm.load(), 0)
                     << " ppm, gaps " << s->underruns.load() << ", lost " << s->lost.load()
                     << ", thrown away " << s->overruns.load() << ", back in time " << s->resyncs.load();
        auto f = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("EMBERLINE Bridge").getChildFile ("latency.log");
        f.getParentDirectory().createDirectory();
        if (f.getSize() > 2000000) f.deleteFile();
        f.appendText (line + "\n", false, false, "\n");
    }
    void health()
    {
        const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
        anyAlive = false; lostTotal = 0; gapsTotal = 0; streamsOn = 0; streamsAll = (int) shown.size();
        for (auto& s : shown)
        {
            const bool alive = s->alive();
            if (alive && ! anyAlive) driftPpm = (int) std::lrint (s->ratioPpm.load());
            anyAlive = anyAlive || alive; lostTotal += s->lost.load(); gapsTotal += s->underruns.load();
            if (s->enabled.load()) ++streamsOn;
        }
        if (anyAlive || shown.empty()) lastAliveAt = now;
        if (ticks % 48 == 1) writeLatencyLog();
        gapHistory.push_back ({ now, gapsTotal });
        while (! gapHistory.empty() && now - gapHistory.front().first > 10.0) gapHistory.erase (gapHistory.begin());
        gapsRecent = gapHistory.empty() ? 0 : gapsTotal - gapHistory.front().second;
        refreshSources();
        // what to tell the user, most important first
        juce::String w;
        if (! rx.listening()) w = "Port " + juce::String (rx.port()) + " is busy: another VBAN app (Voicemeeter, VB-Audio Matrix) is listening on this computer. Close its VBAN input, or use that app instead.";
        else if (devices.getCurrentAudioDevice() == nullptr) w = "No audio device. Pick one on the left." + (deviceError.isNotEmpty() ? " (" + deviceError + ")" : juce::String());
        else if (spante.chosen().isNotEmpty() && ! spante.listening()) w = "Can't reach DriftOS units: port 52167 is in use on this computer (is DriftNet open?). Quit it, then pick the unit again.";
        else if (spante.chosen().isNotEmpty() && rx.spantePortsBusy().isNotEmpty()) w = "DriftOS audio ports " + rx.spantePortsBusy() + " are in use on this computer (is DriftNet open?). Quit it, then pick the unit again.";
        else if (spante.getState() == bridge::SpanteControl::State::busy) w = "The DriftOS SP-16 at " + spante.chosen() + " is already sending to another computer. Stop it there; the Bridge takes over when it is free.";
        else if (spante.chosen().isNotEmpty() && shown.empty() && spante.getState() == bridge::SpanteControl::State::idle) w = "Waiting for the DriftOS SP-16 at " + spante.chosen() + ". On the unit: UTILITY > AUDIO > NETWORK AUDIO = AUTO, same network.";
        else if (! shown.empty() && now - lastAliveAt > 5.0) w = "No audio from the SP-16 for " + juce::String ((int) (now - lastAliveAt)) + " s. Check SEND on the unit, and that both are on the same network.";
        else if (gapsRecent > 0) w = "Gaps in the audio. Raise the receive buffer, or use a network cable instead of Wi-Fi.";
        else if (take && take->dropped() > 0) w = "The disk can't keep up with the recording: some audio was dropped.";
        if (w.isNotEmpty()) setNotice (w, false);
        else if (! (noticeInfo && now - lastTakeAt < 20.0)) setNotice ({}, false);
        repaint();
    }

    // -- audio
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
    const juce::String getApplicationVersion() override { return "0.2.3 TEST 2"; }
    void initialise (const juce::String&) override
    {
        lnf = std::make_unique<ui::Lnf>();
        juce::LookAndFeel::setDefaultLookAndFeel (lnf.get());
        window = std::make_unique<Window>();
        window->setUsingNativeTitleBar (true);
        window->setContentOwned (new MainComponent(), true);
        window->setResizable (true, true);
        window->setResizeLimits (900, 660, 4000, 3000);
        window->centreWithSize (window->getWidth(), window->getHeight());
        window->setVisible (true);
        // testing: EMBER16_BRIDGE_SNAPSHOT=<file.png> saves a picture of the window after EMBER16_BRIDGE_SNAPSHOT_SECS (6) s
        const auto f = juce::SystemStats::getEnvironmentVariable ("EMBER16_BRIDGE_SNAPSHOT", {});
        if (f.isNotEmpty())
            juce::Timer::callAfterDelay (1000 * juce::jmax (1, juce::SystemStats::getEnvironmentVariable ("EMBER16_BRIDGE_SNAPSHOT_SECS", "6").getIntValue()), [this, f]
            {
                if (window == nullptr) return;
                auto* c = window->getContentComponent();
                juce::FileOutputStream o { juce::File (f) };
                if (o.openedOk()) { o.setPosition (0); o.truncate(); juce::PNGImageFormat().writeImageToStream (c->createComponentSnapshot (c->getLocalBounds(), true, 1.0f), o); }
            });
    }
    void shutdown() override { window.reset(); juce::LookAndFeel::setDefaultLookAndFeel (nullptr); lnf.reset(); }
    void systemRequestedQuit() override { quit(); }
private:
    std::unique_ptr<ui::Lnf> lnf;
    struct Window final : juce::DocumentWindow
    {
        Window() : juce::DocumentWindow ("EMBERLINE Bridge", ui::bg, juce::DocumentWindow::allButtons) {}
        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION (BridgeApp)
