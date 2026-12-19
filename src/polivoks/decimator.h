// decimator.h - 2x decimation by a polyphase IIR half-band filter (two parallel chains of
// first-order allpass sections), used to bring the 2x oversampled models back to the
// host rate.
//
// The coefficients come from the classic elliptic half-band design (Valenzuela &
// Constantinides), computed once in design() from the number of coefficients and the
// transition bandwidth. Ten coefficients with a 0.05 transition give > 100 dB stop-band
// rejection above 24.3 kHz (relative to 88.2 kHz) and a flat pass band to 20 kHz.
// Cost: one multiply per coefficient per output sample. The phase is not linear,
// which does not matter for a synthesizer voice.
#pragma once

#include <cmath>

namespace pwx {

template <int NC>
class HalfbandDecimator
{
public:
    // transition: (stop-band edge - pass-band edge) relative to the input rate, both mirrored around fs/4.
    void design(double transition = 0.05)
    {
        const double pi = 3.14159265358979323846;
        double k = std::tan((1.0 - transition * 2.0) * pi / 4.0);
        k *= k;
        const double kksqrt = std::pow(1.0 - k * k, 0.25);
        const double e = 0.5 * (1.0 - kksqrt) / (1.0 + kksqrt);
        const double e2 = e * e, e4 = e2 * e2;
        const double q = e * (1.0 + e4 * (2.0 + e4 * (15.0 + 150.0 * e4)));
        const int order = NC * 2 + 1;
        for (int index = 0; index < NC; ++index)
        {
            const int c = index + 1;
            double num = 0.0;
            {
                int j = 1;
                for (int i = 0; i < 64; ++i)
                {
                    const double t = std::pow(q, (double)(i * (i + 1))) * std::sin((i * 2 + 1) * c * pi / order) * j;
                    num += t;
                    j = -j;
                    if (std::fabs(t) < 1e-100) break;
                }
            }
            double den = 0.0;
            {
                int j = -1;
                for (int i = 1; i < 64; ++i)
                {
                    const double t = std::pow(q, (double)(i * i)) * std::cos(i * 2 * c * pi / order) * j;
                    den += t;
                    j = -j;
                    if (std::fabs(t) < 1e-100) break;
                }
            }
            num *= std::pow(q, 0.25);
            den += 0.5;
            const double ww = num / den;
            const double wwsq = ww * ww;
            const double x = std::sqrt((1.0 - wwsq * k) * (1.0 - wwsq / k)) / (1.0 + wwsq);
            coef_[index] = (float)((1.0 - x) / (1.0 + x));
        }
        reset();
    }

    void reset()
    {
        for (int i = 0; i < NC + 2; ++i) x_[i] = y_[i] = 0.0f;
    }

    // Two input samples (oldest first) -> one output sample.
    float process(float in0, float in1)
    {
        float a = in1, b = in0;          // path A: even coefficients, path B: odd coefficients
        float xa = a, xb = b;
        for (int i = 0; i < NC; i += 2)
        {
            const float ya = (xa - y_[i]) * coef_[i] + x_[i];
            x_[i] = xa; y_[i] = ya; xa = ya;
            if (i + 1 < NC)
            {
                const float yb = (xb - y_[i + 1]) * coef_[i + 1] + x_[i + 1];
                x_[i + 1] = xb; y_[i + 1] = yb; xb = yb;
            }
        }
        return 0.5f * (xa + xb);
    }

    float coef(int i) const { return coef_[i]; }

private:
    float coef_[NC] = {};
    float x_[NC + 2] = {};
    float y_[NC + 2] = {};
};

} // namespace pwx
