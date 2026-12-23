#include "dsp/DelayEngine.h"

#include <algorithm>
#include <cmath>

#include "dsp/TempoSync.h"
#include "dsp/core/Saturation.h"
#include "dsp/modes/BlockReader.h"
#include "dsp/modes/ModeFactory.h"

namespace oe::dsp
{

namespace
{
    constexpr float kLoopClamp = 2.5f;     // last-resort bound inside the loop
    constexpr float kOutputGuard = 1.0e4f; // anything above is treated as a blow-up
    constexpr int kMinBlock = 4;           // shorter runs are not worth the block set-up
    constexpr int kBlock = kControlInterval;

    inline bool isSane (float x) noexcept { return std::abs (x) < kOutputGuard; } // false for NaN / Inf
} // namespace

DelayEngine::DelayEngine()
{
    for (int i = 0; i < kNumModes; ++i)
    {
        bankA[static_cast<std::size_t> (i)] = createMode (static_cast<Mode> (i));
        bankB[static_cast<std::size_t> (i)] = createMode (static_cast<Mode> (i));
    }
    current = bankA[0].get();
}

DelayEngine::~DelayEngine() = default;

void DelayEngine::prepare (double sampleRate)
{
    const auto rateChanged = std::abs (sampleRate - fs) > 1.0e-6;
    fs = sampleRate;

    const auto needed = static_cast<std::size_t> (std::ceil ((kMaxDelaySeconds + kMaxModulationSeconds) * fs)) + 16;
    for (auto& line : lines)
        if (rateChanged || line.size() < needed + 4)
            line.allocate (needed);

    maxReadDelay = std::min (lines[0].maxDelay(), kMaxDelaySeconds * fs + kMaxModulationSeconds * fs);

    for (auto& m : bankA)
        m->prepare (fs);
    for (auto& m : bankB)
        m->prepare (fs);

    loopEq.prepare (fs);
    wetEq.prepare (fs);
    diffusion.prepare (fs, kMaxDelaySeconds + 0.2);
    dc.setup (fs, 5.0);
    limiter.prepare (fs);
    ducker.prepare (fs);

    for (auto* s : { &feedbackS, &dryS, &wetS, &widthS, &driveS, &driveCompS })
        s->setTime (fs, 0.02);
    bypassStep = static_cast<float> (1.0 / (0.03 * fs));

    glideSeconds = -1.0;
    reset();
}

void DelayEngine::clearAudio() noexcept
{
    for (auto& line : lines)
        line.clear();
    for (auto& m : bankA)
        m->reset();
    for (auto& m : bankB)
        m->reset();
    loopEq.reset();
    wetEq.reset();
    dc.reset();
    limiter.reset();
    prevHeads.fill (0.0f);
}

void DelayEngine::reset() noexcept
{
    clearAudio();
    diffusion.reset();
    ducker.reset();
    for (auto& x : timeXfade)
        x.ramp.finish();

    previous = nullptr;
    modeRamp.finish();
    modeMix = 1.0f;
    styleFade = StyleFade::None;
    styleGain = 1.0f;

    controlCountdown = 0;
    needsSnap = true;
    nanDetected = false;
    ++resetCount;
}

IStyle& DelayEngine::styleFor (Style s) noexcept
{
    switch (s)
    {
        case Style::Single:   return singleStyle;
        case Style::Dual:     return dualStyle;
        case Style::Ratio:    return ratioStyle;
        case Style::PingPong: return pingPongStyle;
        case Style::Quad:     return quadStyle;
    }
    return singleStyle;
}

void DelayEngine::switchMode (Mode mode, Era era) noexcept
{
    // A switch while a crossfade is still running completes the old one first.
    previous = needsSnap ? nullptr : current;
    usingBankA = ! usingBankA;
    auto& bank = usingBankA ? bankA : bankB;
    current = bank[static_cast<std::size_t> (mode)].get();
    current->reset();
    contextChanged = true;
    currentMode = mode;
    currentEra = era;

    if (previous != nullptr)
        modeRamp.start (static_cast<int> (kModeCrossfadeSeconds * fs));
    else
        modeRamp.finish();
}

void DelayEngine::updateStylePlan() noexcept
{
    const auto bpm = sanitiseBpm (params.bpm);
    const auto toSamples = [this] (double ms) { return std::max (0.0, ms) * 0.001 * fs; };
    const auto maxMs = kMaxDelaySeconds * 1000.0;

    StyleParams sp;
    sp.delayL = toSamples (std::min (maxMs, effectiveDelayMs (params.delayLMs, params.syncL, bpm)));
    sp.delayR = toSamples (std::min (maxMs, effectiveDelayMs (params.delayRMs, params.syncR, bpm)));
    sp.spread = toSamples (static_cast<double> (std::clamp (params.spreadMs, 0.0f, 100.0f)));
    sp.ratio = static_cast<double> (params.ratio);
    sp.spacing = static_cast<double> (params.spacing);
    sp.taps = params.taps;
    sp.quadFeedback = params.quadFeedback;

    style->plan (sp, plan);
    plan.finish();
    for (int t = 0; t < plan.numTaps; ++t)
    {
        auto& d = plan.delay[static_cast<std::size_t> (t)];
        d = std::clamp (d, 0.0, maxReadDelay);
    }
}

void DelayEngine::applyStylePlan (bool snap) noexcept
{
    const auto useCrossfade = params.digitalTimeCrossfade && current->isDigital();
    for (int t = 0; t < plan.numTaps; ++t)
    {
        const auto ti = static_cast<std::size_t> (t);
        const auto target = plan.delay[ti];

        if (snap)
        {
            tapTime[ti].reset (target);
            timeXfade[ti].from = timeXfade[ti].to = target;
            timeXfade[ti].ramp.finish();
            continue;
        }

        tapTime[ti].setTarget (target);

        if (useCrossfade)
        {
            auto& x = timeXfade[ti];
            if (! x.ramp.isActive() && std::abs (target - x.to) > 0.5)
            {
                x.from = x.to;
                x.to = target;
                x.ramp.start (static_cast<int> (kTimeCrossfadeSeconds * fs));
            }
        }
        else
        {
            timeXfade[ti].from = timeXfade[ti].to = tapTime[ti].getCurrent();
            timeXfade[ti].ramp.finish();
        }
    }

    if (snap)
        mainDelay.reset (plan.mainDelay);
    else
        mainDelay.setTarget (plan.mainDelay);
}

void DelayEngine::updateModeContext() noexcept
{
    // The mode coefficients depend on the parameters and on the gliding delay time only.
    if (! contextChanged && mainDelay.getCurrent() == modeContext.mainDelaySamples)
        return;
    contextChanged = false;

    auto& c = modeContext;
    c.sampleRate = fs;
    c.era = params.era;
    c.age = std::clamp (params.age, 0.0f, 1.0f);
    c.pitchMix = std::clamp (params.pitchMix, 0.0f, 1.0f);
    c.res = std::clamp (params.res, 0.0f, 1.0f);
    c.wow = std::clamp (params.wow, 0.0f, 1.0f);
    c.flutter = std::clamp (params.flutter, 0.0f, 1.0f);
    c.modRateHz = std::clamp (params.modRateHz, 0.01f, 10.0f);
    c.modDepth = std::clamp (params.modDepth, 0.0f, 1.0f);
    c.freqShiftHz = std::clamp (params.freqShiftHz, -1000.0f, 1000.0f);
    c.freqDetuneHz = std::clamp (params.freqDetuneHz, 0.0f, 50.0f);
    c.pitchShiftSt = std::clamp (params.pitchShiftSt, -24.0f, 24.0f);
    c.pitchDetuneCents = std::clamp (params.pitchDetuneCents, 0.0f, 100.0f);
    c.driveDb = std::clamp (params.driveDb, 0.0f, 24.0f);
    c.diffAmount = std::clamp (params.diffAmount, 0.0f, 1.0f);
    c.mainDelaySamples = mainDelay.getCurrent();

    current->update (c);
    if (previous != nullptr)
        previous->update (c);
}

void DelayEngine::updateTargets (bool snap) noexcept
{
    // Diffusion size is relative to the shortest active head delay.
    double reference = 0.0;
    for (int t = 0; t < plan.numTaps; ++t)
    {
        const auto d = plan.delay[static_cast<std::size_t> (t)];
        if (d > 0.0 && (reference <= 0.0 || d < reference))
            reference = d;
    }
    diffusion.setParameters (params.diffAmount, params.diffSize, reference, snap);
    ducker.setAmount (params.duck);

    // Gains (equal-power mix: dry = cos θ, wet = sin θ).
    const auto mixGains = equalPowerGains (params.mix);
    const auto driveDb = std::clamp (params.driveDb, 0.0f, 24.0f);
    const auto set = [snap] (OnePoleSmoother<float>& smoother, float target)
    {
        if (snap)
            smoother.reset (target);
        else
            smoother.setTarget (target);
    };
    set (feedbackS, std::clamp (params.feedback, 0.0f, 2.0f));
    set (dryS, mixGains.dry);
    set (wetS, mixGains.wet);
    set (widthS, std::clamp (params.width, -1.0f, 1.0f));
    set (driveS, dbToGain (driveDb));
    set (driveCompS, dbToGain (-0.5f * driveDb)); // automatic output compensation: -Drive/2 dB
}

void DelayEngine::controlUpdate() noexcept
{
    const auto snap = needsSnap;

    // Mode / era change -> crossfade between banks.
    if (snap || params.mode != currentMode || params.era != currentEra)
        switchMode (params.mode, params.era);

    // Style change -> short dip (15 ms out, switch, 15 ms in), buffers kept.
    if (snap)
    {
        currentStyle = pendingStyle = params.style;
        style = &styleFor (currentStyle);
        styleFade = StyleFade::None;
        styleGain = 1.0f;
    }
    else if (params.style != currentStyle && styleFade == StyleFade::None)
    {
        pendingStyle = params.style;
        styleFade = StyleFade::Out;
        styleRamp.start (static_cast<int> (0.015 * fs));
    }

    const auto glide = current->glideSeconds();
    if (glide != glideSeconds)
    {
        glideSeconds = glide;
        for (auto& t : tapTime)
            t.setTime (fs, glide);
        mainDelay.setTime (fs, glide);
    }

    const auto changed = paramsChanged || snap;
    paramsChanged = false;
    if (changed)
    {
        updateStylePlan();
        contextChanged = true;
    }
    applyStylePlan (snap);
    updateModeContext();

    loopEq.setCutoffs (params.lowCutHz, params.highCutHz, snap);
    wetEq.setCutoffs (params.lowCutHz, params.highCutHz, snap);
    if (changed)
        updateTargets (snap);

    if (snap)
        bypassAmount = bypassTarget ? 1.0f : 0.0f;

    needsSnap = false;
}

// ---------------------------------------------------------------------------
// One sample at a time
// ---------------------------------------------------------------------------
float DelayEngine::readHead (IModeProcessor& m, int tap, double delay) noexcept
{
    const auto ti = static_cast<std::size_t> (tap);
    const auto d = readPosition (delay, m.modulationSamples (plan.layout[ti], delay), m.readOffsetSamples (delay),
                                 m.recordGroupDelaySamples(), m.loopEqInLoop() ? loopEq.groupDelaySamples() : 0.0,
                                 diffusion.compensationSamples(), maxReadDelay);
    return m.readTap (lines[static_cast<std::size_t> (plan.line[ti])].reader(), d, tap);
}

void DelayEngine::processRecordChain (float& l, float& r) noexcept
{
    if (previous != nullptr)
    {
        auto pl = l, pr = r;
        previous->processRecordBlock (&pl, &pr, 1);
        current->processRecordBlock (&l, &r, 1);
        l = pl + modeMix * (l - pl);
        r = pr + modeMix * (r - pr);
    }
    else
    {
        current->processRecordBlock (&l, &r, 1);
    }

    // Diffusion (skipped entirely at 0 %).
    if (diffusion.isActive())
        diffusion.process (l, r);

    finishRecord (&l, &r, 1);
}

/** Last stages of the record path: Loop EQ, DC blocker and safety bound. */
void DelayEngine::finishRecord (float* l, float* r, int n) noexcept
{
    // Loop EQ (in the loop for every mode except Crystal).
    const auto curIn = current->loopEqInLoop();
    const auto prevIn = previous != nullptr ? previous->loopEqInLoop() : curIn;
    const auto useEq = curIn || prevIn;
    const auto wCur = curIn ? 1.0f : 0.0f;
    const auto wPrev = prevIn ? 1.0f : 0.0f;
    const Float2 w (previous != nullptr ? wPrev + modeMix * (wCur - wPrev) : wCur);

    auto eq = loopEq;
    auto blocker = dc;
    for (int i = 0; i < n; ++i)
    {
        Float2 x (l[i], r[i]);
        if (useEq)
            x += w * (toFloat (eq.process (toDouble (x))) - x);
        x = toFloat (blocker.process (toDouble (x)));

        auto yl = x.left(), yr = x.right();
        if (! isSane (yl) || ! isSane (yr))
        {
            nanDetected = true;
            yl = yr = 0.0f;
        }
        l[i] = std::clamp (yl, -kLoopClamp, kLoopClamp);
        r[i] = std::clamp (yr, -kLoopClamp, kLoopClamp);
    }
    loopEq = eq;
    dc = blocker;
}

/** Advances the mode crossfade and the style fade by one sample. */
void DelayEngine::advanceTransitions() noexcept
{
    if (previous != nullptr)
    {
        modeMix = modeRamp.next();
        if (! modeRamp.isActive())
        {
            previous = nullptr;
            modeMix = 1.0f;
        }
    }

    if (styleFade == StyleFade::None)
        return;

    const auto t = styleRamp.next();
    if (styleFade == StyleFade::Out)
    {
        styleGain = 1.0f - t;
        if (! styleRamp.isActive())
        {
            currentStyle = pendingStyle;
            style = &styleFor (currentStyle);
            updateStylePlan();
            applyStylePlan (true);
            paramsChanged = true; // the diffusion reference delay follows at the next control update
            prevHeads.fill (0.0f);
            styleFade = StyleFade::In;
            styleRamp.start (static_cast<int> (0.015 * fs));
        }
    }
    else
    {
        styleGain = t;
        if (! styleRamp.isActive())
        {
            styleFade = StyleFade::None;
            styleGain = 1.0f;
        }
    }
}

void DelayEngine::processSample (float& left, float& right) noexcept
{
    advanceTransitions();

    const auto inL = left, inR = right;
    const auto duckGain = ducker.process (inL, inR);
    const auto fb = feedbackS.next() * ducker.getFeedbackGain();
    const auto drive = driveS.next();

    // --- Record path (write first: a 0 ms delay reads this very sample) --
    auto recL = drive * inL, recR = drive * inR;
    style->recordBlock (&recL, &recR, &prevHeads, &fb, &recL, &recR, 1);
    processRecordChain (recL, recR);
    lines[0].push (recL);
    lines[1].push (recR);

    // --- Read heads --------------------------------------------------
    current->advanceModulation();
    if (previous != nullptr)
        previous->advanceModulation();
    mainDelay.next();

    const auto crossfadesTime = params.digitalTimeCrossfade && current->isDigital();
    IStyle::HeadRow heads {}, previousModeHeads {};
    for (int t = 0; t < plan.numTaps; ++t)
    {
        const auto ti = static_cast<std::size_t> (t);
        const auto glided = tapTime[ti].next();
        auto& xf = timeXfade[ti];

        if (xf.ramp.isActive())
        {
            const auto a = xf.ramp.next();
            const auto read = [&] (IModeProcessor& m)
            {
                const auto va = readHead (m, t, xf.from);
                const auto vb = readHead (m, t, xf.to);
                return va + a * (vb - va);
            };
            heads[ti] = read (*current);
            if (previous != nullptr)
                previousModeHeads[ti] = read (*previous);
            if (! xf.ramp.isActive())
                xf.from = xf.to;
        }
        else
        {
            const auto d = crossfadesTime ? xf.to : glided;
            heads[ti] = readHead (*current, t, d);
            if (previous != nullptr)
                previousModeHeads[ti] = readHead (*previous, t, d);
        }
    }

    current->postRead (heads.data(), plan.numTaps);
    if (previous != nullptr)
    {
        previous->postRead (previousModeHeads.data(), plan.numTaps);
        for (std::size_t t = 0; t < heads.size(); ++t)
            heads[t] = previousModeHeads[t] + modeMix * (heads[t] - previousModeHeads[t]);
    }
    for (auto& h : heads)
        h *= styleGain;

    // --- Wet ---------------------------------------------------------
    float wetL = 0.0f, wetR = 0.0f;
    style->wetBlock (&heads, &wetL, &wetR, 1);

    // Crystal: Low/High Cut on the wet output instead of inside the loop.
    const auto curOut = ! current->loopEqInLoop();
    const auto prevOut = previous != nullptr ? ! previous->loopEqInLoop() : curOut;
    if (curOut || prevOut)
    {
        const auto wCur = curOut ? 1.0f : 0.0f;
        const auto wPrev = prevOut ? 1.0f : 0.0f;
        const auto w = previous != nullptr ? wPrev + modeMix * (wCur - wPrev) : wCur;
        const Float2 x (wetL, wetR);
        const auto y = x + Float2 (w) * (toFloat (wetEq.process (toDouble (x))) - x);
        wetL = y.left();
        wetR = y.right();
    }

    mixOutput (&left, &right, &wetL, &wetR, &duckGain, 1);
    prevHeads = heads;
}

/** Drive compensation, duck, safety limiter, Width, Mix and bypass. */
void DelayEngine::mixOutput (float* left, float* right, const float* wetL, const float* wetR, const float* duckGain, int n) noexcept
{
    float driveComp[kBlock], width[kBlock], dryGain[kBlock], wetGain[kBlock];
    driveCompS.fill (driveComp, n);
    widthS.fill (width, n);
    dryS.fill (dryGain, n);
    wetS.fill (wetGain, n);

    auto lim = limiter;
    auto energy = wetEnergy;
    for (int i = 0; i < n; ++i)
    {
        const auto wet = lim.process (Float2 (wetL[i], wetR[i]) * Float2 (driveComp[i] * duckGain[i]));
        const auto limL = wet.left(), limR = wet.right();

        const auto w = width[i];
        const auto a = 0.5f * (1.0f + w);
        const auto b = 0.5f * (1.0f - w);
        const auto outWetL = a * limL + b * limR;
        const auto outWetR = b * limL + a * limR;
        const auto el = static_cast<double> (outWetL);
        const auto er = static_cast<double> (outWetR);
        energy += 0.5 * (el * el + er * er);

        bypassAmount = bypassTarget ? std::min (1.0f, bypassAmount + bypassStep)
                                    : std::max (0.0f, bypassAmount - bypassStep);
        const auto byp = bypassAmount;
        const auto dryG = dryGain[i];
        const auto wetG = wetGain[i] * (1.0f - byp);
        const auto dryMix = dryG + byp * (1.0f - dryG);

        const auto inL = left[i], inR = right[i];
        auto outL = dryMix * inL + wetG * outWetL;
        auto outR = dryMix * inR + wetG * outWetR;
        if (! isSane (outL) || ! isSane (outR))
        {
            nanDetected = true;
            outL = inL;
            outR = inR;
        }
        left[i] = outL;
        right[i] = outR;
    }
    limiter = lim;
    wetEnergy = energy;
}

// ---------------------------------------------------------------------------
// Whole stages at a time
// ---------------------------------------------------------------------------

/** Number of samples (0 = use the sample path) that can be processed stage by
    stage: the heads must only read audio recorded before the block. */
int DelayEngine::steadyBlockLength (int available) const noexcept
{
    const auto n = std::min (available, kBlock);
    if (n < kMinBlock || ! blockProcessing || previous != nullptr || styleFade != StyleFade::None
        || params.digitalTimeCrossfade || ! diffusion.isSteady())
        return 0;
    for (int t = 0; t < plan.numTaps; ++t)
        if (timeXfade[static_cast<std::size_t> (t)].ramp.isActive())
            return 0;

    // Upper bound of everything that moves the read point towards the write head.
    const auto compensation = current->recordGroupDelaySamples()
                            + (current->loopEqInLoop() ? loopEq.groupDelaySamples() : 0.0)
                            + (diffusion.isActive() ? diffusion.maxCompensationSamples() : diffusion.compensationSamples());
    double shortest[kMaxTaps] {};
    auto shortestDelay = maxReadDelay;
    for (int t = 0; t < plan.numTaps; ++t)
    {
        const auto d = tapTime[static_cast<std::size_t> (t)].lowerBound();
        shortest[t] = d - compensation;
        shortestDelay = std::min (shortestDelay, d);
    }
    return current->canReadBlock (shortest, shortestDelay, plan.numTaps, n) ? n : 0;
}

void DelayEngine::processSteadyBlock (float* left, float* right, int n) noexcept
{
    // --- Control signals ---------------------------------------------
    float duckGain[kBlock], fb[kBlock], drive[kBlock], recL[kBlock], recR[kBlock];
    feedbackS.fill (fb, n);
    driveS.fill (drive, n);
    for (int i = 0; i < n; ++i)
    {
        duckGain[i] = ducker.process (left[i], right[i]);
        fb[i] *= ducker.getFeedbackGain();
        recL[i] = drive[i] * left[i];
        recR[i] = drive[i] * right[i];
    }

    // --- Read heads (they only see audio recorded before this block) --
    std::array<IStyle::HeadRow, kBlock + 1> rows; // rows[0] = sample before the block
    rows[0] = prevHeads;

    ReadBlock block;
    block.lines = &lines;
    block.plan = &plan;
    block.n = n;
    block.maxReadDelay = maxReadDelay;
    block.loopEqDelay = current->loopEqInLoop() ? loopEq.groupDelaySamples() : 0.0;
    block.heads = rows.data() + 1;
    double unusedMain[kBlock];
    mainDelay.fill (unusedMain, n);
    for (int t = 0; t < plan.numTaps; ++t)
        tapTime[static_cast<std::size_t> (t)].fill (block.tapDelay[t], n);
    const auto diffusing = diffusion.isActive();
    if (diffusing)
        diffusion.advanceBlock (block.diffusionDelay, n);
    else
        std::fill_n (block.diffusionDelay, n, diffusion.compensationSamples());
    current->readBlock (block);

    // --- Record path ---------------------------------------------------
    style->recordBlock (recL, recR, rows.data(), fb, recL, recR, n);
    current->processRecordBlock (recL, recR, n);
    if (diffusing)
        diffusion.processBlock (recL, recR, n);
    finishRecord (recL, recR, n);
    lines[0].pushBlock (recL, n);
    lines[1].pushBlock (recR, n);

    // --- Wet -----------------------------------------------------------
    float wetL[kBlock], wetR[kBlock];
    style->wetBlock (rows.data() + 1, wetL, wetR, n);
    if (! current->loopEqInLoop()) // Crystal: Low/High Cut on the wet output instead of inside the loop
        for (int i = 0; i < n; ++i)
        {
            const Float2 x (wetL[i], wetR[i]);
            const auto y = x + (toFloat (wetEq.process (toDouble (x))) - x);
            wetL[i] = y.left();
            wetR[i] = y.right();
        }

    mixOutput (left, right, wetL, wetR, duckGain, n);
    prevHeads = rows[static_cast<std::size_t> (n)];
}

void DelayEngine::process (float* left, float* right, int numSamples) noexcept
{
    if (numSamples <= 0 || left == nullptr || right == nullptr || ! isPrepared())
        return;

    // Fully bypassed: the dry signal passes untouched.
    if (fullyBypassed)
    {
        if (bypassTarget)
            return;
        fullyBypassed = false;
        needsSnap = true;
        controlCountdown = 0;
    }

    wetEnergy = 0.0;
    for (int i = 0; i < numSamples;)
    {
        if (controlCountdown <= 0)
        {
            controlUpdate();
            controlCountdown = kControlInterval;
        }

        const auto run = std::min (controlCountdown, numSamples - i);
        controlCountdown -= run;
        const auto end = i + run;

        if (const auto n = steadyBlockLength (run); n > 0)
        {
            processSteadyBlock (left + i, right + i, n);
            i += n;
        }
        for (; i < end; ++i)
            processSample (left[i], right[i]);
    }

    lastWetRms = static_cast<float> (std::sqrt (wetEnergy / static_cast<double> (numSamples)));

    if (nanDetected)
        reset(); // NaN / Inf anywhere: restart the engine from silence

    if (bypassTarget && bypassAmount >= 1.0f)
    {
        fullyBypassed = true;
        clearAudio(); // no stale echo comes back when the bypass is released
        diffusion.clearBuffers();
    }
}

double DelayEngine::getTapDelaySamples (int tap) const noexcept
{
    if (tap < 0 || tap >= kMaxTaps)
        return 0.0;
    return tapTime[static_cast<std::size_t> (tap)].getCurrent();
}

int DelayEngine::getQuantizerBits() const noexcept
{
    return current != nullptr ? current->quantizerBits() : -1;
}

Mode DelayEngine::getActiveMode() const noexcept
{
    return currentMode;
}

double DelayEngine::estimateTailSeconds (const EngineParams& p) noexcept
{
    constexpr double kMaxTail = 60.0;
    const auto bpm = sanitiseBpm (p.bpm);
    const auto dL = effectiveDelayMs (p.delayLMs, p.syncL, bpm);
    const auto dR = effectiveDelayMs (p.delayRMs, p.syncR, bpm);
    auto longest = std::max (dL, (p.style == Style::Dual || p.style == Style::PingPong) ? dR : 0.0);
    if (p.style == Style::Single)
        longest += static_cast<double> (p.spreadMs);
    if (p.style == Style::PingPong)
        longest = dL + dR;
    longest = std::min (longest, kMaxDelaySeconds * 1000.0) * 0.001;

    const auto fb = static_cast<double> (std::clamp (p.feedback, 0.0f, 2.0f));
    if (fb >= 0.995)
        return kMaxTail;

    double tail = longest;
    if (fb > 1.0e-3)
        tail += longest * std::log (1.0e-5) / std::log (fb); // repeats until -100 dB

    // Diffusion turns the echoes into a reverb-like decay of its own.
    tail += static_cast<double> (p.diffAmount) * (1.0 + 8.0 * static_cast<double> (p.diffSize));
    if (p.mode == Mode::PitchReverse)
        tail += 2.0 * longest;

    return std::clamp (tail + 0.1, 0.1, kMaxTail);
}

} // namespace oe::dsp
