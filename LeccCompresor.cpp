#include <juce_audio_utils/juce_audio_utils.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#include <atomic>
#include <algorithm>


// Nivelador en vivo: RMS de 30 ms, lleva la voz a -10; bajo el umbral no hace nada
struct Comp
{
    float a = 0, b = 0, ms = 0, db = 0, red = 0;
    void prepare (double rate)
    {
        a = (float) std::exp (-1.0 / (0.015 * rate)); b = (float) std::exp (-1.0 / (0.01 * rate));
        ms = db = red = 0;
    }
    float process (float power, float floorDb)
    {
        ms = a * ms + (1 - a) * power;
        const float level = 10.0f * std::log10 (ms + 1.0e-10f);
        float want = level >= floorDb ? -10.0f - level : 0.0f;
        want = want > 18.0f ? 18.0f : (want < -24.0f ? -24.0f : want);
        db = b * db + (1 - b) * want;
        red = -db;
        return std::pow (10.0f, db / 20.0f);
    }
};

// Archivo de estado (.fnv) del articulador de FL Studio
namespace fnv
{
inline void put32 (std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back ((uint8_t) (v >> (8 * i))); }
inline void putDouble (std::vector<uint8_t>& o, double d)
{
    uint64_t v; std::memcpy (&v, &d, 8);
    for (int i = 0; i < 8; ++i) o.push_back ((uint8_t) (v >> (8 * i)));
}

// Deja solo los puntos necesarios (error maximo tol, en dB)
inline std::vector<size_t> simplify (const std::vector<float>& c, float tol)
{
    std::vector<bool> keep (c.size(), false);
    keep.front() = keep.back() = true;
    std::vector<std::pair<size_t, size_t>> todo { { 0, c.size() - 1 } };
    while (! todo.empty())
    {
        const auto s = todo.back(); todo.pop_back();
        float worst = tol; size_t at = 0;
        for (size_t i = s.first + 1; i < s.second; ++i)
        {
            const float t = (float) (i - s.first) / (float) (s.second - s.first);
            const float e = std::fabs (c[i] - (c[s.first] + t * (c[s.second] - c[s.first])));
            if (e > worst) { worst = e; at = i; }
        }
        if (at != 0) { keep[at] = true; todo.push_back ({ s.first, at }); todo.push_back ({ at, s.second }); }
    }
    std::vector<size_t> out;
    for (size_t i = 0; i < c.size(); ++i) if (keep[i]) out.push_back (i);
    return out;
}

// curve: ganancia en dB cada hopSeconds. La perilla Ganancia va de -24 a +24 dB.
inline std::vector<uint8_t> make (const std::vector<float>& curve, double hopSeconds, double bpm)
{
    std::vector<uint8_t> o;
    if (curve.size() < 2) return o;
    const auto idx = simplify (curve, 0.25f);
    put32 (o, 4); put32 (o, 3); put32 (o, (uint32_t) idx.size());
    double previous = 0.0;
    for (size_t k = 0; k < idx.size(); ++k)
    {
        const double beat = (double) idx[k] * hopSeconds * bpm / 60.0;
        double value = (curve[idx[k]] + 24.0) / 48.0;
        value = value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value);
        putDouble (o, beat - previous);
        putDouble (o, value);
        previous = beat;
        put32 (o, 0);                                                   // tension
        put32 (o, k == 0 ? 0u : (k + 1 == idx.size() ? 0x102u : 2u));   // tipo de punto
    }
    put32 (o, 1);
    for (int i = 0; i < 4; ++i) put32 (o, 0xffffffffu);
    put32 (o, 0x80); put32 (o, 0x80); put32 (o, 0); put32 (o, 0x80);
    return o;
}
}


class LeccProcessor : public juce::AudioProcessor, private juce::Timer
{
public:
    enum Mode { idle = 0, reading, writing };
    static constexpr float targetDb = -10.0f;
    static constexpr int maxHops = 120000;   // 20 minutos en pasos de 10 ms

    LeccProcessor();
    ~LeccProcessor() override;

