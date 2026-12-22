#include "dsp/master/Equalizer.h"

namespace sonora::dsp::master
{
namespace
{
using Coefs = Equalizer::Coefs;
using Shape = Equalizer::Shape;

// (n2 s^2 + n1 s + n0) / (d2 s^2 + d1 s + d0), s normalised to the band frequency.
struct Analog
{
    double n0, n1, n2, d0, d1, d2;
    Analog inverse() const { return {d0, d1, d2, n0, n1, n2}; }      // boost <-> cut
    Analog mirror() const { return {n2, n1, n0, d2, d1, d0}; }       // s -> 1/s: low <-> high
};

double sq(double x) { return x * x; }

double mag2(const Analog& a, double u)
{
    const double u2 = u * u;
    return (sq(a.n0 - a.n2 * u2) + sq(a.n1 * u)) / (sq(a.d0 - a.d2 * u2) + sq(a.d1 * u));
}

// Corner frequency and Q of one polynomial x2 s^2 + x1 s + x0.
double corner(double x0, double x1, double x2, double& q)
{
    if (! isZero(x2) && ! isZero(x0)) { q = x1 > 0 ? std::sqrt(x0 * x2) / x1 : 50.; return std::sqrt(x0 / x2); }
    if (! isZero(x1) && ! isZero(x0)) { q = .5; return x0 / x1; }
    q = 0;
    return 1;
}

// Bilinear transform of a section whose frequency unit is k = tan(w0 / 2).
Coefs bilinear(const Analog& a, double k)
{
    Coefs c;
    if (isZero(a.d2) && isZero(a.n2))     // first order: no cancelling pair at z = -1
    {
        const double first = 1 / (a.d1 + a.d0 * k);
        c.b0 = (a.n1 + a.n0 * k) * first;
        c.b1 = (a.n0 * k - a.n1) * first;
        c.a1 = (a.d0 * k - a.d1) * first;
        return c;
    }
    const double k2 = k * k, norm = 1 / (a.d2 + a.d1 * k + a.d0 * k2);
    c.b0 = (a.n2 + a.n1 * k + a.n0 * k2) * norm;
    c.b1 = 2 * (a.n0 * k2 - a.n2) * norm;
    c.b2 = (a.n2 - a.n1 * k + a.n0 * k2) * norm;
    c.a1 = 2 * (a.d0 * k2 - a.d2) * norm;
    c.a2 = (a.d2 - a.d1 * k + a.d0 * k2) * norm;
    return c;
}

bool solve(double m[4][5], int n, double* out)      // Gaussian elimination, partial pivoting
{
    for (int i = 0; i < n; ++i)
    {
        int pivot = i;
        for (int j = i + 1; j < n; ++j) if (std::abs(m[j][i]) > std::abs(m[pivot][i])) pivot = j;
        if (! (std::abs(m[pivot][i]) > 1.e-300)) return false;
        for (int c = 0; c <= n; ++c) std::swap(m[i][c], m[pivot][c]);
        for (int j = i + 1; j < n; ++j)
        {
            const double f = m[j][i] / m[i][i];
            for (int c = i; c <= n; ++c) m[j][c] -= f * m[i][c];
        }
    }
    for (int i = n - 1; i >= 0; --i)
    {
        double v = m[i][n];
        for (int c = i + 1; c < n; ++c) v -= m[i][c] * out[c];
        out[i] = v / m[i][i];
    }
    return true;
}

// Digital biquad whose magnitude follows the analog section up to Nyquist (w0 = 2 pi f0 / rate).
// Every biquad is the bilinear image of some analog section. Starting from the prewarped prototype, a
// damped Gauss-Newton fit of that section's coefficients minimises the dB error around the corners and on
// a grid that reaches Nyquist. DC gain and zeros at DC stay exact; poles stay in the left half plane.
Coefs matched(const Analog& a, double w0)
{
    constexpr int maxPoints = 40;
    double tau[maxPoints], target[maxPoints], weight[maxPoints], al[maxPoints], be[maxPoints], res[maxPoints], trial[3][maxPoints];
    int points = 0;
    const double k = std::tan(.5 * w0), nyquist = M_PI / w0;
    auto add = [&] (double u)
    {
        if (! (u > 0 && u <= .99995 * nyquist)) return;
        const double level = std::log(std::max(mag2(a, u), 1.e-300));
        tau[points] = sq(std::tan(.5 * u * w0) / k);
        target[points] = level;
        weight[points++] = level < -9.2 ? 1 / (1 + (-level - 9.2) / 4.6) : 1.;      // ease off below -40 dB
    };
    for (int side = 0; side < 2; ++side)
    {
        double q;
        const double c = side ? corner(a.d0, a.d1, a.d2, q) : corner(a.n0, a.n1, a.n2, q);
        if (q > 0)
            for (double step : {-2., -1., -.5, 0., .5, 1., 2.}) add(q > 1 ? c * (1 + step / (2 * q)) : c * std::pow(2., step));
    }
    for (int i = 0; i < 14; ++i) add((.06 + .88 * i / 13) * nyquist);
    for (int e : {5, 6, 7, 8, 9, 10, 12, 14}) add(nyquist * (1 - std::ldexp(1., -e)));

    // x = d1, d2, n1, n2 of the image; d0 and n0 are kept.
    double x[4]{a.d1, a.d2, a.n1, a.n2};
    int index[4]{0, 1, 2, 3}, unknowns = 4;
    const double edge = std::sqrt(mag2(a, nyquist));
    if (isZero(a.d2) && isZero(a.n2))         // first order stays first order
    {
        index[1] = 2; unknowns = 2;
        if (isZero(a.n1)) x[2] = edge * a.d1;
    }
    else if (isZero(a.n0) && isZero(a.n1))    // high-pass keeps its double zero at DC
    {
        index[2] = 3; unknowns = 3;
    }
    else                                // low-pass: lift the zeros off Nyquist to the analog level there
    {
        if (isZero(a.n2)) x[3] = edge * a.d2;
        if (isZero(a.n1)) x[2] = std::sqrt(2 * a.n0 * x[3]);
    }
    auto cost = [&] (const double* v, double* alpha, double* beta, double* r)
    {
        double sum = 0;
        for (int i = 0; i < points; ++i)
        {
            alpha[i] = sq(a.d0 - v[1] * tau[i]) + v[0] * v[0] * tau[i];
            beta[i] = sq(a.n0 - v[3] * tau[i]) + v[2] * v[2] * tau[i];
            r[i] = (std::log(std::max(beta[i], 1.e-300) / alpha[i]) - target[i]) * weight[i];
            sum += r[i] * r[i];
        }
        return sum;
    };
    double best = cost(x, al, be, res), damping = .01;
    const double floor = 1.e-3 * std::sqrt(std::abs(a.d0) + std::abs(a.n0));
    for (int iteration = 0; iteration < 10; ++iteration)
    {
        double normal[4][4]{}, gradient[4]{}, scale[4];
        for (int j = 0; j < unknowns; ++j) scale[j] = std::max(std::abs(x[index[j]]), floor);
        for (int i = 0; i < points; ++i)
        {
            const double t = tau[i];
            const double full[4]{-2 * x[0] * t / al[i], 2 * (a.d0 - x[1] * t) * t / al[i], 2 * x[2] * t / be[i], -2 * (a.n0 - x[3] * t) * t / be[i]};
            double row[4];
            for (int j = 0; j < unknowns; ++j) row[j] = full[index[j]] * weight[i] * scale[j];
            for (int j = 0; j < unknowns; ++j)
            {
                gradient[j] += row[j] * res[i];
                for (int c = 0; c < unknowns; ++c) normal[j][c] += row[j] * row[c];
            }
        }
        bool improved = false;
        for (int attempt = 0; attempt < 4 && ! improved; ++attempt, damping *= 10)
        {
            double m[4][5], step[4], next[4]{x[0], x[1], x[2], x[3]};
            for (int j = 0; j < unknowns; ++j)
            {
                for (int c = 0; c < unknowns; ++c) m[j][c] = normal[j][c];
                m[j][j] += damping * (normal[j][j] + 1.e-12);
                m[j][unknowns] = -gradient[j];
            }
            if (! solve(m, unknowns, step)) continue;
            for (int j = 0; j < unknowns; ++j) next[index[j]] = std::abs(x[index[j]] + step[j] * scale[j]);
            const double value = cost(next, trial[0], trial[1], trial[2]);
            if (! (value < best)) continue;
            best = value;
            for (int j = 0; j < 4; ++j) x[j] = next[j];
            std::copy(trial[0], trial[0] + points, al);
            std::copy(trial[1], trial[1] + points, be);
            std::copy(trial[2], trial[2] + points, res);
            improved = true;
            damping *= .03;     // net x 0.3 after the loop's x 10
        }
        if (! improved) break;
    }
    return bilinear({a.n0, x[2], x[3], a.d0, x[0], x[1]}, k);
}

double interpolate(const double* xs, const double* ys, int n, double x, bool logarithmic)
{
    int i = 0;
    while (i + 2 < n && x > xs[i + 1]) ++i;
    const double t = logarithmic ? std::log(x / xs[i]) / std::log(xs[i + 1] / xs[i]) : (x - xs[i]) / (xs[i + 1] - xs[i]);
    return logarithmic ? ys[i] * std::pow(ys[i + 1] / ys[i], t) : ys[i] + t * (ys[i + 1] - ys[i]);
}

// Shelf with the gain g at the band frequency and a plateau of 2g. qs is the Q of both pole and zero pair.
Analog lowShelf(double gain, double qs)
{
    const double root = std::sqrt(gain);
    return {gain, root / qs, 1, 1 / gain, 1 / (root * qs), 1};
}

// Pultec-like shelf: a boost 4 / (s + p1) minus a wider cut c p2 / (s + p2) whose depth and corner follow Q.
Analog vintageLowShelf(double gain, double q)
{
    const double p1 = 4 / (gain - 1), p2 = 195 / q;
    const double c = .06 * q / (1 + .061 * q) * std::pow((1 - 1 / gain) / .4987, .8);
    return {p2 * (p1 + 4 - c * p1), p1 + p2 + 4 - c * p2, 1, p1 * p2, p1 + p2, 1};
}

// Measured passive tone-stack bass control, asymmetric. Rows are -15..+15 dB in 3 dB steps:
// s^2 + n1 s + n0 over s^2 + d1 s + d0. +15 dB is extrapolated; first-order fits carry a cancelling root.
Analog baxandallBass(double db)
{
    static const double table[11][4]{
        {.152, .0231, 1.053, .09273}, {.186, .005733, .673, .08617}, {.12, .000791, .392, .033232},
        {1.027, .027, 1.164, .164}, {6.053, .318, 6.109, .654}, {6.33, 1.98, 6.33, 1.98},
        {6.5, 3.2725, 6.522, 1.640}, {6.899, 5.7957, 6.957, 1.4626}, {8.04, 12.24, 8.195, 1.56},
        {12.35, 36.348, 13.183, 2.379}, {22.1, 121.9, 22.175, 3.85}};
    const double x = (std::clamp(db, -15., 15.) + 15) / 3;
    const int i = std::min((int) x, 9);
    double v[4];
    for (int k = 0; k < 4; ++k) v[k] = table[i][k] * std::pow(table[i + 1][k] / table[i][k], x - i);
    return {v[1], v[0], 1, v[3], v[2], 1};
}

// 12th-order elliptic low-pass, 0.025 dB ripple, 90 dB stopband from 1.14 f0: {zero, pole, pole Q}.
const double brickwall[6][3]{
    {6.258082791, .437983263, .566972965}, {2.247502681, .634608179, 1.060531283},
    {1.534518853, .814527352, 2.136431836}, {1.283698654, .927628439, 4.371984111},
    {1.180175194, .987750770, 9.658806398}, {1.141179688, 1.013006119, 33.751892975}};

std::complex<double> evaluate(const Coefs& c, std::complex<double> z1)
{
    return (c.b0 + z1 * (c.b1 + z1 * c.b2)) / (1. + z1 * (c.a1 + z1 * c.a2));
}
} // namespace

int Equalizer::design(const Band& band, float gainScale, double rate, Coefs* out)
{
    const double f = std::clamp((double) band.freq, 10., std::min(22000., .49 * rate)), w0 = 2 * M_PI * f / rate;
    const double q = std::clamp((double) band.q, .2, 12.);
    const double db = std::clamp((double) band.gain, -30., 15.) * std::clamp((double) gainScale, 0., 200.) * .01;
    const double gain = std::pow(10., std::abs(db) / 20);       // of the boost; cuts are its inverse
    const bool cut = db < 0, flat = std::abs(db) < 1.e-4;
    auto one = [&] (const Analog& a) { out[0] = matched(cut ? a.inverse() : a, w0); return 1; };

    switch (band.shape)
    {
        case Shape::Bell:
        {
            if (flat) return 0;
            const double a = std::sqrt(gain);
            return one({1, a / q, 1, 1, 1 / (a * q), 1});
        }
        case Shape::ProportionalQBell:
            return flat ? 0 : one({1, 1 / q, 1, 1, 1 / (q * gain), 1});
        case Shape::LowShelf:
        case Shape::HighShelf:
        case Shape::ResonantLowShelf:
        case Shape::ResonantHighShelf:
        {
            if (flat) return 0;
            const bool resonant = band.shape == Shape::ResonantLowShelf || band.shape == Shape::ResonantHighShelf;
            const double slope = .0815 + .0765 * q;
            const double qs = resonant ? .16 + .195 * q : 1 / std::sqrt((gain + 1 / gain) * (1 / slope - 1) + 2);
            const Analog a = lowShelf(gain, qs);
            return one(band.shape == Shape::LowShelf || band.shape == Shape::ResonantLowShelf ? a : a.mirror());
        }
        case Shape::ResonantLowPass:
        case Shape::ResonantHighPass:
        {
            const Analog a{1, 0, 0, 1, 1 / std::sqrt(q), 1};
            out[0] = out[1] = matched(band.shape == Shape::ResonantLowPass ? a : a.mirror(), w0);
            return 2;
        }
        case Shape::FlatLowPass:
        case Shape::FlatHighPass:
        {
            const bool low = band.shape == Shape::FlatLowPass;
            const int order = q <= 1 ? 1 : q < 3.9 ? 2 : q < 10 ? 4 : 8;
            if (order == 1)
            {
                out[0] = matched(low ? Analog{1, 0, 0, 1, 1, 0} : Analog{0, 1, 0, 1, 1, 0}, w0);
                return 1;
            }
            for (int k = 0; k < order / 2; ++k)
            {
                const Analog a{1, 0, 0, 1, 2 * std::cos(M_PI * (2 * k + 1) / (2 * order)), 1};
                out[k] = matched(low ? a : a.mirror(), w0);
            }
            return order / 2;
        }
        case Shape::BrickwallLowPass:
        case Shape::BrickwallHighPass:
        {
            const double k = std::tan(.5 * w0);
            for (int i = 0; i < 6; ++i)
            {
                const double* s = brickwall[i];
                const Analog a{1, 0, 1 / sq(s[0]), 1, 1 / (s[1] * s[2]), 1 / sq(s[1])};
                out[i] = bilinear(band.shape == Shape::BrickwallLowPass ? a : a.mirror(), k);
            }
            return 6;
        }
        case Shape::VintageLowShelf:
        case Shape::VintageHighShelf:
        {
            if (flat) return 0;
            const Analog a = vintageLowShelf(gain, q);
            return one(band.shape == Shape::VintageLowShelf ? a : a.mirror());
        }
        case Shape::BaxandallBass:
            if (flat) return 0;
            out[0] = matched(baxandallBass(db), w0);
            return 1;
        case Shape::BaxandallTreble:
        {
            if (flat) return 0;
            static const double gains[]{0, 3, 6, 9, 12, 15}, zeros[]{.75, .780, .811, .854, .892, .922};
            const double z = interpolate(gains, zeros, 6, std::min(std::abs(db), 15.), false);
            return one({gain * z, gain, 0, gain * z, 1, 0});
        }
        case Shape::BandShelf:
        {
            if (flat) return 0;
            // Butterworth shelf of half-gain corner 1 through s -> (s^2 + 1) / (B s); B is the measured width.
            static const double qs[]{.2, .5, 1, 2, 4, 12}, widths[]{4.748, 2.538, 1.384, .711, .3589, .1187};
            const double width = interpolate(qs, widths, 6, q, true), g4 = std::pow(gain, .25);
            Analog a[2]{{1, 0, 1, 1, 0, 1}, {1, 0, 1, 1, 0, 1}};
            for (int side = 0; side < 2; ++side)
            {
                const double radius = side == 0 ? g4 : 1 / g4;      // zeros, then poles, of the prototype
                const std::complex<double> root = radius * std::complex<double>(-M_SQRT1_2, M_SQRT1_2) * width;
                const std::complex<double> spread = std::sqrt(root * root - 4.);
                for (int k = 0; k < 2; ++k)
                {
                    const std::complex<double> s = .5 * (k == 0 ? root + spread : root - spread);
                    (side == 0 ? a[k].n1 : a[k].d1) = -2 * s.real();
                    (side == 0 ? a[k].n0 : a[k].d0) = std::norm(s);
                }
            }
            for (int k = 0; k < 2; ++k) out[k] = matched(cut ? a[k].inverse() : a[k], w0);
            return 2;
        }
    }
    return 0;
}

void Equalizer::prepare(double rate)
{
    rate_ = rate;
    dirty_ = true;
    reset();
}

void Equalizer::reset()
{
    for (auto& channel : state_) for (auto& band : channel) for (auto& section : band) section[0] = section[1] = 0;
}

void Equalizer::update()
{
    const bool all = dirty_ || p.mode != mode_ || ! same(p.gainScale, scale_);
    if (p.mode != mode_) reset();
    for (int b = 0; b < numBands; ++b)
    {
        if (! all && p.bands[b] == designed_[b]) continue;
        designed_[b] = p.bands[b];
        count_[b] = p.bands[b].enabled ? design(p.bands[b], p.gainScale, rate_, coefs_[b]) : 0;
        for (int c = 0; c < 2; ++c)
            for (int s = applies(b, c) ? count_[b] : 0; s < maxSections; ++s)
                state_[c][b][s][0] = state_[c][b][s][1] = 0;
    }
    mode_ = p.mode;
    scale_ = p.gainScale;
    dirty_ = false;
}

void Equalizer::process(float* l, float* r, int n)
{
    update();
    bool any = false;
    for (int count : count_) any = any || count > 0;
    if (! any) return;      // bit transparent

    const bool midSide = p.mode == Mode::MidSide;
    if (midSide)
        for (int i = 0; i < n; ++i)
        {
            const float mid = .5f * (l[i] + r[i]);
            r[i] = .5f * (l[i] - r[i]);
            l[i] = mid;
        }
    float* io[2]{l, r};
    for (int c = 0; c < 2; ++c)
        for (int b = 0; b < numBands; ++b)
        {
            if (! applies(b, c)) continue;
            for (int s = 0; s < count_[b]; ++s)
            {
                const Coefs k = coefs_[b][s];
                double z1 = state_[c][b][s][0], z2 = state_[c][b][s][1];
                for (int i = 0; i < n; ++i)
                {
                    const double x = io[c][i], y = k.b0 * x + z1;
                    z1 = k.b1 * x - k.a1 * y + z2;
                    z2 = k.b2 * x - k.a2 * y;
                    io[c][i] = (float) y;
                }
                state_[c][b][s][0] = z1;
                state_[c][b][s][1] = z2;
            }
        }
    if (midSide)
        for (int i = 0; i < n; ++i)
        {
            const float mid = l[i];
            l[i] = mid + r[i];
            r[i] = mid - r[i];
        }
}

double Equalizer::magnitudeDb(double hz) const
{
    const std::complex<double> z1 = std::polar(1., -2 * M_PI * hz / rate_);
    double power = 1;
    for (int b = 0; b < numBands; ++b)
    {
        if (! p.bands[b].enabled || ! applies(b, 0)) continue;
        Curve& c = curve_[b];
        if (! (c.band == p.bands[b]) || ! same(c.scale, p.gainScale) || ! same(c.rate, rate_))
        {
            c.band = p.bands[b]; c.scale = p.gainScale; c.rate = rate_;
            c.count = design(c.band, c.scale, c.rate, c.coefs);
        }
        for (int s = 0; s < c.count; ++s) power *= std::norm(evaluate(c.coefs[s], z1));
    }
    return 10 * std::log10(std::max(power, 1.e-30));
}
} // namespace sonora::dsp::master
