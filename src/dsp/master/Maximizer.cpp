// MAS-10. Maximizer: our own streaming implementation of gain laws measured on the reference (docs/SONORA_MASTER.md).
// Everything the gain computers do is in dB over the ceiling. Three building blocks:
//   IrcComputer   peak hold + sin^2 smoother over a release floor that follows how dense the peaks are (IRC I, II, low latency)
//   WideComputer  instant peaks over a floor that only exists between overs on both sides (IRC III)
//   Spectral      STFT stage that takes a share of the reduction where the spectrum is strongest (IRC IV, IRC 5)
// No allocation after prepare(): every buffer is sized there for the largest setting.
#include "dsp/master/Maximizer.h"

#include <cstdint>

namespace sonora::dsp::master
{
namespace
{
constexpr double pi = 3.14159265358979323846;

template <typename T>
struct Ring
{
    std::vector<T> data;
    int mask = 0, pos = 0;
    void prepare(int maxDelay)
    {
        int n = 2;
        while (n < maxDelay + 2) n <<= 1;
        data.assign((size_t) n, T{});
        mask = n - 1;
        pos = 0;
    }
    void clear() { std::fill(data.begin(), data.end(), T{}); }
    void push(T v) { pos = (pos + 1) & mask; data[(size_t) pos] = v; }
    T at(int delay) const { return data[(size_t) ((pos - delay) & mask)]; }   // 0 is the newest
};

// Largest of the last n values (monotonic queue).
struct SlidingMax
{
    std::vector<double> value;
    std::vector<uint32_t> when;
    int mask = 0, head = 0, size = 0, n = 1;
    uint32_t now = 0;
    void prepare(int maxN)
    {
        int c = 2;
        while (c < maxN + 2) c <<= 1;
        value.assign((size_t) c, 0.);
        when.assign((size_t) c, 0u);
        mask = c - 1;
        clear();
    }
    void clear() { head = size = 0; now = 0; }
    void set(int length) { n = std::clamp(length, 1, mask); clear(); }
    double push(double x)
    {
        while (size > 0 && value[(size_t) ((head + size - 1) & mask)] <= x) --size;
        const int slot = (head + size) & mask;
        value[(size_t) slot] = x;
        when[(size_t) slot] = now;
        ++size;
        while (now - when[(size_t) head] >= (uint32_t) n)
        {
            head = (head + 1) & mask;
            --size;
        }
        ++now;
        return value[(size_t) head];
    }
};

// FIR over the last n inputs. Returns 0 at once while its whole history is 0 (no limiting going on).
struct WindowFir
{
    Ring<double> ring;
    std::vector<double> taps;
    int n = 1, quiet = 0;
    void prepare(int maxN) { ring.prepare(maxN); taps.assign((size_t) maxN + 1, 0.); }
    void clear() { ring.clear(); quiet = n; }
    // sin^2 window with half-sample ends (the smoother of the limiter stages)
    void setSin2(int length)
    {
        n = std::clamp(length, 1, (int) taps.size() - 1);
        double sum = 0;
        for (int k = 0; k < n; ++k) { const double v = std::sin(pi * (k + .5) / n); taps[(size_t) k] = v * v; sum += v * v; }
        for (int k = 0; k < n; ++k) taps[(size_t) k] /= sum;
        clear();
    }
    // Hann without its zero ends
    void setHann(int length)
    {
        n = std::clamp(length, 1, (int) taps.size() - 1);
        double sum = 0;
        for (int k = 0; k < n; ++k) { const double v = std::sin(pi * (k + 1) / (n + 1)); taps[(size_t) k] = v * v; sum += v * v; }
        for (int k = 0; k < n; ++k) taps[(size_t) k] /= sum;
        clear();
    }
    double push(double x)
    {
        ring.push(x);
        if (isZero(x)) { if (quiet < n) ++quiet; }
        else quiet = 0;
        if (quiet >= n) return 0.;
        const double* d = ring.data.data();
        const double* w = taps.data();
        const int first = std::min(n, ring.pos + 1);
        double sum = 0;
        const double* p = d + ring.pos;
        for (int k = 0; k < first; ++k) sum += w[k] * p[-k];
        p = d + ring.mask + first;                     // continues at the top of the ring
        for (int k = first; k < n; ++k) sum += w[k] * p[-k];
        return sum;
    }
};

// ---- IRC I / II / low latency --------------------------------------------------------------------------------
// Window length at 48 kHz against Character (measured), and the release-floor parameters fitted to the measured
// gain traces at Characters 1, 2, 4, 6, 8, 10. Order: c, kap, ts, tq, tP, W, wf, capA, capW, Nl, fb, capPow, tz, gz, tzr, as.
constexpr double characterAt[]{0, .5, 1, 1.5, 2, 3, 4, 5, 6, 7, 8, 9, 10};
constexpr double tapsAt48k[]{1, 5, 13, 21, 33, 59, 90, 124, 163, 204, 249, 298, 348};
constexpr double fitCharacter[]{1, 2, 4, 6, 8, 10};
constexpr int fitCount = 6, fitSize = 16;
constexpr double fitLookAhead[fitCount][fitSize]{
    {0.013329, 0.08519, 6.23152, 0.00049, 46.3085, 9.11206, 0.620953, 1, 268.035, 56.8304, 0, 6.62766, 120.195, 0.091288, 3.10326, 0},
    {0.099356, 0.056605, 5.01165, 0.000635, 94.3771, 10.4842, 0.41052, 1, 186.432, 200.7, 0, 4.03377, 50.0813, 1.22885, 10.5706, 0},
    {0.307059, 0.069882, 4.19027, 0.001331, 106.709, 9.16102, 0.417319, 1, 122.14, 214.892, 0, 1.98968, 46.1368, 1.04922, 10.238, 0.075509},
    {0.708521, 0.066231, 3.60666, 0.001913, 110.233, 9.18571, 0.380372, 1, 29.9683, 198.608, 0, 2.23362, 44.2929, 0.799305, 15.9759, 0.30504},
    {1.87537, 0.066725, 2.87445, 0.000727, 119.593, 9.32904, 0.410997, 1, 172.446, 264.235, 0, 4.05192, 28.534, 0.730553, 4.72764, 0.691445},
    {0.547219, 0.073813, 5.11711, 0.001181, 129, 9.8854, 0.386817, 1, 127.077, 128.739, 0, 4.14047, 49.7075, 1.33135, 11.7453, 0.924}};
constexpr double fitCausal[fitCount][fitSize]{
    {0.013329, 0.08519, 6.23152, 0.00049, 46.3085, 9.11206, 0.620953, 1, 268.035, 56.8304, 0, 6.62766, 120.195, 0.091288, 3.10326, 0},
    {0.028727, 0.006908, 14.3659, 1.9e-05, 80.1243, 8.61671, 0.261488, 1, 218.918, 57.8626, 0, 6.30671, 55.0029, 1.4412, 36.078, 0},
    {0.080522, 0.065445, 12.678, 7e-05, 106.709, 8.94398, 0.203624, 1, 125.258, 149.618, 0, 6.08392, 49.1818, 1.1101, 21.7044, 0.075509},
    {0.132318, 0.123981, 10.9901, 0.000121, 103.54, 9.27124, 0.145759, 1, 31.5975, 241.373, 0, 5.86113, 43.3607, 0.779002, 7.33081, 0.31401},
    {0.132318, 0.123981, 10.9901, 0.000121, 119.593, 9.27124, 0.145759, 1, 31.5975, 241.373, 0, 5.86113, 43.3607, 0.779002, 7.33081, 0.691445},
    {0.132318, 0.123981, 10.9901, 0.000121, 129, 9.27124, 0.145759, 1, 31.5975, 241.373, 0, 5.86113, 43.3607, 0.779002, 7.33081, 0.924}};

double interpolate(const double* x, const double* y, int count, double at)
{
    if (at <= x[0]) return y[0];
    for (int i = 1; i < count; ++i)
        if (at <= x[i]) return y[i - 1] + (y[i] - y[i - 1]) * (at - x[i - 1]) / (x[i] - x[i - 1]);
    return y[count - 1];
}

constexpr int maxTaps48k = 348, maxFloorTaps48k = 266;
int scaled(double samplesAt48k, double rate) { return (int) std::lround(samplesAt48k * rate / 48000.); }

struct IrcComputer
{
    enum Kind { LookAhead, Transient, Causal };
    int taps = 1, floorTaps = 2, shortTaps = 1, guard = 0, delay = 0;
    bool bypass = true, causal = false, transient = false, fromInput = false;
    double c = 0, kap = 0, aS = 0, aQ = 0, aP = 0, sat = 100, wf = 0, capA = 1, capW = 1, capPow = 2, az = 0, gz = 0, azr = 0, slowAmount = 0;
    double peak = 0, activity = 0, floor = 0, previous = 0, open = 0;
    SlidingMax hold0, hold1, holdShort, holdGuard;
    WindowFir fir0, firFloor, fir1, firShort, firGuard;
    Ring<double> need, floors, gains, shortGains;

