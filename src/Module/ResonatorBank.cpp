//
//  ResonatorBank.cpp
//

#include "ResonatorBank.hpp"

#include <algorithm>
#include <cmath>

namespace {
constexpr double kLn1000        = 6.907755278982137;
constexpr double kNyquistMargin = 0.98;
constexpr double kMaxPoleRadius = 0.9999995;
constexpr float  kDenormalFloor = 1e-20f;
constexpr float  kPulseWake     = 8.0f;
}

void ResonatorBank::setSampleRate(double sr) {
    if (sr <= 0.0 || sr == mSampleRate) return;
    mSampleRate = sr;
    reset();
    for (int i = 0; i < mCount; ++i) computeCoefficients(i);
}

void ResonatorBank::reset() {
    std::fill_n(mY1, kMaxModes, 0.0f);
    std::fill_n(mY2, kMaxModes, 0.0f);
    std::fill_n(mAwake, kMaxGroups, false);
    mWakeLevel = 0.0f;
    mPeakHold  = 0.0f;
}

int ResonatorBank::awakeGroups() const {
    int k = 0;
    for (int g = 0; g < mPadded / kLanes; ++g) k += mAwake[g] ? 1 : 0;
    return k;
}

void ResonatorBank::computeCoefficients(int i) {
    const Mode& m = mModes[i];
    const double f = (double)m.freq;
    if (f <= 0.0 || f >= 0.5 * mSampleRate * kNyquistMargin) {
        mA1[i] = mA2[i] = mG1[i] = mG2[i] = mL[i] = mR[i] = mAux[i] = 0.0f;
        return;
    }
    const double w = 2.0 * M_PI * f / mSampleRate;
    const double t = std::max(1.0e-4, (double)m.t60);
    const double r = std::min(std::exp(-kLn1000 / (t * mSampleRate)), kMaxPoleRadius);
    const double s = std::sin(w);
    mA1[i]  = (float)(2.0 * r * std::cos(w));
    mA2[i]  = (float)(-r * r);
    mG1[i]  = (float)(s * (double)m.in1);
    mG2[i]  = (float)(s * (double)m.in2);
    mL[i]   = m.outL;
    mR[i]   = m.outR;
    mAux[i] = m.outAux;
}

void ResonatorBank::setModes(const Mode* modes, int count) {
    count = std::max(0, std::min(count, kMaxModes));
    for (int i = 0; i < count; ++i) {
        mModes[i] = modes[i];
        computeCoefficients(i);
    }
    // Modes past the new count (and the lane padding) are silenced: zero coefficients and gains,
    // and zero state so a later, larger count does not resurrect an old ring.
    const int padded = (count + kLanes - 1) / kLanes * kLanes;
    for (int i = count; i < std::max(padded, mPadded); ++i) {
        mA1[i] = mA2[i] = mG1[i] = mG2[i] = mL[i] = mR[i] = mAux[i] = 0.0f;
        mY1[i] = mY2[i] = 0.0f;
    }
    mCount  = count;
    mPadded = padded;
    for (int g = 0; g < padded / kLanes; ++g) {
        float m1 = 0.0f, m2 = 0.0f, su = 0.0f;
        for (int l = 0; l < kLanes; ++l) {
            const int i = g * kLanes + l;
            m1 = std::max(m1, std::fabs(mG1[i]));
            m2 = std::max(m2, std::fabs(mG2[i]));
            const float r2 = -mA2[i];   // pole radius squared
            if (r2 > 0.0f) su = std::max(su, std::fabs(mG2[i]) / std::sqrt(std::max(1e-9f, 1.0f - r2)));
        }
        mGroupG1[g] = m1;
        mGroupG2[g] = m2;
        mGroupSustain[g] = su;
        mAwake[g]   = true;   // new coefficients: let the next check decide
    }
}

void ResonatorBank::applyLoss(float gain) {
    // Scaling both stored samples by the same factor scales the mode's amplitude and leaves its
    // phase alone (the recursion is linear and homogeneous).
    for (int i = 0; i < mPadded; ++i) {
        mY1[i] *= gain;
        mY2[i] *= gain;
    }
}

