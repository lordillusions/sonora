#include "devices/native/PhaseAlign.h"

#include <algorithm>
#include <cmath>

namespace sonora::devices
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
// Olli Niemitalo's 90-degree allpass pair (4 second-order sections each): A one sample late and B are 90 degrees apart
// within about a degree from 20 Hz up at 44.1 / 48 kHz.
constexpr float kChainA[4] = {0.6923878f, 0.9360654322959f, 0.9882295226860f, 0.9987488452737f};
constexpr float kChainB[4] = {0.4021921162426f, 0.8561710882420f, 0.9722909545651f, 0.9952884791278f};

std::vector<ParameterInfo> phaseParameters()
{
    using P = PhaseAlign;
    std::vector<ParameterInfo> p(P::NumParams);
    p[P::Crossover] = makeParam("Crossover", "Crossover", 60, 400, 150, "Hz");
    p[P::ModeParam] = makeParam("Mode", "Mode", 0, 2, 0, "", false, {"Auto", "Hold", "Manual"});
    p[P::Angle] = makeParam("Angle", "Angle", -180, 180, 0, "deg");
    p[P::Speed] = makeParam("Speed", "Speed", 5, 2000, 120, "ms");
    p[P::Threshold] = makeParam("Threshold", "Threshold", -60, 0, -30, "dB");
    p[P::Window] = makeParam("Window", "Window", 20, 400, 150, "ms");
    p[P::MinCoherence] = makeParam("MinCoherence", "Min. Coherence", 0, 1, 0.25f, "%");
    p[P::Listen] = makeParam("Listen", "Listen", 0, 2, 0, "", false, {"Bass", "Sum", "Original Sum"});
    p[P::Output] = makeParam("Output", "Output", -24, 12, 0, "dB");
    std::vector<std::string> divisions;
    for (int divisor : P::kDivisors) divisions.push_back("1/" + std::to_string(divisor));
    p[P::Monitor] = makeParam("Monitor", "Monitor Window", 0, (float) (divisions.size() - 1), P::kQuarter, "", false, divisions);
    return p;
}

float wrapDegrees(float d)
{
    d = std::fmod(d + 180.0f, 360.0f);
    if (d < 0) d += 360.0f;
    return d - 180.0f;
}
} // namespace

PhaseAlign::PhaseAlign() : NativeDevice(phaseParameters()) {}

void PhaseAlign::SvfCoeffs::set(double sampleRate, float hz)
{
    const double g = std::tan(kPi * std::min((double) hz, sampleRate * 0.45) / sampleRate);
    k = 1.41421356f;
    a1 = (float) (1.0 / (1.0 + g * (g + k)));
    a2 = (float) g * a1;
    a3 = (float) g * a2;
}

void PhaseAlign::split(Lr4& f, const SvfCoeffs& c, float x, float& low, float& high)
{
    const auto stage = [&c](Svf& s, float in, float& lp, float& hp) {
        const float v3 = in - s.ic2, v1 = c.a1 * s.ic1 + c.a2 * v3, v2 = s.ic2 + c.a2 * s.ic1 + c.a3 * v3;
        s.ic1 = 2 * v1 - s.ic1;
        s.ic2 = 2 * v2 - s.ic2;
        lp = v2;
        hp = in - c.k * v1 - v2;
    };
    float l1, h1, l2, h2, unused;
    stage(f.lp[0], x, l1, unused);
    stage(f.lp[1], l1, l2, unused);
    stage(f.hp[0], x, unused, h1);
    stage(f.hp[1], h1, unused, h2);
    low = l2;
    high = h2;
}

float PhaseAlign::hilbertStep(HilbertChain& c, const float (&coefficients)[4], float x)
{
    for (int s = 0; s < 4; ++s)
    {
        const float a2 = coefficients[s] * coefficients[s];
        const float y = a2 * (x + c.y2[(size_t) s]) - c.x2[(size_t) s];
        c.x2[(size_t) s] = c.x1[(size_t) s];
        c.x1[(size_t) s] = x;
        c.y2[(size_t) s] = c.y1[(size_t) s];
        c.y1[(size_t) s] = y;
        x = y;
    }
    return x;
}