    void prepare(double rate)
    {
        const int maxN = scaled(maxTaps48k, rate) + 2, maxL = scaled(maxFloorTaps48k, rate) + 2, maxG = 2 * (int) (.004 * rate) + 2;
        for (auto* h : {&hold0, &hold1, &holdShort}) h->prepare(maxN);
        holdGuard.prepare(maxG);
        for (auto* f : {&fir0, &fir1, &firShort}) f->prepare(maxN);
        firFloor.prepare(maxL);
        firGuard.prepare(maxG);
        need.prepare(2 * maxN + maxL + maxG);
        floors.prepare(maxN);
        gains.prepare(maxG);
        shortGains.prepare(maxG);
    }

    // budget: the look-ahead this computer may use, in samples (the mode's fixed latency)
    void configure(Kind kind, double character, double rate, int budget)
    {
        causal = kind == Causal;
        transient = kind == Transient;
        guard = transient ? (int) (.004 * rate) : 0;
        const int core = budget - 2 * guard;
        taps = std::max(1, scaled(interpolate(characterAt, tapsAt48k, 13, character), rate));
        taps = std::min(taps, core / 2 + 1);
        bypass = character <= 0 || taps <= 1;

        double p[fitSize];
        const auto* fit = causal ? fitCausal : fitLookAhead;
        const double ch = std::clamp(character, fitCharacter[0], fitCharacter[fitCount - 1]);
        int hi = 1;
        while (hi < fitCount - 1 && fitCharacter[hi] < ch) ++hi;
        const double t = (ch - fitCharacter[hi - 1]) / (fitCharacter[hi] - fitCharacter[hi - 1]);
        for (int i = 0; i < fitSize; ++i) p[i] = fit[hi - 1][i] + (fit[hi][i] - fit[hi - 1][i]) * t;
        if (character < fitCharacter[0])
        {
            p[0] *= character / fitCharacter[0];      // the floor fades out towards the hard clip of Character 0
            p[15] *= character / fitCharacter[0];
        }
        c = p[0] * 48000. / rate;
        kap = p[1];
        aS = std::exp(-1000. / (p[2] * rate));
        aQ = std::exp(-1000. / (p[3] * rate));
        aP = std::exp(-1000. / (p[4] * rate));
        sat = p[5];
        wf = p[6];
        capA = p[7];
        capW = p[8];
        floorTaps = std::max(2, (int) (p[9] * rate / 48000. + .5));
        if (! causal) floorTaps = std::max(2, std::min(floorTaps, core - 2 * (taps - 1) + 1));
        fromInput = p[10] > .5;
        capPow = p[11];
        az = 1000. / (p[12] * rate);
        gz = p[13];
        azr = std::exp(-1000. / (p[14] * rate));
        slowAmount = p[15];

        shortTaps = std::clamp((int) std::lround(taps / 5.), 1, 2 * guard + 1);
        hold0.set(taps);
        hold1.set(taps);
        fir0.setSin2(taps);
        fir1.setSin2(taps);
        firFloor.setSin2(floorTaps);
        holdShort.set(shortTaps);
        firShort.setSin2(shortTaps);
        holdGuard.set(2 * guard + 1);
        firGuard.setSin2(2 * guard + 1);
        delay = bypass ? 0 : 2 * (taps - 1) + (causal ? 0 : floorTaps - 1) + 2 * guard;
        clear();
    }