void ResonatorBank::process(const float* in1, const float* in2, float* outL, float* outR, float* aux, int n,
                            float* hiL, float* hiR) {
    const int groups = mPadded / kLanes;

    // Wake any sleeping group this block's input would drive to an audible level: a stroke (a pulse
    // a few samples long, worth up to kPulseWake samples of its peak) on either input, or steady
    // noise on input 2, which a resonator integrates to about rms * g / sqrt(1 - r^2).
    float peak1 = 0.0f, peak2 = 0.0f, ms2 = 0.0f;
    for (int s = 0; s < n; ++s) {
        if (in1) peak1 = std::max(peak1, std::fabs(in1[s]));
        if (in2) { peak2 = std::max(peak2, std::fabs(in2[s])); ms2 += in2[s] * in2[s]; }
    }
    const float rms2 = (n > 0) ? std::sqrt(ms2 / (float)n) : 0.0f;
    for (int g = 0; g < groups; ++g) {
        if (mAwake[g]) continue;
        const float pulse  = kPulseWake * std::max(mGroupG1[g] * peak1, mGroupG2[g] * peak2);
        const float steady = mGroupSustain[g] * rms2;
        if (std::max(pulse, steady) > 2.0f * mWakeLevel) mAwake[g] = true;   // hysteresis
    }

    // The awake groups, as a list, so the hot loop stays a plain loop over lanes; those below the
    // split come first (nLow of them), so the two output regions are two plain ranges.
    const bool split = hiL && hiR;
    int awake[kMaxGroups];
    int na = 0;
    for (int g = 0; g < groups; ++g) if (mAwake[g] && (!split || g < mSplitGroup)) awake[na++] = g;
    const int nLow = na;
    if (split) for (int g = std::max(0, mSplitGroup); g < groups; ++g) if (mAwake[g]) awake[na++] = g;

    for (int s = 0; s < n; ++s) {
        const float x1 = in1 ? in1[s] : 0.0f;
        const float x2 = in2 ? in2[s] : 0.0f;
        float accL[kLanes] = {}, accR[kLanes] = {}, accA[kLanes] = {};
        float accHL[kLanes] = {}, accHR[kLanes] = {};
        for (int ai = 0; ai < nLow; ++ai) {
            const int base = awake[ai] * kLanes;
            for (int l = 0; l < kLanes; ++l) {
                const int i = base + l;
                const float y = mG1[i] * x1 + mG2[i] * x2 + mA1[i] * mY1[i] + mA2[i] * mY2[i];
                mY2[i] = mY1[i];
                mY1[i] = y;
                accL[l] += y * mL[i];
                accR[l] += y * mR[i];
                accA[l] += y * mAux[i];
            }
        }
        for (int ai = nLow; ai < na; ++ai) {
            const int base = awake[ai] * kLanes;
            for (int l = 0; l < kLanes; ++l) {
                const int i = base + l;
                const float y = mG1[i] * x1 + mG2[i] * x2 + mA1[i] * mY1[i] + mA2[i] * mY2[i];
                mY2[i] = mY1[i];
                mY1[i] = y;
                accHL[l] += y * mL[i];
                accHR[l] += y * mR[i];
                accA[l]  += y * mAux[i];
            }
        }
        float L = 0.0f, R = 0.0f, A = 0.0f, HL = 0.0f, HR = 0.0f;
        for (int l = 0; l < kLanes; ++l) { L += accL[l]; R += accR[l]; A += accA[l]; HL += accHL[l]; HR += accHR[l]; }
        outL[s] = L;
        outR[s] = R;
        if (split) { hiL[s] = HL; hiR[s] = HR; }
        if (aux) aux[s] = A;
    }
    // Every ~256 samples: flush denormals, and put to sleep the groups that have decayed far below
    // the loudest mode. Not every call: callers that run the bank one sample at a time (contact
    // feedback) would otherwise pay for a second full pass per sample.
    mSinceFlush += n;
    if (mSinceFlush >= 256) {
        mSinceFlush = 0;
        float loudest = 0.0f;
        for (int ai = 0; ai < na; ++ai) {
            const int base = awake[ai] * kLanes;
            for (int i = base; i < base + kLanes; ++i) {
                if (std::fabs(mY1[i]) < kDenormalFloor) mY1[i] = 0.0f;
                if (std::fabs(mY2[i]) < kDenormalFloor) mY2[i] = 0.0f;
                loudest = std::max(loudest, std::max(std::fabs(mY1[i]), std::fabs(mY2[i])));
            }
        }
        mPeakHold  = std::max(mPeakHold, loudest);
        mWakeLevel = mSleepRel * mPeakHold;
        if (mSleepRel > 0.0f) {
            for (int ai = 0; ai < na; ++ai) {
                const int base = awake[ai] * kLanes;
                float m = 0.0f;
                for (int i = base; i < base + kLanes; ++i) m = std::max(m, std::max(std::fabs(mY1[i]), std::fabs(mY2[i])));
                if (m < mWakeLevel) {
                    mAwake[awake[ai]] = false;
                    for (int i = base; i < base + kLanes; ++i) mY1[i] = mY2[i] = 0.0f;
                }
            }
        }
    }
}

double ResonatorBank::energy() const {
    double e = 0.0;
    for (int i = 0; i < mCount; ++i) e += (double)mY1[i] * mY1[i] + (double)mY2[i] * mY2[i];
    return e;
}

bool ResonatorBank::isSilent(float threshold) const {
    for (int i = 0; i < mCount; ++i)
        if (std::fabs(mY1[i]) > threshold || std::fabs(mY2[i]) > threshold) return false;
    return true;
}
