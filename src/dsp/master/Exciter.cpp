#include "dsp/master/Exciter.h"

namespace sonora::dsp::master
{
namespace
{
// Amounts at which the reference was measured; laws in between are interpolated (gains in dB).
constexpr float grid[7]{1.f, 2.5f, 5.f, 7.5f, 10.f, 12.5f, 15.f};

float linear(const float* t, float amount)
{
    if (amount <= grid[0]) return t[0];
    for (int i = 1; i < 7; ++i)
        if (amount <= grid[i]) return t[i - 1] + (t[i] - t[i - 1]) * (amount - grid[i - 1]) / (grid[i] - grid[i - 1]);
    return t[6];
}

float geometric(const float* t, float amount)
{
    float db[7];
    for (int i = 0; i < 7; ++i) db[i] = gainToDb(t[i]);
    return dbToGain(linear(db, amount));
}

constexpr float retroCeiling[7]{.4232f, .3795f, .3163f, .3074f, .2821f, .2665f, .2519f};
constexpr float tubeGainDb[7]{.4f, 1.f, 1.9f, 3.4f, 8.2f, 14.6f, 24.5f};
constexpr float tubeCeiling[7]{1.6f, 1.3f, .566f, .245f, .165f, .128f, .1105f};
constexpr float tubeSkew[7]{-.1f, -.1f, .03f, .02f, .006f, .006f, .01f};      // negative rail relative to the positive one
constexpr float tapeGainDb[7]{.5f, 1.25f, 3.08f, 5.9f, 8.7f, 8.7f, 8.7f};
constexpr float tapeCeiling[7]{.75f, .48f, .30f, .20f, .149f, .149f, .149f};
constexpr float warmEven[7]{.154f, .175f, .233f, .331f, .491f, .750f, 1.167f};
constexpr float triodeInDb[7]{-18.9f, -19.f, -15.6f, -11.75f, -7.9f, -3.9f, 0.f};
constexpr float triodeOutDb[7]{11.6f, 11.9f, 9.35f, 6.7f, 4.6f, 2.2f, 0.f};
constexpr float dualInDb[7]{-38.6f, -34.1f, -27.f, -20.3f, -13.55f, -6.8f, 0.f};
constexpr float dualOutDb[7]{26.3f, 22.7f, 16.5f, 11.f, 6.4f, 3.f, 0.f};

// Piecewise-linear stage curves. The outer points are the measured master curves; the points around the rest
// bias were fitted so that the centre is exactly linear (clean below the measured thresholds, measured
// small-signal gain) and H2..H5 match the measured harmonic tables.
constexpr float triodeCurve[][2]{{.333f, 0.f}, {.438f, .031f}, {.478f, .0313f}, {.522f, .1246f}, {.55f, .14175f},
                                 {.62f, .33425f}, {.667f, .4412f}, {.708f, .5062f}, {.748f, .588f}, {.762f, .608f},
                                 {.778f, .617f}, {.792f, .621f}, {.903f, .645f}, {1.f, .66f}};
constexpr float dualCurve[][2]{{-.373f, -.32f}, {-.302f, -.319f}, {-.272f, -.3185f}, {-.257f, -.3033f},
                               {-.248f, -.2746f}, {-.233f, -.2363f}, {-.208f, -.1568f}, {-.205f, -.137f},
                               {-.187f, -.074f}, {-.182f, -.0475f}, {-.162f, -.0288f}, {-.152f, -.0065f}, {-.132f, 0.f}};
constexpr float triodeBias = .585f, dualBias = -.196f, triodeTopSlope = .155f;

template <int N>
float lookup(const float (&t)[N][2], float topSlope, float u)
{
    if (u <= t[0][0]) return t[0][1];
    if (u >= t[N - 1][0]) return t[N - 1][1] + topSlope * (u - t[N - 1][0]);
    int i = 1;
    while (u > t[i][0]) ++i;
    return t[i - 1][1] + (t[i][1] - t[i - 1][1]) * (u - t[i - 1][0]) / (t[i][0] - t[i - 1][0]);
}

double bessel0(double x)
{
    double sum = 1, term = 1;
    for (int k = 1; k < 40; ++k)
    {
        term *= x * x / (4. * k * k);
        sum += term;
    }
    return sum;
}

// Kaiser-windowed half-band low-pass, unity gain at DC. taps = 4k + 3.
void halfBand(float* h, int taps, double beta)
{
    const int centre = (taps - 1) / 2;
    double sum = 0;
    for (int i = 0; i < taps; ++i)
    {
        const int m = i - centre;
        const double ideal = m == 0 ? .5 : (m % 2 != 0 ? std::sin(M_PI * m / 2) / (M_PI * m) : 0.);
        const double t = (double) m / centre;
        h[i] = (float) (ideal * bessel0(beta * std::sqrt(std::max(0., 1 - t * t))) / bessel0(beta));
        sum += h[i];
    }
    for (int i = 0; i < taps; ++i) h[i] = (float) (h[i] / sum);
}
} // namespace

void Exciter::Chain::clear()
{
    up1 = up2 = down2 = down1 = Ring{};
    dry.reset();
    env = preY = 0.f;
    dcX = dcY = 0;
}

// First-order high shelf of `gain` (linear) centred on hz, where it reaches half of its dB. Pole and zero are
// mapped separately (matched z), which follows the analogue curve closer than a bilinear shelf near Nyquist.
void Exciter::Shelf::set(double hz, double rate, double gain)
{
    const double w = 2 * M_PI * hz / rate, root = std::sqrt(gain);
    const double pole = std::exp(-w * root), zero = std::exp(-w / root), k = (1 - pole) / (1 - zero);
    b0 = (float) k;
    b1 = (float) (-k * zero);
    a1 = (float) -pole;
}

void Exciter::prepare(double rate)
{
    rate_ = rate;
    halfBand(h1_, taps1, 8.);
    halfBand(h2_, taps2, 8.);
    const double k = std::tan(M_PI * 15.7 / rate);
    dcB_ = 1 / (1 + k);
    dcA_ = (1 - k) / (1 + k);
    for (auto& row : chain_) for (auto& c : row) c.dry.prepare(oversampleLatency);
    bands_ = 0;
    oversample_ = -1;
    postFreq_ = -1.f;
    reset();
}

void Exciter::reset()
{
    for (auto& s : split_) s.clear();
    for (auto& row : chain_) for (auto& c : row) c.clear();
    for (auto& row : post_) for (auto& s : row) s.z = 0.f;
}

void Exciter::update()
{
    const int bands = std::clamp(p.bands, 1, maxBands);
    if (bands != bands_ || ! std::equal(p.crossover, p.crossover + 3, crossover_))
    {
        for (auto& s : split_)
        {
            s.set(p.crossover, bands - 1, rate_);
            if (bands != bands_) s.clear();
        }
        bands_ = bands;
        std::copy(p.crossover, p.crossover + 3, crossover_);
    }
    if (const int os = p.oversample ? 1 : 0; os != oversample_)
    {
        oversample_ = os;
        for (auto& row : chain_) for (auto& c : row) c.clear();
        // Level followers and the tape corner run at the shaper's rate.
        const double fs = rate_ * (os ? 4 : 1);
        envAttack_ = 1.f - onePole(.001, fs);
        envRelease_ = 1.f - onePole(.15, fs);
        tapeA_ = 1.f - (float) std::exp(-2 * M_PI * 3000. / fs);
    }
    anyActive_ = false;
    for (int k = 0; k < bands_; ++k)
    {
        setCurve(curve_[k], p.mode[k], p.amount[k], p.mix[k]);
        anyActive_ = anyActive_ || curve_[k].active;
    }
    if (! same(p.postFreq, postFreq_) || ! same(p.postGain, postGain_))
    {
        postFreq_ = p.postFreq;
        postGain_ = p.postGain;
        // Two shelves of G dB at f0 / k and f0 * k: G at f0, 2G far above. k follows the measured spread
        // (3.43 at -6 dB, 4.48 at -12 dB, default Q).
        const double g = std::clamp(p.postGain, -12.f, 0.f), f0 = std::clamp(p.postFreq, 1000.f, 20000.f);
        const double spread = std::max(1.5, 3.43 + 1.05 * (-g - 6) / 6), gain = std::pow(10., g / 20);
        for (auto& row : post_)
        {
            row[0].set(f0 / spread, rate_, gain);
            row[1].set(f0 * spread, rate_, gain);
        }
    }
}

void Exciter::setCurve(Curve& c, Mode mode, float amount, float mix) const
{
    const float amt = std::clamp(amount, 0.f, 15.f);
    c = Curve{};
    c.mode = mode;
    c.active = amt > 0.f;
    c.mix = std::clamp(mix, 0.f, 100.f) * .01f;
    switch (mode)
    {
        case Mode::Analog:      // go * P(gi * x): .667 dB of drive per unit, output gain falling by .63 dB per unit
            c.gi = dbToGain(.6667f * (amt - 15.f));
            c.go = dbToGain(amt >= 2.5f ? .6297f * (15.f - amt) : 7.871f + 1.1973f * (2.5f - amt));
            break;
        case Mode::Retro:       // a * x / (|x| + b): 1 dB of drive per unit
            c.a = geometric(retroCeiling, amt);
            c.b = .3164f * dbToGain(-amt);
            break;
        case Mode::Tube:        // ceiling * sat(gain * x / ceiling), short knee, slightly different rails
            c.gi = dbToGain(linear(tubeGainDb, amt));
            c.a = geometric(tubeCeiling, amt);
            c.b = c.a * (1.f + linear(tubeSkew, amt));
            break;
        case Mode::Tape:
            c.gi = dbToGain(linear(tapeGainDb, amt));
            c.a = geometric(tapeCeiling, amt);
            break;
        case Mode::Warm:        // go * (x + c * level^-.25 * |x|^1.85): even harmonics only
            c.go = dbToGain(amt <= 5.f ? .02f : .02f - .098f * (amt - 5.f));
            c.c = geometric(warmEven, amt);
            break;
        case Mode::Triode:      // go * F(u0 + gi * x); the bias slides towards cut-off with the drive level
            c.gi = dbToGain(linear(triodeInDb, amt));
            c.go = dbToGain(linear(triodeOutDb, amt));
            c.u0 = triodeBias;
            c.slide = -.5855f;
            c.knee = .1147f;
            c.offset = lookup(triodeCurve, triodeTopSlope, triodeBias);
            break;
        case Mode::DualTriode:  // opposite polarity, hard rails
            c.gi = dbToGain(linear(dualInDb, amt));
            c.go = dbToGain(linear(dualOutDb, amt));
            c.u0 = dualBias;
            c.slide = .215f;
            c.knee = .0137f;
            c.offset = lookup(dualCurve, 0.f, dualBias);
            break;
    }
}

// Peak level for the bias slide and the Warm normalisation. The reference's time constants were not
// measured; 1 ms / 150 ms are ours.
float Exciter::follow(Chain& s, float x) const
{
    const float a = std::abs(x) + 1.e-20f;
    s.env += (a > s.env ? envAttack_ : envRelease_) * (a - s.env);
    return s.env;
}

float Exciter::shape(const Curve& c, Chain& s, float x) const
{
    switch (c.mode)
    {
        case Mode::Analog:
        {
            const float u = std::clamp(c.gi * x, -1.f, 1.f);
            return c.go * u * (1.0556f + u * (.8472f + u * (-.7587f + u * (-1.7838f + u * (-.9362f + u * (.6276f
                               + u * (.6413f + u * .0964f)))))));
        }
        case Mode::Retro:
            return c.a * x / (std::abs(x) + c.b);
        case Mode::Tube:
        {
            const float ceiling = x < 0.f ? c.b : c.a, v = c.gi * x / ceiling, v2 = v * v;
            return ceiling * v / std::sqrt(std::sqrt(1.f + v2 * v2));
        }
        case Mode::Tape:
        {
            // TODO(MAS-10e): approximate. The reference is not memoryless here (level-dependent curve scale,
            // rotated harmonic phases) and was not modelled. Ours: the part below a first-order corner saturates,
            // the complementary highs pass beside it at the small-signal gain, so distortion falls with frequency
            // as measured and the small-signal response is flat.
            s.preY += tapeA_ * (x - s.preY);
            return c.a * std::tanh(c.gi * s.preY / c.a) + c.gi * (x - s.preY);
        }
        case Mode::Warm:
        {
            const float level = std::max(follow(s, x), 1.e-4f);
            return c.go * (x + c.c / std::sqrt(std::sqrt(level)) * std::pow(std::abs(x), 1.85f));
        }
        case Mode::Triode:
        case Mode::DualTriode:
        {
            const float u = c.u0 + c.slide * std::max(0.f, c.gi * follow(s, x) - c.knee) + c.gi * x;
            const float f = c.mode == Mode::Triode ? lookup(triodeCurve, triodeTopSlope, u) : lookup(dualCurve, 0.f, u);
            return c.go * (f - c.offset);
        }
    }
    return x;
}

// 4x through two half-band stages each way. The decimators take the phases that make the round trip an
// integer delay: (taps1 - 1) / 2 + ((taps2 - 1) / 2 - 1) / 2 samples.
float Exciter::oversampled(const Curve& c, Chain& s, float x) const
{
    for (int i = 0; i < 2; ++i)
    {
        s.up1.push(i == 0 ? x : 0.f);
        s.up2.push(2.f * s.up1.fir(h1_, taps1));
        s.down2.push(shape(c, s, 2.f * s.up2.fir(h2_, taps2)));
        const float half = s.down2.fir(h2_, taps2);
        s.up2.push(0.f);
        s.down2.push(shape(c, s, 2.f * s.up2.fir(h2_, taps2)));
        s.down1.push(half);
    }
    return s.down1.fir(h1_, taps1);
}

void Exciter::process(float* l, float* r, int n)
{
    update();
    float* io[2]{l, r};
    const bool os = oversample_ == 1, post = p.postGain < -.005f;
    for (int ch = 0; ch < 2; ++ch)
    {
        float* x = io[ch];
        if (! anyActive_)
        {
            if (os)
                for (int i = 0; i < n; ++i) x[i] = chain_[ch][0].dry.tick(x[i]);
        }
        else
        {
            for (int i = 0; i < n; ++i)
            {
                float band[maxBands]{x[i]};
                if (bands_ > 1) split_[ch].process(x[i], band);
                float y = 0.f;
                for (int k = 0; k < bands_; ++k)
                {
                    Chain& s = chain_[ch][k];
                    const Curve& c = curve_[k];
                    float dry = band[k], wet = 0.f;
                    if (os)
                    {
                        if (c.active) wet = oversampled(c, s, dry);
                        dry = s.dry.tick(dry);
                    }
                    else if (c.active)
                        wet = shape(c, s, dry);
                    if (c.active)
                    {
                        const double hp = dcB_ * (wet - s.dcX) + dcA_ * s.dcY;
                        s.dcX = wet;
                        s.dcY = hp;
                        y += dry + c.mix * ((float) hp - dry);
                    }
                    else
                        y += dry;
                }
                x[i] = y;
            }
        }
        if (post)
            for (int i = 0; i < n; ++i) x[i] = post_[ch][1].tick(post_[ch][0].tick(x[i]));
    }
}
} // namespace sonora::dsp::master