    void clear()
    {
        peak = activity = floor = previous = open = 0;
        for (auto* h : {&hold0, &hold1, &holdShort, &holdGuard}) h->clear();
        for (auto* f : {&fir0, &firFloor, &fir1, &firShort, &firGuard}) f->clear();
        need.clear();
        floors.clear();
        gains.clear();
        shortGains.clear();
    }

    // The release floor before smoothing, one sample of the state machine.
    double floorTick(double r, double smoothed)
    {
        peak = std::max(r, peak * aP);
        if (peak < 1.e-9 && floor < 1.e-12 && isZero(previous) && isZero(smoothed))
        {
            peak = floor = activity = 0;
            open *= azr;
            return 0;
        }
        const double src = fromInput ? r : smoothed;
        const double sx = (sat > 50 || src < sat) ? src : 2 * sat * (1 - sat / (2 * src));
        const double d = sx - previous;
        previous = sx;
        const double e = 2 * (d > 0 ? (1 - wf) * d : -wf * d);
        floor = floor * aS + c * e * (peak + kap * activity * aQ);
        activity = activity * aQ + e;
        if (activity < 1.e-30) activity = 0;
        const double slow = slowAmount * peak;
        const double base = peak < capW ? peak * peak / (2 * capW + 1.e-9) : peak - capW / 2;
        const double limit = std::max(1.e-9, capA * (base + open * (peak - base)) - slow);
        const double q = floor / limit;
        if (q > 1) open += (1 - open) * std::min(1., (q - 1) * gz) * az;
        else open *= azr;
        if (floor < 1.e-12) { floor = 0; return slow; }
        return floor / std::pow(1 + std::pow(q, capPow), 1 / capPow) + slow;
    }

