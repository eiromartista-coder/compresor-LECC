#pragma once
#include <cmath>

// Compresor 4:1 con compensacion automatica hacia -15 dB RMS
struct Comp
{
    float aDet = 0, aAtt = 0, aRel = 0, aAvg = 0;
    float det = 0, red = 0, avg = 0, makeup = 0;

    void prepare (double rate)
    {
        auto c = [rate] (double s) { return (float) std::exp (-1.0 / (s * rate)); };
        aDet = c (0.01); aAtt = c (0.01); aRel = c (0.2); aAvg = c (0.6);
        det = red = avg = makeup = 0;
    }

    // power: energia de la muestra. Devuelve la ganancia lineal a aplicar.
    float process (float power, float threshold)
    {
        det = aDet * det + (1 - aDet) * power;
        const float level = 10.0f * std::log10 (det + 1.0e-10f);
        const float target = level > threshold ? (level - threshold) * 0.75f : 0.0f;
        const float a = target > red ? aAtt : aRel;
        red = a * red + (1 - a) * target;
        const float gain = std::pow (10.0f, -red / 20.0f);
        if (level > -30.0f)   // los silencios no cambian la compensacion
        {
            const float out = power * gain * gain;
            avg = avg <= 0 ? out : aAvg * avg + (1 - aAvg) * out;
            float want = -15.0f - 10.0f * std::log10 (avg + 1.0e-10f);
            want = want > 24.0f ? 24.0f : (want < -24.0f ? -24.0f : want);
            makeup = aDet * makeup + (1 - aDet) * want;
        }
        return gain * std::pow (10.0f, makeup / 20.0f);
    }
};
