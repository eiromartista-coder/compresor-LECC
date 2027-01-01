#include "PluginEditor.h"

static const juce::Colour red (0xffff2340), glow (0xffff5a66), panel (0xff1b171c), raised (0xff2a242b);

// Disco con relieve y borde estriado
static void drawDisc (juce::Graphics& g, juce::Rectangle<float> r)
{
    juce::Path disc;
    disc.addEllipse (r);
    juce::DropShadow (juce::Colours::black.withAlpha (0.7f), 16, { 0, 8 }).drawForPath (g, disc);
    g.setGradientFill (juce::ColourGradient (raised.brighter (0.25f), r.getX(), r.getY(), panel.darker (0.6f), r.getRight(), r.getBottom(), false));
    g.fillPath (disc);
    const auto c = r.getCentre();
    const float outer = r.getWidth() * 0.5f - 1.0f;
    g.setColour (juce::Colours::white.withAlpha (0.14f));
    for (int i = 0; i < 48; ++i)
    {
        const float a = juce::MathConstants<float>::twoPi * (float) i / 48.0f;
        g.drawLine ({ c.getPointOnCircumference (outer - 6.0f, a), c.getPointOnCircumference (outer, a) }, 1.5f);
    }
    g.setColour (panel);
    g.fillEllipse (r.reduced (9.0f));
}

static void drawGlowArc (juce::Graphics& g, juce::Rectangle<float> r, float from, float to)
{
    juce::Path arc;
    arc.addCentredArc (r.getCentreX(), r.getCentreY(), r.getWidth() * 0.5f, r.getHeight() * 0.5f, 0.0f, from, to, true);
    g.setColour (red.withAlpha (0.25f));
    g.strokePath (arc, juce::PathStrokeType (10.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (glow);
    g.strokePath (arc, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void LeccLook::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& colour, bool over, bool down)
{
    const auto r = b.getLocalBounds().toFloat().reduced (7.0f, 6.0f).translated (0.0f, down ? 1.5f : 0.0f);
    const bool hero = r.getHeight() > 40.0f;
    juce::Path pill;
    pill.addRoundedRectangle (r, r.getHeight() * 0.5f);
    juce::DropShadow (hero ? colour.withAlpha (0.65f) : juce::Colours::black.withAlpha (0.6f), 7, { 0, hero ? 0 : 3 }).drawForPath (g, pill);
    const auto base = over ? colour.brighter (0.12f) : colour;
    g.setGradientFill (juce::ColourGradient (base.darker (hero ? 0.9f : 0.2f), r.getX(), r.getY(), base.brighter (hero ? 0.35f : 0.05f), r.getRight(), r.getY(), false));
    g.fillPath (pill);
    g.setColour (juce::Colours::white.withAlpha (0.14f));
    g.strokePath (pill, juce::PathStrokeType (1.0f));
    if (hero)
    {
        juce::Path arrow;
        const float x = r.getRight() - 34.0f, y = r.getCentreY();
        arrow.addTriangle (x, y - 8.0f, x + 14.0f, y, x, y + 8.0f);
        g.setColour (panel);
        g.fillPath (arrow);
    }
}

void LeccLook::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end, juce::Slider& s)
{
    const auto area = juce::Rectangle<int> (x, y, w, h).toFloat();
    const float size = juce::jmin (area.getWidth(), area.getHeight()) - 4.0f;
    const auto r = area.withSizeKeepingCentre (size, size);
    drawDisc (g, r);
    drawGlowArc (g, r.reduced (17.0f), start, start + pos * (end - start));
    g.setColour (juce::Colours::white);
    g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    g.drawText (juce::String (s.getValue(), 1), r, juce::Justification::centred);
}

LeccEditor::LeccEditor (LeccProcessor& p)
    : AudioProcessorEditor (p), proc (p),
      threshAttach (p.params, "thresh", thresh),
      volumeAttach (p.params, "volume", volume),
      bypassAttach (p.params, "bypass", bypassButton)
{
    setLookAndFeel (&look);
    for (auto* k : { &thresh, &volume })
    {
        k->setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        k->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        addAndMakeVisible (k);
    }
    bypassButton.setClickingTogglesState (true);
    bypassButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xffc0101f));
    bypassButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff12a84b));
    for (auto* b : { &readButton, &bypassButton, &saveButton })
    {
        b->setColour (juce::TextButton::textColourOffId, juce::Colours::white);
        b->setColour (juce::TextButton::textColourOnId, juce::Colours::white);
        addAndMakeVisible (b);
    }
    readButton.onClick = [this] { proc.toggleRead(); };

    juce::Component::SafePointer<LeccEditor> safe (this);
    saveButton.onClick = [this, safe]
    {
        chooser = std::make_unique<juce::FileChooser> ("Guardar automatizacion",
            juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("LECC_voz.fnv"), "*.fnv");
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
            [safe] (const juce::FileChooser& fc)
            {
                const auto file = fc.getResult();
                if (safe != nullptr && file != juce::File() && safe->proc.saveAutomation (file.withFileExtension ("fnv")))
                    safe->savedTicks = 90;
            });
    };

    setSize (760, 360);
    timerCallback();
    startTimerHz (30);
}