    // r: dB over the ceiling now. Returns the reduction in dB for the sample `delay` ago.
    double tick(double r)
    {
        if (bypass) return r;
        need.push(r);
        const int n1 = taps - 1;
        const double smoothed = fir0.push(hold0.push(r));
        const double s = firFloor.push(floorTick(need.at(n1), smoothed));
        const int d1 = n1 + (causal ? 0 : floorTaps - 1);
        floors.push(s);
        const double g = floors.at(n1) + fir1.push(hold1.push(std::max(0., need.at(d1) - s)));
        if (! transient) return g;

        // IRC II (approximate): around isolated short peaks the window is five times shorter and the floor steps aside.
        const double r2 = need.at(d1 + n1), s2 = floors.at(n1);
        shortGains.push(firShort.push(holdShort.push(r2)));
        gains.push(g);
        const double lone = r2 > 0 ? std::clamp(1 - 1.5 * s2 / std::max(r2, 1.e-9), 0., 1.) : 0.;
        const double exempt = firGuard.push(holdGuard.push(lone));
        return std::max(need.at(d1 + n1 + 2 * guard),
                        std::max(shortGains.at(2 * guard - (shortTaps - 1)), (1 - exempt) * gains.at(2 * guard)));
    }
};

// ---- IRC III ----------------------------------------------------------------------------------------------------
// Peaks are taken at once. Between overs a floor bridges the gaps: the geometric mean of a past and a future
// envelope of the duty-weighted need, so it never ramps in before or trails after an isolated event.
struct WideComputer
{
    static constexpr int block = 8;
    struct Style { double meanMs, kappa, tau1, plateau, horizonMs, capMs; };
    static constexpr Style styles[4]{{3, 3, 1, .75, 30, 5}, {3, 3, 1, .60, 30, 4}, {3, 3, 1, .50, 30, 3}, {3, 1.4, 1, .60, 15, 1.5}};

    int reach = 2, half = 0, capTaps = 1, delay = 0, budget = 0, phase = 0, step = 0, quietBlocks = 0;
    double kappa = 1, blockMax = 0, before = 0, after = 0;
    std::vector<double> kernel;
    WindowFir mean, capFir;
    SlidingMax capHold;
    Ring<double> need, blocks, caps;

    static int meanTaps(double rate, const Style& s) { return std::max(1, (int) (s.meanMs * rate / 1000.)) | 1; }
    static int reachOf(double rate, const Style& s) { return std::max(2, (int) std::lround(s.horizonMs * rate / 1000. / block)); }
    static int delayOf(double rate, const Style& s) { return meanTaps(rate, s) / 2 + block * (reachOf(rate, s) - 1) + 11; }
    static int latency(double rate) { return delayOf(rate, styles[0]); }          // the longest; other styles are padded up to it

    void prepare(double rate)
    {
        budget = latency(rate);
        const int maxReach = reachOf(rate, styles[0]), maxCap = ((int) (styles[0].capMs * rate / 1000.) | 1) + 2;
        kernel.assign((size_t) maxReach + 1, 0.);
        mean.prepare(meanTaps(rate, styles[0]) + 2);
        capFir.prepare(maxCap);
        capHold.prepare(maxCap);
        need.prepare(budget + 2);
        blocks.prepare(2 * maxReach + 2);
        caps.prepare(budget + 2);
    }

    void configure(int style, double rate)
    {
        const auto& s = styles[std::clamp(style, 0, 3)];
        kappa = s.kappa;
        const int n1 = meanTaps(rate, s);
        half = n1 / 2;
        mean.setHann(n1);
        reach = std::min(reachOf(rate, s), (int) kernel.size() - 1);
        for (int i = 0; i < reach; ++i)
        {
            const double u = (double) i / reach, t = u * s.horizonMs, taper = std::cos(pi * u / 2);
            kernel[(size_t) i] = ((1 - s.plateau) * std::exp(-(t / s.tau1) * (t / s.tau1)) + s.plateau) * taper * taper;
        }
        capTaps = std::max(1, (int) (s.capMs * rate / 1000.)) | 1;
        capHold.set(capTaps);
        capFir.setHann(capTaps);
        delay = half + block * (reach - 1) + 11;
        clear();
    }

