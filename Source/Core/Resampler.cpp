#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>

namespace thruma
{

namespace
{
    double besselI0 (double x)
    {
        double sum = 1.0, term = 1.0;
        const double q = x * x * 0.25;
        for (int k = 1; k < 50; ++k)
        {
            term *= q / ((double) k * k);
            sum += term;
            if (term < 1e-12 * sum) break;
        }
        return sum;
    }
}

static std::vector<float> resampleDirect (const std::vector<float>& in, double inRate, double outRate)
{
    if (in.empty() || inRate <= 0 || outRate <= 0 || std::abs (inRate - outRate) < 1e-6)
        return in;

    const double ratio = outRate / inRate;              // output samples per input sample
    const double cutoff = std::min (1.0, ratio) * 0.97;  // normalised to input Nyquist, slight guard band
    const int halfTaps = 48;                             // per side, in units of input samples at cutoff 1
    const double beta = 9.0;                             // Kaiser beta (~90-100 dB attenuation)
    const double i0beta = besselI0 (beta);

    // Precompute a finely oversampled kernel for speed.
    const int oversample = 512;
    const double support = halfTaps / cutoff;            // kernel half-width in input samples
    const int tableSize = (int) std::ceil (support * oversample) + 2;
    std::vector<double> table ((size_t) tableSize);
    for (int i = 0; i < tableSize; ++i)
    {
        const double t = (double) i / oversample;        // distance in input samples
        if (t > support) { table[(size_t) i] = 0.0; continue; }
        const double xs = t * cutoff;
        const double sinc = xs < 1e-9 ? 1.0 : std::sin (3.14159265358979323846 * xs) / (3.14159265358979323846 * xs);
        const double r = t / support;
        const double w = besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / i0beta;
        table[(size_t) i] = cutoff * sinc * w;
    }

    auto kernel = [&] (double t)
    {
        t = std::abs (t) * oversample;
        const int i = (int) t;
        if (i + 1 >= tableSize) return 0.0;
        const double f = t - i;
        return table[(size_t) i] + (table[(size_t) i + 1] - table[(size_t) i]) * f;
    };

    const auto outLen = (size_t) std::max (1.0, std::floor ((double) in.size() * ratio));
    std::vector<float> out (outLen);
    const int inN = (int) in.size();
    const int reach = (int) std::ceil (support);

    for (size_t o = 0; o < outLen; ++o)
    {
        const double centre = (double) o / ratio;
        const int c = (int) std::floor (centre);
        double acc = 0.0;
        const int lo = std::max (0, c - reach), hi = std::min (inN - 1, c + reach + 1);
        for (int k = lo; k <= hi; ++k)
            acc += in[(size_t) k] * kernel (centre - k);
        out[o] = (float) acc;
    }
    return out;
}


namespace
{
    // Polyphase filter for a rational rate ratio L / M (e.g. 44.1 -> 48 kHz = 160 / 147): the same Kaiser-windowed
    // sinc as resampleDirect, but every output phase's taps are computed once and reused for every sample.
    struct Polyphase
    {
        int L = 1, M = 1, reach = 0, taps = 0;
        std::vector<float> coef;   // [phase][tap]
    };

    std::shared_ptr<const Polyphase> makePolyphase (long long inR, long long outR)
    {
        const long long g = std::gcd (inR, outR);
        auto p = std::make_shared<Polyphase>();
        p->L = (int) (outR / g);
        p->M = (int) (inR / g);
        const double ratio = (double) outR / (double) inR;
        const double cutoff = std::min (1.0, ratio) * 0.97;
        const int halfTaps = 48;
        const double beta = 9.0, i0beta = besselI0 (beta);
        const double support = halfTaps / cutoff;
        p->reach = (int) std::ceil (support);
        p->taps = 2 * p->reach + 2;
        p->coef.assign ((size_t) p->L * (size_t) p->taps, 0.0f);
        for (int ph = 0; ph < p->L; ++ph)
        {
            const double frac = (double) ph / p->L;
            for (int j = 0; j < p->taps; ++j)
            {
                const double t = std::abs (frac - (double) (j - p->reach));   // distance from the output position
                if (t > support) continue;
                const double xs = t * cutoff;
                const double sinc = xs < 1e-9 ? 1.0 : std::sin (3.14159265358979323846 * xs) / (3.14159265358979323846 * xs);
                const double r = t / support;
                const double w = besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - r * r))) / i0beta;
                p->coef[(size_t) ph * (size_t) p->taps + (size_t) j] = (float) (cutoff * sinc * w);
            }
        }
        return p;
    }

    std::shared_ptr<const Polyphase> getPolyphase (long long inR, long long outR)
    {
        static std::mutex m;
        static std::map<std::pair<long long, long long>, std::shared_ptr<const Polyphase>> cache;
        std::lock_guard<std::mutex> l (m);
        auto& e = cache[{ inR, outR }];
        if (e == nullptr) e = makePolyphase (inR, outR);
        return e;
    }
}

std::vector<float> resampleHighQuality (const std::vector<float>& in, double inRate, double outRate)
{
    if (in.empty() || inRate <= 0 || outRate <= 0 || std::abs (inRate - outRate) < 1e-6)
        return in;
    const long long inR = std::llround (inRate), outR = std::llround (outRate);
    const long long g = std::gcd (inR, outR);
    // whole-Hz rates with a manageable ratio (all the usual ones): polyphase; anything else: direct
    if (std::abs ((double) inR - inRate) > 1e-6 || std::abs ((double) outR - outRate) > 1e-6 || g <= 0 || outR / g > 4096)
        return resampleDirect (in, inRate, outRate);

    const auto p = getPolyphase (inR, outR);
    const auto outLen = (size_t) std::max (1.0, std::floor ((double) in.size() * outRate / inRate));
    std::vector<float> out (outLen);
    const long long inN = (long long) in.size();
    const float* src = in.data();
    for (size_t o = 0; o < outLen; ++o)
    {
        const long long num = (long long) o * p->M;
        const long long c = num / p->L;
        const int ph = (int) (num % p->L);
        const float* w = p->coef.data() + (size_t) ph * (size_t) p->taps;
        const long long k0 = c - p->reach;
        float acc = 0.0f;
        if (k0 >= 0 && k0 + p->taps <= inN)
        {
            const float* x = src + k0;
            for (int j = 0; j < p->taps; ++j) acc += x[j] * w[j];
        }
        else
            for (int j = 0; j < p->taps; ++j)
                if (const long long k = k0 + j; k >= 0 && k < inN) acc += src[k] * w[j];
        out[o] = acc;
    }
    return out;
}

} // namespace thruma