void PhaseAlign::setHostInfo(const HostInfo& info)
{
    if (std::isfinite(info.tempo) && info.tempo > 0)
        tempo_.store(std::clamp(info.tempo, 20.0, 999.0), std::memory_order_relaxed);
}

double PhaseAlign::monitorMs(int division, double bpm)
{
    const int index = std::clamp(division, 0, (int) kDivisors.size() - 1);
    return 240000.0 / (kDivisors[(size_t) index] * bpm);
}

void PhaseAlign::prepare(double sampleRate, int)
{
    sampleRate_ = sampleRate > 0 ? sampleRate : 44100.0;
    reset();
}

void PhaseAlign::reset()
{
    for (auto& f : bassSplit_) f = {};
    kickSplit_ = {};
    for (auto& c : chainA_) c = {};
    for (auto& c : chainB_) c = {};
    delayA_[0] = delayA_[1] = 0;
    fast_ = slow_ = 0;
    armed_ = true;
    inHit_ = false;
    sinceHit_ = 1 << 30;
    crossoverHz_ = 0;
    angle_ = learned_ = 0;
    cosA_ = 1;
    sinA_ = 0;
    rotationCounter_ = 0;
    mix_ = mixTarget_ = std::lround(value(ModeParam)) == Manual ? 1.0f : 0.0f;
    previousWorth_ = false;
    previousAttackCancelled_ = {};
    quickRelease_ = false;
    invert_ = false;
    flipMix_ = 0;
    flippedShown_.store(false);
    hits_.store(0);
    historyNext_.store(0);
    shapeBin_ = kShapeBins;
    quietSamples_ = sinceMonitor_ = 1 << 30;
    shapeDivision_.store(-1);
    shapeSerial_.fetch_add(1, std::memory_order_release);
    angleShown_.store(0);
    target_.store(0);
    mixShown_.store(mix_);
    coherence_.store(0);
    gainDb_.store(0);
    potentialDb_.store(0);
    bassUnderKickDb_.store(-120);
    sidechainPresent_.store(false);
    verdict_.store(NoKick);
}

void PhaseAlign::finishHit()
{
    inHit_ = false;
    const double bass = 0.5 * (aa_ + bb_);
    const double magnitude = std::sqrt(ca_ * ca_ + cb_ * cb_);
    const double coherence = kk_ > 1e-12 && bass > 1e-12 ? std::min(1.0, magnitude / std::sqrt(kk_ * bass)) : 0.0;
    const float best = (float) (std::atan2(-cb_, ca_) * 180.0 / kPi);
    // Energy of (kick + high + c*A - s*B), including all cross terms. On a short
    // tail the two quadrature signals need not have identical power. The applied
    // value is measured separately, including the actual glide and wet/dry fade.
    const double c = magnitude > 0 ? ca_ / magnitude : 1;
    const double s = magnitude > 0 ? -cb_ / magnitude : 0;
    const double predicted = base_ + c * c * aa_ + s * s * bb_ - 2 * c * s * ab_ + 2 * (c * baseA_ - s * baseB_);
    const auto db = [this](double e) {
        return (float) (10.0 * std::log10(std::max(1e-12, e) / std::max(1e-12, drySum_)));
    };
    // A short bass attack can end before the allpass pair settles. Only fall
    // back to direct polarity reversal when rotation cannot recover the sum.
    const bool flip = db(predicted) < kWorthDb && db(invertedSum_) >= kWorthDb;
    const float potentialDb = db(flip ? invertedSum_ : predicted);
    const float appliedDb = db(wetSum_);
    const float bassUnderKick = kk_ > 1e-12 ? (float) (10.0 * std::log10(std::max(bass, 1e-30) / kk_)) : -120.0f;
    const bool used = coherence >= (double) value(MinCoherence) && kk_ > 1e-10 && bassUnderKick >= -40;
    const int mode = (int) std::lround(value(ModeParam));
    const bool worth = used && potentialDb >= kWorthDb;
    if (mode == Auto)
    {
        if (worth)
        {
            learned_ = flip ? 180.0f : best;
            invert_ = flip;
        }
        // Require confirmation to engage, but never keep applying a stale
        // rotation for eight more beats after the dry bass comes into phase.
        mixTarget_ = worth && previousWorth_ ? 1.0f : 0.0f;
        if (mixTarget_ > 0) quickRelease_ = false;
        previousWorth_ = worth;
    }
    Verdict v = Aligning;
    if (mode == Manual) v = ManualAngle;
    else if (! used) v = bassUnderKick < -40.0f ? Silent : Unrelated;
    else if (potentialDb < kWorthDb) v = InPhase;
    verdict_.store(v, std::memory_order_relaxed);

    coherence_.store((float) coherence, std::memory_order_relaxed);
    gainDb_.store(appliedDb, std::memory_order_relaxed);
    potentialDb_.store(potentialDb, std::memory_order_relaxed);
    bassUnderKickDb_.store(bassUnderKick, std::memory_order_relaxed);
    const int slot = historyNext_.load(std::memory_order_relaxed);
    histAngle_[(size_t) slot].store(flip ? 180.0f : best, std::memory_order_relaxed);
    histCoherence_[(size_t) slot].store((float) coherence, std::memory_order_relaxed);
    histGain_[(size_t) slot].store(appliedDb, std::memory_order_relaxed);
    histPotential_[(size_t) slot].store(potentialDb, std::memory_order_relaxed);
    histBass_[(size_t) slot].store(bassUnderKick, std::memory_order_relaxed);
    histUsed_[(size_t) slot].store(used, std::memory_order_relaxed);
    historyNext_.store((slot + 1) % kHistory, std::memory_order_relaxed);
    hits_.fetch_add(1, std::memory_order_release);
}