    void prepareToPlay (double sampleRate, int) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "LECC Compresor"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    void toggleRead();
    void toggleWrite();
    void reset();
    bool hasReading() const;
    void buildCurve();
    const std::vector<float>& getCurve() const { return curve; }
    float getEnergy (int i) const { return energy[(size_t) i].load(); }
    bool saveAutomation (const juce::File&);

    juce::AudioProcessorValueTreeState params;
    std::atomic<int> mode { idle };
    std::atomic<float> inDb { -100.0f }, outDb { -100.0f }, reduction { 0.0f };

private:
    void timerCallback() override;
    void endGesture();

    std::vector<std::atomic<float>> energy;   // copia interna de la lectura (-1 = sin leer)
    std::vector<float> curve;                 // ganancia en dB por paso
    juce::RangedAudioParameter* gainParam = nullptr;
    juce::SmoothedValue<float> smoothGain;
    std::atomic<juce::int64> playSample { 0 };
    std::atomic<bool> playing { false };
    double rate = 44100.0;
    int hop = 441, hopCount = 0;
    juce::int64 currentHop = -1, internalPos = 0;
    double hopSum = 0.0;
    float inPower = 0.0f, outPower = 0.0f;
    bool gesture = false;
    Comp comp;
    std::atomic<double> bpm { 120.0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LeccProcessor)
};


class LeccLook : public juce::LookAndFeel_V4
{
public:
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool, bool) override;
    void drawRotarySlider (juce::Graphics&, int, int, int, int, float, float, float, juce::Slider&) override;
    juce::Font getTextButtonFont (juce::TextButton&, int height) override
    {
        return juce::Font (juce::FontOptions (height > 50 ? 19.0f : 13.0f, juce::Font::bold));
    }
};

class LeccEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit LeccEditor (LeccProcessor&);
    ~LeccEditor() override { stopTimer(); setLookAndFeel (nullptr); }
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;

    LeccLook look;
    LeccProcessor& proc;
    juce::Slider thresh, volume, gainSlider;
    juce::TextButton readButton, autoButton { "AUTO" }, bypassButton { "BYPASS" }, saveButton;
    std::unique_ptr<juce::FileChooser> chooser;
    int savedTicks = 0;
    float lastFloor = 0.0f;
    bool wasReading = false, dirty = true;
    juce::AudioProcessorValueTreeState::SliderAttachment threshAttach, volumeAttach, gainAttach;
    juce::AudioProcessorValueTreeState::ButtonAttachment bypassAttach, autoAttach;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LeccEditor)
};


static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "gain", 1 }, "Ganancia", juce::NormalisableRange<float> (-24.0f, 24.0f), 0.0f));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "sens", 1 }, "Sensibilidad", juce::NormalisableRange<float> (0.0f, 100.0f, 1.0f), 50.0f));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "floor", 1 }, "Umbral", juce::NormalisableRange<float> (-40.0f, -15.0f), -25.0f));
    l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "auto", 1 }, "Auto", true));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "volume", 1 }, "Volumen", juce::NormalisableRange<float> (-24.0f, 12.0f), 0.0f));
    l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false));
    return l;
}

LeccProcessor::LeccProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      params (*this, nullptr, "LECC", makeLayout()),
      energy ((size_t) maxHops)
{
    for (auto& e : energy) e.store (-1.0f);
    gainParam = params.getParameter ("gain");
    startTimerHz (60);
}

LeccProcessor::~LeccProcessor() { stopTimer(); }

bool LeccProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    const auto out = l.getMainOutputChannelSet();
    return out == l.getMainInputChannelSet()
        && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
}

void LeccProcessor::prepareToPlay (double sampleRate, int)
{
    rate = sampleRate;
    hop = juce::jmax (1, (int) std::lround (rate * 0.01));
    smoothGain.reset (rate, 0.01);
    currentHop = -1;
    comp.prepare (rate);
}

void LeccProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    const int chans = buffer.getNumChannels();
    if (chans == 0) return;

    bool isPlaying = false;
    juce::int64 pos = internalPos;
    if (auto* head = getPlayHead())
        if (auto info = head->getPosition())
        {
            isPlaying = info->getIsPlaying();
            if (auto tempo = info->getBpm()) if (mode.load() == reading) bpm.store (*tempo);
            if (auto t = info->getTimeInSamples()) pos = *t;
        }
    internalPos = pos + n;
    playSample.store (pos);
    playing.store (isPlaying);

    const int m = mode.load();
    const bool bypass = params.getRawParameterValue ("bypass")->load() > 0.5f;
    const float gainDb = params.getRawParameterValue ("gain")->load();
    // Mientras lee o escribe, el audio pasa intacto
    smoothGain.setTargetValue (juce::Decibels::decibelsToGain ((m == idle && ! bypass) ? gainDb : 0.0f));
    const float threshold = params.getRawParameterValue ("floor")->load();
    const float volume = juce::Decibels::decibelsToGain (params.getRawParameterValue ("volume")->load());
    const bool live = m == idle && params.getRawParameterValue ("auto")->load() > 0.5f;
    if (live) smoothGain.setTargetValue (1.0f);   // en AUTO no se usa la automatizacion
    const float coeff = (float) std::exp (-1.0 / (0.1 * rate));   // medidores, 100 ms

    for (int i = 0; i < n; ++i)
    {
        float p = 0.0f;
        for (int c = 0; c < chans; ++c) { const float x = buffer.getSample (c, i); p += x * x; }
        p /= (float) chans;

        const float g = smoothGain.getNextValue();
        const float total = bypass ? 1.0f : (live ? comp.process (p, threshold) : g) * volume;
        for (int c = 0; c < chans; ++c)
        {
            float y = buffer.getSample (c, i) * total;
            const float mag = std::fabs (y);      // proteccion suave de picos
            if (! bypass && mag > 0.8f) y = std::copysign (0.8f + 0.19f * std::tanh ((mag - 0.8f) / 0.19f), y);
            buffer.setSample (c, i, y);
        }

        inPower = coeff * inPower + (1.0f - coeff) * p;
        float q = 0.0f;
        for (int c = 0; c < chans; ++c) { const float y = buffer.getSample (c, i); q += y * y; }
        outPower = coeff * outPower + (1.0f - coeff) * q / (float) chans;

        if (m == reading && isPlaying && pos + i >= 0)
        {
            const juce::int64 h = (pos + i) / hop;
            if (h != currentHop) { currentHop = h; hopSum = 0.0; hopCount = 0; }
            hopSum += p;
            if (++hopCount >= hop / 2 && h < maxHops)
                energy[(size_t) h].store ((float) (hopSum / hopCount));
        }
    }

    const float in = juce::Decibels::gainToDecibels (std::sqrt (inPower), -100.0f);
    inDb.store (in);
    outDb.store (juce::Decibels::gainToDecibels (std::sqrt (outPower), -100.0f));
    reduction.store (bypass || ! live ? 0.0f : comp.red);
}

bool LeccProcessor::hasReading() const
{
    return std::any_of (energy.begin(), energy.end(), [] (const std::atomic<float>& e) { return e.load() > 1.0e-6f; });
}