    void clear()
    {
        mean.clear();
        capFir.clear();
        capHold.clear();
        need.clear();
        blocks.clear();
        caps.clear();
        phase = step = 0;
        blockMax = before = after = 0;
        quietBlocks = 2 * reach;
    }

    double tick(double r)
    {
        need.push(r);
        blockMax = std::max(blockMax, kappa * mean.push(r));
        if (++phase == block)
        {
            phase = 0;
            blocks.push(blockMax);
            quietBlocks = blockMax > 0 ? 0 : std::min(quietBlocks + 1, 2 * reach);
            blockMax = 0;
            double past = 0, future = 0;
            if (quietBlocks < 2 * reach)
                for (int lag = 0; lag < reach; ++lag)
                {
                    const double k = kernel[(size_t) lag];
                    past = std::max(past, blocks.at(reach - 1 + lag) * k);
                    future = std::max(future, blocks.at(reach - 1 - lag) * k);
                }
            before = after;
            after = std::sqrt(past * future);
            step = 0;
        }
        const double bridge = before + (after - before) * (step + .5) / block;
        ++step;
        caps.push(capFir.push(capHold.push(r)));
        return std::max(std::min(bridge, caps.at(delay - (capTaps - 1))), need.at(delay));
    }
};

// ---- spectral stage (IRC IV, IRC 5) -------------------------------------------------------------------------------
// gain_dB(f) = -share * (mean need over the frame) * sqrt(Ps(f) / max Ps): Ps is the stereo power smoothed over a
// constant width in octaves. Hann/Hann STFT at 75 % overlap; latency is one frame.
struct Spectral
{
    int order = 10, size = 1024, hop = 256, pos = 0, count = 0;
    double share = 0;
    std::unique_ptr<Fft> fft;
    std::vector<float> window, in[2], out[2];
    std::vector<double> need, power, sum, profile;
    std::vector<int> low, high;
    std::vector<std::complex<float>> work[2];

    void prepare(int frameOrder, double octaves, double rate)
    {
        order = frameOrder;
        size = 1 << order;
        hop = size / 4;
        fft = std::make_unique<Fft>(order);
        window.resize((size_t) size);
        for (int i = 0; i < size; ++i) window[(size_t) i] = (float) (.5 - .5 * std::cos(2 * pi * i / size));
        for (auto& c : in) c.assign((size_t) size, 0.f);
        for (auto& c : out) c.assign((size_t) size, 0.f);
        for (auto& c : work) c.assign((size_t) size, {});
        need.assign((size_t) size, 0.);
        const int bins = size / 2 + 1;
        power.assign((size_t) bins, 0.);
        profile.assign((size_t) bins, 0.);
        sum.assign((size_t) bins + 1, 0.);
        low.resize((size_t) bins);
        high.resize((size_t) bins);
        const double ratio = std::pow(2., octaves / 4), hz = rate / size;       // two passes of half the width
        const auto f = [hz](int b) { return std::max(1., b * hz); };
        for (int b = 0; b < bins; ++b)
        {
            int lo = b, hi = b + 1;
            while (lo > 0 && f(lo - 1) >= f(b) / ratio) --lo;
            while (hi < bins && f(hi) <= f(b) * ratio) ++hi;
            low[(size_t) b] = lo;
            high[(size_t) b] = std::max(hi, lo + 1);
        }
        clear();
    }

    void clear()
    {
        for (auto& c : in) std::fill(c.begin(), c.end(), 0.f);
        for (auto& c : out) std::fill(c.begin(), c.end(), 0.f);
        std::fill(need.begin(), need.end(), 0.);
        pos = count = 0;
    }

    void smooth(std::vector<double>& v)
    {
        const int bins = (int) v.size();
        sum[0] = 0;
        for (int b = 0; b < bins; ++b) sum[(size_t) b + 1] = sum[(size_t) b] + v[(size_t) b];
        for (int b = 0; b < bins; ++b)
        {
            const int lo = low[(size_t) b], hi = high[(size_t) b];
            v[(size_t) b] = (sum[(size_t) hi] - sum[(size_t) lo]) / (hi - lo);
        }
    }