void PhaseAlign::flushMonitorBin()
{
    const float inv = 1.0f / (float) shapeCounter_;
    do
    {
        capKick_[(size_t) shapeBin_] = binKick_ * inv;
        capBefore_[(size_t) shapeBin_] = binBefore_ * inv;
        capAfter_[(size_t) shapeBin_] = binAfter_ * inv;
        ++shapeBin_;
        shapeProgress_ -= 1.0;
    }
    while (shapeProgress_ >= 1.0 && shapeBin_ < kShapeBins);
    shapeCounter_ = 0;
    binKick_ = binBefore_ = binAfter_ = 0;
    if (shapeBin_ < kShapeBins) return;
    for (int b = 0; b < kShapeBins; ++b)
    {
        shapeKick_[(size_t) b].store(capKick_[(size_t) b], std::memory_order_relaxed);
        shapeBefore_[(size_t) b].store(capBefore_[(size_t) b], std::memory_order_relaxed);
        shapeAfter_[(size_t) b].store(capAfter_[(size_t) b], std::memory_order_relaxed);
    }
    shapeDivision_.store(captureDivision_, std::memory_order_relaxed);
    shapeSerial_.fetch_add(1, std::memory_order_release);
}

void PhaseAlign::process(juce::AudioBuffer<float>& audio, juce::MidiBuffer&)
{
    const int n = audio.getNumSamples();
    if (n <= 0 || audio.getNumChannels() < 1) return;
    float* left = audio.getWritePointer(0);
    float* right = audio.getNumChannels() > 1 ? audio.getWritePointer(1) : left;
    const juce::AudioBuffer<float>* sc = sidechain_ != nullptr && sidechain_->getNumSamples() >= n && sidechain_->getNumChannels() > 0
                                             ? sidechain_ : nullptr;
    sidechainPresent_.store(sc != nullptr, std::memory_order_relaxed);
    const float* kickL = sc != nullptr ? sc->getReadPointer(0) : nullptr;
    const float* kickR = sc != nullptr ? sc->getReadPointer(std::min(1, sc->getNumChannels() - 1)) : nullptr;

    if (const float hz = value(Crossover); std::abs(hz - crossoverHz_) > 0.01f)
    {
        crossoverHz_ = hz;
        crossover_.set(sampleRate_, hz);
    }
    const int mode = (int) std::lround(value(ModeParam));
    const int listen = (int) std::lround(value(Listen));
    const float threshold = juce::Decibels::decibelsToGain(value(Threshold));
    const float output = juce::Decibels::decibelsToGain(value(Output));
    windowSamples_ = std::max(16, (int) (value(Window) * 0.001f * (float) sampleRate_));
    const int division = monitorDivision();
    const double binStep = 1000.0 * kShapeBins / (sampleRate_ * monitorMs(division, tempo()));
    if (division != captureDivision_ || kickL == nullptr) shapeBin_ = kShapeBins;
    const float manualAngle = value(Angle);
    const float degreesPerSample = 180.0f / std::max(1.0f, value(Speed) * 0.001f * (float) sampleRate_);
    const auto coefficient = [&](double seconds) { return (float) std::exp(-1.0 / (seconds * sampleRate_)); };
    const float fastAttack = coefficient(0.0005), fastRelease = coefficient(0.03);
    const float slowAttack = coefficient(0.03), slowRelease = coefficient(0.3);
    const int refractory = (int) (0.06 * sampleRate_);
    const int quietGap = (int) (0.015 * sampleRate_);
    const bool bypass = isBypassed();
    if (mode == Manual)
    {
        mixTarget_ = 1.0f;
        invert_ = previousWorth_ = false;
    }
    if (kickL == nullptr)
    {
        inHit_ = false;
        armed_ = true;
        kickSplit_ = {};
        quietSamples_ = sinceMonitor_ = 1 << 30;
        fast_ = slow_ = 0;
        sinceHit_ = 1 << 30;
        previousWorth_ = false;
        if (mode == Auto) mixTarget_ = 0;
    }
    if (kickL == nullptr) verdict_.store(mode == Manual ? ManualAngle : NoKick, std::memory_order_relaxed);
    else if (hits_.load(std::memory_order_relaxed) == 0 && mode != Manual) verdict_.store(Waiting, std::memory_order_relaxed);
    const float mixStep = 1.0f / (float) (0.15 * sampleRate_);
    const int attackSamples = (int) (0.008 * sampleRate_);
    const float releaseStep = 1.0f / (float) (0.003 * sampleRate_);
    const int timeout = (int) sampleRate_;
    const int maxWait = std::min(2 * windowSamples_, (int) (0.30 * sampleRate_));
    const int minOverlap = std::min(windowSamples_, (int) (0.06 * sampleRate_));

    for (int i = 0; i < n; ++i)
    {
        const float inL = left[i], inR = right[i];
        // ---- the bass: split, rotate the low band
        float lowL, highL, lowR, highR;
        split(bassSplit_[0], crossover_, inL, lowL, highL);
        split(bassSplit_[1], crossover_, inR, lowR, highR);
        float a[2], b[2];
        const float lows[2] = {lowL, lowR};
        for (int ch = 0; ch < 2; ++ch)
        {
            const float rawA = hilbertStep(chainA_[ch], kChainA, lows[ch]);
            a[ch] = delayA_[ch];
            delayA_[ch] = rawA;
            b[ch] = hilbertStep(chainB_[ch], kChainB, lows[ch]);
        }

        // ---- glide the angle (cos/sin every 16 samples)
        if (--rotationCounter_ <= 0)
        {
            rotationCounter_ = 16;
            const float target = mode == Manual ? manualAngle : learned_;
            const float delta = wrapDegrees(target - angle_);
            const float step = degreesPerSample * 16.0f;
            angle_ = std::abs(delta) <= step ? target : wrapDegrees(angle_ + std::copysign(step, delta));
            cosA_ = std::cos((double) angle_ * kPi / 180.0);
            sinA_ = std::sin((double) angle_ * kPi / 180.0);
        }
        const float rotL = (float) (cosA_ * a[0] - sinA_ * b[0]), rotR = (float) (cosA_ * a[1] - sinA_ * b[1]);

        // ---- the kick: low band, detector, correlation over the hit's window
        float kickFull = 0, kickLow = 0;
        if (kickL != nullptr)
        {
            kickFull = 0.5f * (kickL[i] + kickR[i]) * sidechainGain_;
            float unused;
            split(kickSplit_, crossover_, kickFull, kickLow, unused);
            const float level = std::abs(kickLow);
            fast_ = level > fast_ ? fastAttack * fast_ + (1 - fastAttack) * level : fastRelease * fast_ + (1 - fastRelease) * level;
            slow_ = level > slow_ ? slowAttack * slow_ + (1 - slowAttack) * level : slowRelease * slow_ + (1 - slowRelease) * level;
            if (sinceHit_ < timeout && ++sinceHit_ == timeout && mode == Auto)
            {
                previousWorth_ = false;
                mixTarget_ = 0;
                verdict_.store(Waiting, std::memory_order_relaxed);
            }
            if (! armed_ && fast_ < 1.1f * slow_) armed_ = true;
            if (armed_ && ! inHit_ && sinceHit_ > refractory && fast_ > threshold && fast_ > 1.4f * slow_)
            {
                armed_ = false;
                inHit_ = true;
                sinceHit_ = hitSamples_ = 0;
                peakEnvelope_ = 0;
                overlapStart_ = -1;
                ca_ = cb_ = kk_ = aa_ = bb_ = drySum_ = wetSum_ = invertedSum_ = 0;
                base_ = ab_ = baseA_ = baseB_ = 0;
            }

            // Line up the grid with the unfiltered attack after a rest. The
            // low-band detector can fire tens of ms later on a pitch sweep.
            // Fall back to it for kicks without a quiet gap. Never retrigger
            // a longer display span just because another kick arrived.
            const bool loud = std::abs(kickFull) >= threshold;
            const bool attack = loud && quietSamples_ >= quietGap;
            quietSamples_ = loud ? 0 : std::min(quietGap, quietSamples_ + 1);
            if (sinceMonitor_ < refractory) ++sinceMonitor_;
            if ((attack || sinceHit_ == 0) && sinceMonitor_ >= refractory && shapeBin_ >= kShapeBins - 1)
            {
                // Rounding a beat to samples may bring the next onset a sample early.
                if (shapeBin_ == kShapeBins - 1 && shapeCounter_ > 0) flushMonitorBin();
                captureDivision_ = division;
                shapeProgress_ = 0;
                sinceMonitor_ = shapeBin_ = shapeCounter_ = 0;
                binKick_ = binBefore_ = binAfter_ = 0;
            }
        }
        mix_ += std::clamp(mixTarget_ - mix_, quickRelease_ ? -releaseStep : -mixStep, mixStep);
        const float flipTarget = invert_ ? 1.0f : 0.0f;
        flipMix_ = mix_ <= 0 ? flipTarget : flipMix_ + std::clamp(flipTarget - flipMix_, -mixStep, mixStep);
        const float amount = bypass ? 0.0f : mix_;
        const float bassL = std::lerp(inL, std::lerp(rotL + highL, -inL, flipMix_), amount);
        const float bassR = std::lerp(inR, std::lerp(rotR + highR, -inR, flipMix_), amount);
        // PLG-21d. Integrate the tempo across blocks, including a tempo change
        // between the initial kick transient and a delayed bass entry.
        if (shapeBin_ < kShapeBins)
        {
            binKick_ += kickFull;
            binBefore_ += 0.5f * (inL + inR);
            binAfter_ += 0.5f * (bassL + bassR);
            ++shapeCounter_;
            shapeProgress_ += binStep;
            if (shapeProgress_ + 1e-9 >= 1.0) flushMonitorBin();
        }
        if (inHit_)
        {
            // PLG-21c. A rest before the bass carries no phase information. If
            // the kick is still strong, allow one more window for a late entry.
            // Keep at least a few cycles for the decision near a window edge.
            peakEnvelope_ = std::max(peakEnvelope_, fast_);
            const float monoIn = 0.5f * (inL + inR);
            if (overlapStart_ < 0 && std::abs(monoIn) > peakEnvelope_ * 0.01f)
                overlapStart_ = hitSamples_;
            ++hitSamples_;
            if (overlapStart_ < 0)
            {
                if (hitSamples_ >= windowSamples_ && (hitSamples_ >= maxWait || fast_ < 0.25f * peakEnvelope_))
                    finishHit();
            }
            else
            {
                const double aMid = 0.5 * (a[0] + a[1]), bMid = 0.5 * (b[0] + b[1]);
                const double base = kickFull + 0.5 * (highL + highR);
                const float monoOut = 0.5f * (bassL + bassR);
                // Use the kick as heard for phase. The detector's low-pass adds delay.
                ca_ += kickFull * aMid;
                cb_ += kickFull * bMid;
                kk_ += (double) kickLow * kickLow;
                aa_ += aMid * aMid;
                bb_ += bMid * bMid;
                ab_ += aMid * bMid;
                base_ += base * base;
                baseA_ += base * aMid;
                baseB_ += base * bMid;
                drySum_ += (double) (kickFull + monoIn) * (kickFull + monoIn);
                invertedSum_ += (double) (kickFull - monoIn) * (kickFull - monoIn);
                wetSum_ += (double) (kickFull + monoOut) * (kickFull + monoOut);
                // A reversal can make last hit's correction actively destructive.
                // Compare the same attack interval on consecutive hits. Release
                // early only on a clear switch from cancellation to addition.
                const int elapsed = hitSamples_ - overlapStart_;
                if (mode == Auto && (elapsed == attackSamples || elapsed == 3 * attackSamples))
                {
                    // Check again after the allpass chains have settled.
                    auto& cancelled = previousAttackCancelled_[elapsed == attackSamples ? 0u : 1u];
                    if (cancelled && drySum_ > 1.25 * invertedSum_ && wetSum_ < 0.63 * drySum_)
                    {
                        quickRelease_ = true;
                        mixTarget_ = 0;
                        previousWorth_ = false;
                    }
                    cancelled = invertedSum_ > 1.25 * drySum_;
                }
                const int length = std::max(windowSamples_ - overlapStart_, minOverlap);
                if (elapsed >= length) finishHit();
            }
        }

        if (bypass) continue;
        float outL = bassL * output, outR = bassR * output;
        if (listen == ListenOriginalSum) { outL = inL; outR = inR; }
        if (listen != ListenBass && kickL != nullptr)
        {
            outL += kickL[i] * sidechainGain_;
            outR += kickR[i] * sidechainGain_;
        }
        left[i] = outL;
        if (right != left) right[i] = outR;
    }
    flippedShown_.store(flipMix_ > 0.5f && mix_ > 0, std::memory_order_relaxed);
    angleShown_.store(flipMix_ > 0.5f ? 180.0f : angle_, std::memory_order_relaxed);
    target_.store(mode == Manual ? manualAngle : learned_, std::memory_order_relaxed);
    mixShown_.store(mix_, std::memory_order_relaxed);
}