void LeccProcessor::buildCurve()
{
    const float sens = params.getRawParameterValue ("sens")->load();

    int last = -1;
    for (int i = 0; i < maxHops; ++i) if (energy[(size_t) i].load() >= 0.0f) last = i;
    const int size = last + 1;
    curve.assign ((size_t) size, 0.0f);
    if (size == 0) return;

    std::vector<float> power ((size_t) size), db ((size_t) size), loud;
    for (int i = 0; i < size; ++i)
    {
        power[(size_t) i] = juce::jmax (0.0f, energy[(size_t) i].load());
        db[(size_t) i] = 10.0f * std::log10 (power[(size_t) i] + 1.0e-10f);
        if (power[(size_t) i] > 1.0e-6f) loud.push_back (power[(size_t) i]);
    }
    if (loud.empty()) return;

    std::sort (loud.begin(), loud.end());
    const float top = 10.0f * std::log10 (loud[(loud.size() - 1) * 9 / 10]);
    juce::ignoreUnused (top);
    const float floorDb = params.getRawParameterValue ("floor")->load();
    const double minGain = 220.0 - 2.4 * sens;   // mas sensibilidad = mas bloques

    // Tramos con voz, divididos donde el tamano de la onda cambia
    std::vector<std::pair<int, int>> todo, blocks;
    for (int i = 0; i < size;)
    {
        if (db[(size_t) i] < floorDb) { ++i; continue; }
        const int start = i;
        while (i < size && db[(size_t) i] >= floorDb) ++i;
        todo.push_back ({ start, i });
    }
    while (! todo.empty())
    {
        const auto s = todo.back(); todo.pop_back();
        const int n = s.second - s.first;
        double total = 0.0;
        for (int k = s.first; k < s.second; ++k) total += db[(size_t) k];
        double left = 0.0, best = minGain; int cut = -1;
        for (int k = 1; k < n; ++k)
        {
            left += db[(size_t) (s.first + k - 1)];
            if (k < 6 || n - k < 6) continue;      // bloque minimo de 60 ms
            const double d = left / k - (total - left) / (n - k);
            const double gain = d * d * k * (n - k) / n;
            if (gain > best) { best = gain; cut = s.first + k; }
        }
        if (cut < 0) blocks.push_back (s);
        else { todo.push_back ({ s.first, cut }); todo.push_back ({ cut, s.second }); }
    }

    // Un solo valor plano por bloque, segun su RMS
    std::vector<bool> voiced ((size_t) size, false);
    for (const auto& b : blocks)
    {
        double sum = 0.0;
        for (int k = b.first; k < b.second; ++k) sum += power[(size_t) k];
        const float rms = (float) (10.0 * std::log10 (sum / (b.second - b.first) + 1.0e-10));
        const float g = juce::jlimit (-24.0f, 18.0f, targetDb - rms);
        for (int k = b.first; k < b.second; ++k) { curve[(size_t) k] = g; voiced[(size_t) k] = true; }
    }

}

bool LeccProcessor::saveAutomation (const juce::File& file)
{
    if (! hasReading()) return false;
    mode.store (idle);
    endGesture();
    buildCurve();
    const auto data = fnv::make (curve, (double) hop / rate, bpm.load());
    return ! data.empty() && file.replaceWithData (data.data(), data.size());
}

void LeccProcessor::endGesture()
{
    if (gesture) { gainParam->endChangeGesture(); gesture = false; }
}

void LeccProcessor::timerCallback()
{
    if (mode.load() != writing || ! playing.load()) { endGesture(); return; }
    const juce::int64 h = playSample.load() / hop;
    if (h < 0 || h >= (juce::int64) curve.size()) { endGesture(); return; }
    if (! gesture) { gainParam->beginChangeGesture(); gesture = true; }
    gainParam->setValueNotifyingHost (gainParam->convertTo0to1 (curve[(size_t) h]));
}

void LeccProcessor::toggleRead()
{
    endGesture();
    if (mode.load() == reading) { mode.store (idle); return; }
    for (auto& e : energy) e.store (-1.0f);
    curve.clear();
    mode.store (reading);
}

void LeccProcessor::toggleWrite()
{
    if (mode.load() == writing) { mode.store (idle); endGesture(); return; }
    if (! hasReading()) return;
    mode.store (idle);
    buildCurve();
    mode.store (writing);
}

void LeccProcessor::reset()
{
    mode.store (idle);
    endGesture();
    for (auto& e : energy) e.store (-1.0f);
    curve.clear();
    gainParam->beginChangeGesture();
    gainParam->setValueNotifyingHost (gainParam->convertTo0to1 (0.0f));
    gainParam->endChangeGesture();
}

void LeccProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    std::vector<float> copy;
    copy.reserve ((size_t) maxHops);
    for (auto& e : energy) copy.push_back (e.load());
    while (! copy.empty() && copy.back() < 0.0f) copy.pop_back();
    auto state = params.copyState();
    state.setProperty ("lectura", juce::var (copy.data(), copy.size() * sizeof (float)), nullptr);
    state.setProperty ("bpm", bpm.load(), nullptr);
    juce::MemoryOutputStream out (dest, false);
    state.writeToStream (out);
}

void LeccProcessor::setStateInformation (const void* data, int size)
{
    auto state = juce::ValueTree::readFromData (data, (size_t) size);
    if (! state.isValid()) return;
    mode.store (idle);
    for (auto& e : energy) e.store (-1.0f);
    if (auto* block = state.getProperty ("lectura").getBinaryData())
    {
        const auto* f = static_cast<const float*> (block->getData());
        const auto count = juce::jmin (block->getSize() / sizeof (float), (size_t) maxHops);
        for (size_t i = 0; i < count; ++i) energy[i].store (f[i]);
    }
    bpm.store ((double) state.getProperty ("bpm", 120.0));
    state.removeProperty ("lectura", nullptr);
    params.replaceState (state);
}

juce::AudioProcessorEditor* LeccProcessor::createEditor() { return new LeccEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new LeccProcessor(); }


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
      threshAttach (p.params, "floor", thresh),
      volumeAttach (p.params, "volume", volume),
      gainAttach (p.params, "gain", gainSlider),
      bypassAttach (p.params, "bypass", bypassButton),
      autoAttach (p.params, "auto", autoButton)
{
    setLookAndFeel (&look);
    for (auto* k : { &thresh, &volume })
    {
        k->setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        k->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        addAndMakeVisible (k);
    }
    gainSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    gainSlider.setTextBoxStyle (juce::Slider::TextBoxRight, true, 55, 20);
    gainSlider.setColour (juce::Slider::trackColourId, red);
    gainSlider.setColour (juce::Slider::thumbColourId, juce::Colours::white);
    addAndMakeVisible (gainSlider);

    bypassButton.setClickingTogglesState (true);
    autoButton.setClickingTogglesState (true);
    bypassButton.setColour (juce::TextButton::buttonColourId, juce::Colour (0xffc0101f));
    bypassButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff12a84b));
    autoButton.setColour (juce::TextButton::buttonColourId, raised);
    autoButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff12a84b));
    for (auto* b : { &readButton, &saveButton, &autoButton, &bypassButton })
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

    setSize (760, 420);
    timerCallback();
    startTimerHz (30);
}

void LeccEditor::resized()
{
    gainSlider.setBounds (500, 30, 220, 24);
    thresh.setBounds (50, 258, 74, 74);
    volume.setBounds (636, 258, 74, 74);
    readButton.setBounds (150, 350, 130, 36);
    saveButton.setBounds (285, 350, 210, 36);
    autoButton.setBounds (500, 350, 80, 36);
    bypassButton.setBounds (585, 350, 95, 36);
}

void LeccEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff2b2630));
    const auto body = getLocalBounds().toFloat().reduced (12.0f);
    g.setGradientFill (juce::ColourGradient (raised, body.getX(), body.getY(), panel.darker (0.4f), body.getRight(), body.getBottom(), false));
    g.fillRoundedRectangle (body, 30.0f);
    g.setColour (red.withAlpha (0.6f));
    g.drawRoundedRectangle (body, 30.0f, 2.0f);

    g.setColour (glow);
    g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    g.drawText ("LECC", 34, 26, 90, 28, juce::Justification::centredLeft);
    g.setColour (juce::Colours::white);
    g.setFont (juce::FontOptions (12.0f));
    g.drawText ("GANANCIA", 410, 32, 85, 20, juce::Justification::centredRight);
    g.drawText ("UMBRAL " + juce::String (thresh.getValue(), 1), 35, 332, 104, 18, juce::Justification::centred);
    g.drawText ("VOLUMEN " + juce::String (volume.getValue(), 1), 621, 332, 104, 18, juce::Justification::centred);

    // Ondas leidas y bloques de automatizacion encima
    const juce::Rectangle<float> view (34.0f, 66.0f, 692.0f, 180.0f);
    g.setColour (juce::Colours::black.withAlpha (0.55f));
    g.fillRoundedRectangle (view, 10.0f);
    int count = 0;
    for (int i = 0; i < LeccProcessor::maxHops; ++i) if (proc.getEnergy (i) >= 0.0f) count = i + 1;
    const float mid = view.getCentreY();
    if (count > 1)
    {
        const auto& curve = proc.getCurve();
        juce::Path line;
        bool started = false;
        for (int x = 0; x < (int) view.getWidth(); ++x)
        {
            const int from = (int) ((double) x * count / view.getWidth());
            const int to = juce::jmin (count, juce::jmax (from + 1, (int) ((double) (x + 1) * count / view.getWidth())));
            float e = 0.0f;
            for (int i = from; i < to; ++i) e = juce::jmax (e, proc.getEnergy (i));
            const float h = juce::jmin (1.0f, std::sqrt (e) * 2.5f) * 85.0f;
            g.setColour (juce::Colours::white.withAlpha (0.6f));
            g.fillRect (view.getX() + (float) x, mid - h, 1.0f, juce::jmax (1.0f, 2.0f * h));
            if (from < (int) curve.size())
            {
                const float px = view.getX() + (float) x, py = mid - curve[(size_t) from] * 85.0f / 24.0f;
                if (started) line.lineTo (px, py); else line.startNewSubPath (px, py);
                started = true;
            }
        }
        g.setColour (glow);
        g.strokePath (line, juce::PathStrokeType (2.0f));
    }
    else
    {
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText ("Pulsa LEER VOZ y reproduce para ver las ondas", view, juce::Justification::centred);
    }

    auto meter = [&g] (float y, float db, const juce::String& name)
    {
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (12.0f, juce::Font::bold));
        g.drawText (name, 150, (int) y - 4, 70, 18, juce::Justification::centredLeft);
        g.setColour (juce::Colours::black.withAlpha (0.6f));
        g.fillRoundedRectangle (225.0f, y, 320.0f, 10.0f, 5.0f);
        g.setColour (glow);
        g.fillRoundedRectangle (225.0f, y, 320.0f * juce::jlimit (0.0f, 1.0f, (db + 48.0f) / 48.0f), 10.0f, 5.0f);
        g.setColour (juce::Colours::white);
        g.fillRect (225.0f + 320.0f * (38.0f / 48.0f), y - 3.0f, 2.0f, 16.0f);   // marca -10
        g.drawText (db <= -99.0f ? juce::String ("--") : juce::String (db, 1) + " dB", 552, (int) y - 4, 70, 18, juce::Justification::centredLeft);
    };
    meter (268.0f, proc.inDb.load(), "ENTRADA");
    meter (298.0f, proc.outDb.load(), "SALIDA");
    g.setColour (juce::Colours::white.withAlpha (0.7f));
    g.setFont (juce::FontOptions (12.0f));
    g.drawText ("OBJETIVO -10 RMS", 225, 320, 320, 18, juce::Justification::centred);
}

void LeccEditor::timerCallback()
{
    const bool reading = proc.mode.load() == LeccProcessor::reading;
    const float floorDb = proc.params.getRawParameterValue ("floor")->load();
    if (! reading && (dirty || wasReading || ! juce::approximatelyEqual (floorDb, lastFloor)))
    {
        proc.buildCurve();
        lastFloor = floorDb;
        dirty = false;
    }
    wasReading = reading;
    readButton.setButtonText (reading ? "TERMINAR" : "LEER VOZ");
    readButton.setColour (juce::TextButton::buttonColourId, reading ? red : red.darker (0.35f));
    saveButton.setButtonText (savedTicks > 0 ? "GUARDADO" : "GUARDAR AUTOMATIZACION");
    saveButton.setColour (juce::TextButton::buttonColourId, savedTicks > 0 ? juce::Colour (0xff12a84b) : red);
    if (savedTicks > 0) --savedTicks;
    repaint();
}