void LeccEditor::resized()
{
    thresh.setBounds (75, 75, 160, 160);
    volume.setBounds (525, 75, 160, 160);
    readButton.setBounds (45, 270, 190, 52);
    saveButton.setBounds (245, 270, 340, 52);
    bypassButton.setBounds (595, 270, 120, 52);
}

void LeccEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff2b2630));
    const auto body = getLocalBounds().toFloat().reduced (20.0f);
    juce::Path box;
    box.addRoundedRectangle (body, 42.0f);
    juce::DropShadow (red.withAlpha (0.55f), 20, { 0, 6 }).drawForPath (g, box);
    g.setGradientFill (juce::ColourGradient (raised, body.getX(), body.getY(), panel.darker (0.4f), body.getRight(), body.getBottom(), false));
    g.fillPath (box);

    g.setColour (glow);
    g.setFont (juce::FontOptions (26.0f, juce::Font::bold));
    g.drawText ("LECC", 48, 32, 100, 30, juce::Justification::centredLeft);
    g.setColour (juce::Colours::white);
    g.setFont (juce::FontOptions (13.0f, juce::Font::bold));
    g.drawText ("UMBRAL (dB)", 75, 238, 160, 20, juce::Justification::centred);
    g.drawText ("VOLUMEN (dB)", 525, 238, 160, 20, juce::Justification::centred);

    const juce::Rectangle<float> meter (355.0f, 62.0f, 50.0f, 160.0f);
    g.setColour (juce::Colours::black.withAlpha (0.6f));
    g.fillRoundedRectangle (meter, 10.0f);
    const float db = proc.outDb.load();
    auto bar = meter;
    g.setColour (glow);
    g.fillRoundedRectangle (bar.removeFromBottom (meter.getHeight() * juce::jlimit (0.0f, 1.0f, (db + 48.0f) / 48.0f)), 10.0f);
    const float mark = meter.getBottom() - meter.getHeight() * (33.0f / 48.0f);
    g.setColour (juce::Colours::white);
    g.fillRect (345.0f, mark, 70.0f, 2.0f);
    g.drawText ("-15", 418, (int) mark - 9, 40, 18, juce::Justification::centredLeft);
    g.drawText (db <= -99.0f ? juce::String ("-- dB RMS") : juce::String (db, 1) + " dB RMS", 300, 228, 160, 18, juce::Justification::centred);
    g.setColour (glow);
    g.drawText ("COMPRIME " + juce::String (proc.reduction.load(), 1) + " dB", 300, 248, 160, 18, juce::Justification::centred);
}

void LeccEditor::timerCallback()
{
    const bool reading = proc.mode.load() == LeccProcessor::reading;
    readButton.setButtonText (reading ? "TERMINAR" : "1. LEER VOZ");
    readButton.setColour (juce::TextButton::buttonColourId, reading ? red : red.darker (0.35f));
    saveButton.setButtonText (savedTicks > 0 ? "GUARDADO" : "2. GUARDAR AUTOMATIZACION");
    saveButton.setColour (juce::TextButton::buttonColourId, savedTicks > 0 ? juce::Colour (0xff12a84b) : red);
    if (savedTicks > 0) --savedTicks;
    repaint();
}