PhaseAlign::HitRecord PhaseAlign::history(int newestFirst) const
{
    const uint32_t count = hits_.load(std::memory_order_acquire);
    if (newestFirst < 0 || newestFirst >= kHistory || (uint32_t) newestFirst >= count) return {};
    const int slot = ((historyNext_.load(std::memory_order_relaxed) - 1 - newestFirst) % kHistory + kHistory) % kHistory;
    return {histAngle_[(size_t) slot].load(std::memory_order_relaxed), histCoherence_[(size_t) slot].load(std::memory_order_relaxed),
            histGain_[(size_t) slot].load(std::memory_order_relaxed), histPotential_[(size_t) slot].load(std::memory_order_relaxed),
            histBass_[(size_t) slot].load(std::memory_order_relaxed), histUsed_[(size_t) slot].load(std::memory_order_relaxed)};
}

bool PhaseAlign::takeShape(Shape& out, uint32_t serial) const
{
    const uint32_t now = shapeSerial_.load(std::memory_order_acquire);
    if (now == serial) return false;
    out.division = shapeDivision_.load(std::memory_order_relaxed);
    out.bins = out.division < 0 ? 0 : kShapeBins;
    for (int b = 0; b < out.bins; ++b)
    {
        out.kick[(size_t) b] = shapeKick_[(size_t) b].load(std::memory_order_relaxed);
        out.before[(size_t) b] = shapeBefore_[(size_t) b].load(std::memory_order_relaxed);
        out.after[(size_t) b] = shapeAfter_[(size_t) b].load(std::memory_order_relaxed);
    }
    out.serial = now;
    return true;
}

std::vector<DeviceProcessor::UiGroup> PhaseAlign::uiGroups() const
{
    return {{"Detect", {Threshold, Window, MinCoherence, Monitor}, 2}, {"Align", {ModeParam, Angle, Speed, Crossover}, 2},
            {"Out", {Listen, Output}, 1}};
}
} // namespace sonora::devices
