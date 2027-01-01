#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "FnvWriter.h"
#include <algorithm>
#include <cmath>

static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout l;
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "gain", 1 }, "Ganancia", juce::NormalisableRange<float> (-24.0f, 24.0f), 0.0f));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "sens", 1 }, "Sensibilidad", juce::NormalisableRange<float> (0.0f, 100.0f, 1.0f), 50.0f));
    l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { "thresh", 1 }, "Umbral", juce::NormalisableRange<float> (-40.0f, 0.0f), -18.0f));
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
    const float threshold = params.getRawParameterValue ("thresh")->load();
    const float volume = juce::Decibels::decibelsToGain (params.getRawParameterValue ("volume")->load());
    const float coeff = (float) std::exp (-1.0 / (0.1 * rate));   // medidores, 100 ms

    for (int i = 0; i < n; ++i)
    {
        float p = 0.0f;
        for (int c = 0; c < chans; ++c) { const float x = buffer.getSample (c, i); p += x * x; }
        p /= (float) chans;

        const float g = smoothGain.getNextValue();
        const float total = bypass ? 1.0f : g * comp.process (p * g * g, threshold) * volume;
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
    reduction.store (bypass ? 0.0f : comp.red);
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
    const float floorDb = juce::jmax (-60.0f, top - 16.0f - 0.2f * sens);   // silencio y respiraciones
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

    float next = 0.0f;                           // en silencios se anticipa el bloque siguiente
    for (int k = size - 1; k >= 0; --k)
        if (voiced[(size_t) k]) next = curve[(size_t) k]; else curve[(size_t) k] = next;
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