    void frame()
    {
        const int mask = size - 1, bins = size / 2 + 1;
        double meanNeed = 0;
        for (double v : need) meanNeed += v;
        meanNeed *= share / size;
        const float scale = 1.f / 1.5f;
        if (meanNeed <= 1.e-6)
        {
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < size; ++i)
                {
                    const float w = window[(size_t) i];
                    out[c][(size_t) ((pos + i) & mask)] += in[c][(size_t) ((pos + i) & mask)] * w * w * scale;
                }
            return;
        }
        for (int c = 0; c < 2; ++c)
        {
            for (int i = 0; i < size; ++i) work[c][(size_t) i] = in[c][(size_t) ((pos + i) & mask)] * window[(size_t) i];
            fft->transform(work[c]);
        }
        double top = 0;
        for (int b = 0; b < bins; ++b) power[(size_t) b] = (double) std::norm(work[0][(size_t) b]) + (double) std::norm(work[1][(size_t) b]);
        smooth(power);
        smooth(power);
        for (double v : power) top = std::max(top, v);
        const double k = -meanNeed * .05 * std::log(10.);
        for (int b = 0; b < bins; ++b)
        {
            const float g = (float) std::exp(k * std::sqrt(power[(size_t) b] / (top + 1.e-20)));
            work[0][(size_t) b] *= g;
            work[1][(size_t) b] *= g;
        }
        for (int c = 0; c < 2; ++c)
        {
            auto& w = work[c];
            for (int i = 1; i < size / 2; ++i) w[(size_t) (size - i)] = std::conj(w[(size_t) i]);
            for (auto& v : w) v = std::conj(v);
            fft->transform(w);
            for (int i = 0; i < size; ++i)
                out[c][(size_t) ((pos + i) & mask)] += w[(size_t) i].real() * window[(size_t) i] * (scale / (float) size);
        }
    }

    void tick(float& l, float& r, double needDb)
    {
        in[0][(size_t) pos] = l;
        in[1][(size_t) pos] = r;
        l = out[0][(size_t) pos];
        r = out[1][(size_t) pos];
        out[0][(size_t) pos] = out[1][(size_t) pos] = 0;
        need[(size_t) pos] = needDb;
        pos = (pos + 1) & (size - 1);
        if (++count == hop)
        {
            count = 0;
            frame();
        }
    }
};

// ---- soft clip and upward compression ---------------------------------------------------------------------------------
// Transfer curves at full mix, |x| = 0, .05 .. 1 (measured); 1 above.
constexpr float softCurves[3][21]{
    {0, .0595f, .119f, .1785f, .238f, .2975f, .357f, .4165f, .476f, .5355f, .595f, .6545f, .714f, .7735f, .833f, .8921f, .9455f, .9819f, .9972f, .9999f, 1},
    {0, .0763f, .1525f, .2288f, .305f, .3813f, .4575f, .5337f, .6099f, .6855f, .7585f, .8261f, .8846f, .9309f, .9639f, .9842f, .9947f, .9988f, .9999f, 1, 1},
    {0, .1f, .2f, .2997f, .3985f, .4953f, .5881f, .6747f, .753f, .8208f, .877f, .9208f, .953f, .9747f, .9881f, .9953f, .9985f, .9997f, 1, 1, 1}};

float softClip(float x, const float* curve, float mix)
{
    const float a = std::abs(x);
    float y = 1;
    if (a < 1)
    {
        const float at = a * 20;
        const int i = std::min(19, (int) at);
        y = curve[i] + (curve[i + 1] - curve[i]) * (at - (float) i);
    }
    return x + mix * (std::copysign(y, x) - x);
}

// Wet weight against the peak level below the ceiling (measured, static).
constexpr double upLevel[]{-200, -20, -16, -12, -9, -6, -3, -1, 0};
constexpr double upWeight[]{1, 1, .9968, .8198, .5243, .2774, .1201, .0526, 0};

constexpr int truePeakTaps = 32, truePeakDelay = 15;
} // namespace

struct Maximizer::State
{
    // lift of low levels
    SlidingMax upHold;
    Ring<float> upAudio[2];
    int upLook = 0;
    double upEnv = 0, upRelease = 0;
    // need of the unprocessed signal, for the spectral stage
    WideComputer scout;
    Ring<float> scoutAudio[2];
    Spectral spectral[4];                       // IRC IV classic, modern, transient; IRC 5
    Spectral* active = nullptr;
    // final limiter
    IrcComputer irc[2];
    WideComputer wide;
    bool useWide = false, twoGains = false;
    Ring<float> audio[2];
    Ring<double> pad[2];
    float half[truePeakTaps]{};
    int computerDelay = 0, limiterLatency = 0, ircBudget = 0;
    double gain = 1;                            // smoothed input gain
    double gainStep = 0;

