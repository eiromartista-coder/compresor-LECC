#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <atomic>
#include <vector>
#include "Comp.h"

class LeccProcessor : public juce::AudioProcessor, private juce::Timer
{
public:
    enum Mode { idle = 0, reading, writing };
    static constexpr float targetDb = -15.0f;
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
    bool saveAutomation (const juce::File&);

    juce::AudioProcessorValueTreeState params;
    std::atomic<int> mode { idle };
    std::atomic<float> inDb { -100.0f }, outDb { -100.0f }, reduction { 0.0f };

private:
    void timerCallback() override;
    void buildCurve();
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
