#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using Coefs = juce::dsp::IIR::ArrayCoefficients<float>;
using Filt = juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, juce::dsp::IIR::Coefficients<float>>;

// Limitador con lookahead: mínimo deslizante + release + media móvil
struct Limiter {
    std::vector<float> dl[2], qv, avg; std::vector<juce::int64> qi;
    int n = 1, head = 0, tail = 0; juce::int64 t = 0; float rel = 0, r = 1; double sum = 0;
    void prepare (int size, double sr) {
        n = size; for (auto& d : dl) d.assign (n, 0.f);
        qv.assign (n + 1, 1.f); qi.assign (n + 1, 0); avg.assign (n, 1.f);
        sum = n; r = 1; head = tail = 0; t = 0; rel = (float) std::exp (-1.0 / (0.08 * sr));
    }
    float process (float& a, float& b, float peak, float ceil) {
        const int m = n + 1;
        float g = peak > ceil ? ceil / peak : 1.f;
        while (head != tail && qv[(tail + m - 1) % m] >= g) tail = (tail + m - 1) % m;
        qv[tail] = g; qi[tail] = t; tail = (tail + 1) % m;
        if (qi[head] <= t - n) head = (head + 1) % m;
        const float h = qv[head];
        r = h < r ? h : h + (r - h) * rel;
        const int p = (int) (t % n), o = (int) ((t + 1) % n);
        sum += r - avg[p]; avg[p] = r;
        dl[0][p] = a; dl[1][p] = b;
        const float gain = (float) (sum / n);
        a = dl[0][o] * gain; b = dl[1][o] * gain; ++t;
        return gain;
    }
};

// Medición estilo BS.1770 (ponderación K, puertas absoluta y relativa)
struct Meter {
    juce::dsp::IIR::Filter<float> shelf[2], hp[2];
    double acc = 0, rmsAcc = 0, hops[30] = {}; int count = 0, hop = 4800, idx = 0, filled = 0;
    std::array<int, 800> hist {};
    std::atomic<float> integrated { -70 }, shortTerm { -70 }, peak { -100 }, rms { -100 };
    static double lufs (double e) { return -0.691 + 10.0 * std::log10 (e + 1e-12); }
    void prepare (double sr) {
        for (int c = 0; c < 2; ++c) {
            *shelf[c].coefficients = Coefs::makeHighShelf (sr, 1681.f, 0.707f, 1.585f);
            *hp[c].coefficients = Coefs::makeHighPass (sr, 38.f, 0.5f);
            shelf[c].reset(); hp[c].reset();
        }
        hop = (int) (sr * 0.1); reset();
    }
    void reset() { acc = rmsAcc = 0; count = idx = filled = 0; hist.fill (0); std::fill (hops, hops + 30, 0.0);
        integrated = -70; shortTerm = -70; peak = -100; rms = -100; }
    void push (float l, float r) {
        const float x[2] { l, r };
        for (int c = 0; c < 2; ++c) {
            const float k = hp[c].processSample (shelf[c].processSample (x[c]));
            acc += k * k; rmsAcc += 0.5 * x[c] * x[c];
            peak = juce::jmax (peak.load(), juce::Decibels::gainToDecibels (std::abs (x[c])));
        }
        if (++count < hop) return;
        hops[idx] = acc / count; idx = (idx + 1) % 30; filled = juce::jmin (30, filled + 1);
        rms = (float) (10.0 * std::log10 (rmsAcc / count + 1e-12));
        acc = rmsAcc = 0; count = 0;
        auto mean = [this] (int k) { double s = 0; for (int i = 1; i <= k; ++i) s += hops[(idx + 30 - i) % 30]; return s / k; };
        shortTerm = (float) lufs (mean (juce::jmax (1, filled)));
        if (filled < 4) return;
        const double block = lufs (mean (4));
        if (block > -70) ++hist[(size_t) juce::jlimit (0, 799, (int) ((block + 70) * 10))];
        auto gated = [this] (int from) { double s = 0; int num = 0;
            for (int i = from; i < 800; ++i) if (hist[(size_t) i] > 0) {
                s += hist[(size_t) i] * std::pow (10.0, (-70 + i * 0.1 + 0.05 + 0.691) / 10); num += hist[(size_t) i]; }
            return num > 0 ? s / num : 0.0; };
        const double rel = lufs (gated (0)) - 10;
        integrated = (float) juce::jmax (-70.0, lufs (gated (juce::jlimit (0, 799, (int) ((rel + 70) * 10)))));
    }
};