    void prepare(double rate)
    {
        upLook = scaled(479, rate);
        upHold.prepare(upLook + 2);
        upRelease = std::exp(-1. / (.25 * rate));
        for (auto& a : upAudio) a.prepare(upLook + 2);
        scout.prepare(rate);
        for (auto& a : scoutAudio) a.prepare(WideComputer::latency(rate) + 2);
        const int up = rate > 60000 ? (rate > 120000 ? 2 : 1) : 0;
        spectral[0].prepare(10 + up, .6, rate);
        spectral[1].prepare(11 + up, .6, rate);
        spectral[2].prepare(12 + up, .6, rate);
        spectral[3].prepare(12 + up, 3.4, rate);
        for (auto& c : irc) c.prepare(rate);
        wide.prepare(rate);
        const int most = std::max(scaled(810, rate) + 2 * (int) (.004 * rate), WideComputer::latency(rate)) + truePeakDelay + 4;
        for (auto& a : audio) a.prepare(most);
        for (auto& a : pad) a.prepare(most);
        double sum = 0;
        for (int m = 0; m < truePeakTaps; ++m)
        {
            const double k = m - 15.5, w = std::sin(pi * (m + 1) / 33.);
            half[m] = (float) (std::sin(pi * k) / (pi * k) * w * w);
            sum += half[m];
        }
        for (auto& h : half) h = (float) (h / sum);
        gainStep = 1 - std::exp(-1. / (.005 * rate));
    }

    void clear()
    {
        upHold.clear();
        upEnv = 0;
        for (auto& a : upAudio) a.clear();
        scout.clear();
        for (auto& a : scoutAudio) a.clear();
        for (auto& s : spectral) s.clear();
        for (auto& c : irc) c.clear();
        wide.clear();
        for (auto& a : audio) a.clear();
        for (auto& a : pad) a.clear();
    }
};

void Maximizer::prepare(double rate)
{
    rate_ = rate;
    s_ = std::make_shared<State>();
    s_->prepare(rate);
    configured_ = false;
    configure();
    s_->gain = dbToGain(p.gain);
}

void Maximizer::reset()
{
    if (s_ == nullptr) return;
    s_->clear();
    s_->gain = dbToGain(p.gain);
    meter_.store(0, std::memory_order_relaxed);
}

// Sets every stage for the current mode, style and Character. Allocation-free: prepare() sized the buffers.
void Maximizer::configure()
{
    auto& s = *s_;
    const int mode = std::clamp(p.mode, 0, (int) modeCount - 1), style = std::clamp(p.style, 0, 3);
    const bool structural = ! configured_ || mode != applied_.mode || style != applied_.style || p.truePeak != applied_.truePeak
        || (p.upward > 0) != (applied_.upward > 0);
    const int guard = (int) (.004 * rate_);
    s.active = nullptr;
    s.useWide = false;
    IrcComputer::Kind kind = IrcComputer::LookAhead;
    s.ircBudget = scaled(810, rate_);
    int scoutStyle = 1;
    switch (mode)
    {
        case Irc2: kind = IrcComputer::Transient; s.ircBudget += 2 * guard; break;
        case LowLatency: kind = IrcComputer::Causal; s.ircBudget = scaled(378, rate_); break;
        case Irc3: s.useWide = true; break;
        case Irc4:
            s.active = &s.spectral[std::min(style, 2)];
            s.active->share = style == 0 ? .08 : style == 1 ? .5 : .75;
            s.useWide = style >= 2;
            scoutStyle = style >= 2 ? 2 : 1;
            break;
        case Irc5:
            s.active = &s.spectral[3];
            s.active->share = 1;
            s.useWide = true;
            scoutStyle = style;
            break;
        default: break;
    }
    const int wideStyle = mode == Irc4 ? 2 : style;
    if (s.useWide)
    {
        if (structural) s.wide.configure(wideStyle, rate_);
        s.computerDelay = s.wide.delay;
        s.limiterLatency = WideComputer::latency(rate_);
    }
    else
    {
        for (auto& c : s.irc) c.configure(kind, p.character, rate_, s.ircBudget);
        s.computerDelay = s.irc[0].delay;
        s.limiterLatency = s.ircBudget;
    }
    if (p.truePeak) s.limiterLatency += truePeakDelay;
    if (s.active != nullptr && structural) s.scout.configure(scoutStyle, rate_);
    look_ = s.limiterLatency + (p.upward > 0 ? s.upLook : 0) + (s.active != nullptr ? s.scout.delay + s.active->size : 0);
    if (structural)
    {
        s.upHold.set(s.upLook + 1);
        s.clear();
    }
    applied_ = p;
    configured_ = true;
}

