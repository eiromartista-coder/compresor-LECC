#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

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