void Maximizer::process(float* l, float* r, int n)
{
    if (s_ == nullptr) return;
    if (! configured_ || p.mode != applied_.mode || p.style != applied_.style || p.truePeak != applied_.truePeak
        || ! same(p.character, applied_.character) || (p.upward > 0) != (applied_.upward > 0))
        configure();
    auto& s = *s_;
    const double target = dbToGain(std::clamp(p.gain, -24.f, 60.f));
    const float ceiling = dbToGain(std::clamp(p.ceiling, -40.f, 0.f));
    const bool up = p.upward > 0, clip = p.softClip && p.softClipMix > 0, truePeak = p.truePeak;
    const double lift = std::pow(10., std::clamp((double) p.upward, 0., 10.) / 20.) - 1;
    const float* curve = softCurves[std::clamp(p.softClipMode, 0, 2)];
    const float mix = std::clamp(p.softClipMix * .01f, 0.f, 1.f);
    const float other = std::clamp(p.stereoLink * .01f, 0.f, 1.f);             // how much of the other channel the detector reads
    const bool twoGains = ! s.useWide && other < 1;
    if (twoGains && ! s.twoGains) s.irc[1].clear();
    s.twoGains = twoGains;
    const int padDelay = std::max(0, s.limiterLatency - (truePeak ? truePeakDelay : 0) - s.computerDelay);
    const int audioDelay = s.limiterLatency;
    double most = 0;
    const auto toNeed = [](float level) { return level > 1 ? 20. * std::log10((double) level) : 0.; };

    for (int i = 0; i < n; ++i)
    {
        s.gain += (target - s.gain) * s.gainStep;
        float x[2]{(float) (l[i] * s.gain), (float) (r[i] * s.gain)};

        if (up)
        {
            const double held = s.upHold.push(std::max(std::abs(x[0]), std::abs(x[1])));
            s.upEnv = std::max(held, s.upEnv * s.upRelease);
            const double k = interpolate(upLevel, upWeight, 9, 20. * std::log10(std::max(s.upEnv, 1.e-10)));
            for (int c = 0; c < 2; ++c)
            {
                s.upAudio[c].push(x[c]);
                x[c] = (float) (s.upAudio[c].at(s.upLook) * (1 + k * lift));
            }
        }
        if (clip)
            for (auto& v : x) v = softClip(v, curve, mix);

        if (s.active != nullptr)
        {
            const double need = s.scout.tick(toNeed(std::max(std::abs(x[0]), std::abs(x[1]))));
            for (int c = 0; c < 2; ++c)
            {
                s.scoutAudio[c].push(x[c]);
                x[c] = s.scoutAudio[c].at(s.scout.delay);
            }
            s.active->tick(x[0], x[1], need);
        }

        float level[2];
        for (int c = 0; c < 2; ++c)
        {
            s.audio[c].push(x[c]);
            level[c] = std::abs(x[c]);
            if (truePeak)
            {
                float mid = 0;
                for (int m = 0; m < truePeakTaps; ++m) mid += s.half[m] * s.audio[c].at(m);
                level[c] = std::max(std::abs(s.audio[c].at(truePeakDelay)), std::abs(mid));
            }
        }
        double g[2];
        if (s.useWide) g[0] = g[1] = s.wide.tick(toNeed(std::max(level[0], level[1])));
        else if (twoGains)
        {
            g[0] = s.irc[0].tick(toNeed(std::max(level[0], other * level[1])));
            g[1] = s.irc[1].tick(toNeed(std::max(level[1], other * level[0])));
        }
        else g[0] = g[1] = s.irc[0].tick(toNeed(std::max(level[0], level[1])));

        float y[2];
        for (int c = 0; c < 2; ++c)
        {
            s.pad[c].push(g[c]);
            const double reduction = s.pad[c].at(padDelay);
            most = std::max(most, reduction);
            float v = s.audio[c].at(audioDelay);
            if (reduction > 0) v = (float) (v * std::exp(reduction * (-.05 * 2.302585092994046)));
            y[c] = std::clamp(v, -1.f, 1.f) * ceiling;     // the clamp only acts while a setting changes
        }
        l[i] = y[0];
        r[i] = y[1];
    }
    meter_.store((float) most, std::memory_order_relaxed);
}
} // namespace sonora::dsp::master
