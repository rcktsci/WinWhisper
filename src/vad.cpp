#include "vad.h"

#include <algorithm>
#include <cmath>

namespace {

double FrameRms(const int16_t* pcm, size_t count)
{
    if (count == 0)
        return 0.0;
    double acc = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const double v = pcm[i] / 32768.0;
        acc += v * v;
    }
    return std::sqrt(acc / static_cast<double>(count));
}

double FrameZcr(const int16_t* pcm, size_t count)
{
    if (count < 2)
        return 0.0;
    size_t crossings = 0;
    for (size_t i = 1; i < count; ++i) {
        if ((pcm[i - 1] >= 0) != (pcm[i] >= 0))
            ++crossings;
    }
    return static_cast<double>(crossings) / static_cast<double>(count - 1);
}

size_t MsToSamples(double ms, int rate)
{
    const double n = ms * rate / 1000.0;
    return n > 0 ? static_cast<size_t>(n + 0.5) : 1;
}

}  // namespace

void Vad::Configure(const VadConfig& cfg)
{
    cfg_ = cfg;
    SetSampleRate(sampleRate_);
}

void Vad::SetSampleRate(int rate)
{
    if (rate <= 0)
        return;
    sampleRate_ = rate;
    frameSamples_ = MsToSamples(cfg_.frameMs, rate);
    prerollSamples_ = MsToSamples(cfg_.prerollMs, rate);
    silenceSamples_ = MsToSamples(cfg_.silenceMs, rate);
    minSpeechSamples_ = MsToSamples(cfg_.minSpeechMs, rate);
    maxSegmentSamples_ = MsToSamples(cfg_.maxSegmentMs, rate);
    warmupTotal_ = MsToSamples(cfg_.warmupMs, rate);

    carry_.assign(frameSamples_, 0);
    prevFrame_.assign(frameSamples_, 0);
    periodScratch_.assign(frameSamples_ * 2, 0.0);
    carryFill_ = 0;
    prevFrameCount_ = 0;
    {
        const double w0 = 2.0 * 3.14159265358979 * 50.0 / static_cast<double>(rate);
        const double alpha = std::sin(w0) / (2.0 * 4.0);  // Q = 4, ~12 Hz wide
        const double c = std::cos(w0);
        const double a0 = 1.0 + alpha;
        notchB0_ = 1.0 / a0;
        notchB1_ = -2.0 * c / a0;
        notchB2_ = 1.0 / a0;
        notchA1_ = -2.0 * c / a0;
        notchA2_ = (1.0 - alpha) / a0;
        notchX1_ = notchX2_ = notchY1_ = notchY2_ = 0.0;
    }
    {
        // 2nd-order Butterworth high-pass at 80 Hz: removes remaining low
        // rumble/breath while keeping the voice band (harmonics > 150 Hz).
        const double w0 = 2.0 * 3.14159265358979 * 80.0 / static_cast<double>(rate);
        const double c = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * 0.7071067811865476);
        const double a0 = 1.0 + alpha;
        hpB0_ = (1.0 + c) / 2.0 / a0;
        hpB1_ = -(1.0 + c) / a0;
        hpB2_ = hpB0_;
        hpA1_ = -2.0 * c / a0;
        hpA2_ = (1.0 - alpha) / a0;
        hpX1_ = hpX2_ = hpY1_ = hpY2_ = 0.0;
    }
    pending_.reserve(std::max(pending_.capacity(), prerollSamples_ * 4));
}

void Vad::SetSegmentSink(SegmentSink sink)
{
    sink_ = std::move(sink);
}

void Vad::Reset()
{
    pending_.clear();
    speechStart_ = 0;
    speechSamples_ = 0;
    silenceRun_ = 0;
    lastConfirmedSpeechEnd_ = 0;
    trailingTailSamples_ = 0;
    trailingTailClosed_ = false;
    inSpeech_ = false;
    onsetFrames_ = 0;
    loudRunFrames_ = 0;
    loudRunSamples_ = 0;
    unvoicedRunSamples_ = 0;
    carryFill_ = 0;
    prevFrameCount_ = 0;
    notchX1_ = notchX2_ = notchY1_ = notchY2_ = 0.0;
    hpX1_ = hpX2_ = hpY1_ = hpY2_ = 0.0;
    warmupSamples_ = warmupTotal_;
    // Start at the bottom and let the tracker climb when the room turns out
    // to be noisy. Starting at absFloorRms put the initial gate twice as high
    // as the steady-state one in a quiet room, so a soft first phrase could
    // fail to open at all.
    noiseFloor_ = cfg_.absFloorRms * 0.5;
    level_ = 0.0f;
    peakRms_ = 0.0;
}

void Vad::UpdateNoiseFloor(double rms, bool periodic, bool inSpeech, double startGate)
{
    // Track the room all the time. Down fast towards a quieter frame; creep up
    // slowly for frames already close to the floor. A periodic frame is voice
    // (or a sound that may open an utterance) and must not raise the floor:
    // otherwise a quiet speaker who stays below the gate lifts the gate toward
    // their own voice until only a shout gets through.
    // Aperiodic sound (fan, hiss, breath, mains hum) is not voice, though, and
    // must raise the floor - otherwise a room that got noisier leaves the
    // gates below ambient noise and pauses never close, while steady noise
    // keeps reopening phantom utterances. During an utterance only aperiodic
    // frames quieter than startGate (i.e. the pause itself) may raise it.
    // The relative cap keeps a single loud blip from jumping the floor.
    if (rms < noiseFloor_) {
        noiseFloor_ = noiseFloor_ * 0.80 + rms * 0.20;
    } else if (rms < noiseFloor_ * 1.5) {
        noiseFloor_ = noiseFloor_ * 0.995 + rms * 0.005;
    } else if (!periodic && (!inSpeech || rms < startGate)) {
        const double rate = inSpeech ? 0.10 : 0.02;
        const double capRate = inSpeech ? 0.10 : 0.05;
        double step = (rms - noiseFloor_) * rate;
        const double cap = noiseFloor_ * capRate;
        if (step > cap)
            step = cap;
        noiseFloor_ += step;
    }
    noiseFloor_ = std::max(noiseFloor_, cfg_.absFloorRms * 0.5);
}

// Normalised autocorrelation peak over speech pitch lags on the previous +
// current frame. Used ONLY to decide whether a low-ZCR frame inside an open
// utterance is voice or low-frequency aperiodic noise (fan/breath through
// cotton): onset stays purely energy/ZCR so quiet words still open. After the
// 50 Hz notch + 80 Hz high-pass the mains harmonics are gone.
double Vad::FramePeriodicity(const int16_t* samples, size_t count)
{
    const size_t total = prevFrameCount_ + count;
    double sum = 0.0;
    for (size_t i = 0; i < prevFrameCount_; ++i) {
        const double v = prevFrame_[i] / 32768.0;
        periodScratch_[i] = v;
        sum += v;
    }
    for (size_t i = 0; i < count; ++i) {
        const double v = samples[i] / 32768.0;
        periodScratch_[prevFrameCount_ + i] = v;
        sum += v;
    }
    if (prevFrame_.size() < count)
        prevFrame_.resize(count, 0);
    std::copy(samples, samples + count, prevFrame_.begin());
    prevFrameCount_ = count;

    if (total < 64 || total > periodScratch_.size())
        return 0.0;
    const double mean = sum / static_cast<double>(total);
    double energy = 0.0;
    const double hpCoeff = std::exp(-2.0 * 3.14159265358979 * 60.0 /
                                    static_cast<double>(sampleRate_ > 0 ? sampleRate_ : 16000));
    double hpPrev = periodScratch_[0] - mean;
    double hpState = 0.0;
    for (size_t i = 0; i < total; ++i) {
        const double x = periodScratch_[i] - mean;
        hpState = hpCoeff * (hpState + x - hpPrev);
        hpPrev = x;
        periodScratch_[i] = hpState;
        energy += hpState * hpState;
    }
    if (energy <= 1e-12)
        return 0.0;

    int lo = sampleRate_ / 450;
    if (lo < 2)
        lo = 2;
    int hi = sampleRate_ / 70;
    const int maxLag = static_cast<int>(total) - 32;
    if (hi > maxLag)
        hi = maxLag;
    double best = 0.0;
    for (int lag = lo; lag <= hi; ++lag) {
        double num = 0.0;
        double e0 = 0.0;
        double e1 = 0.0;
        const size_t n = total - static_cast<size_t>(lag);
        for (size_t i = 0; i < n; ++i) {
            const double a = periodScratch_[i];
            const double b = periodScratch_[i + lag];
            num += a * b;
            e0 += a * a;
            e1 += b * b;
        }
        if (e0 > 1e-12 && e1 > 1e-12) {
            const double r = num / std::sqrt(e0 * e1);
            if (r > best)
                best = r;
        }
    }
    return best;
}

void Vad::TrimPreRoll()
{
    if (inSpeech_)
        return;
    if (pending_.size() > prerollSamples_)
        pending_.erase(pending_.begin(),
                       pending_.begin() + static_cast<ptrdiff_t>(pending_.size() - prerollSamples_));
}

void Vad::Emit(std::vector<int16_t>&& segment)
{
    if (segment.empty() || !sink_)
        return;
    sink_(std::move(segment));
}

void Vad::CloseSegment(size_t keepFromTail)
{
    const size_t total = pending_.size();

    // Drop the pause after the utterance, but keep a short unvoiced tail
    // (the "СЃ"/"С€"/"С„" at the end of a quiet word) that sat right after the
    // last confirmed speech frame.
    size_t cut = lastConfirmedSpeechEnd_ + trailingTailSamples_;
    if (cut > total)
        cut = total;

    if (speechSamples_ >= minSpeechSamples_ && cut > 0) {
        std::vector<int16_t> segment;
        segment.reserve(cut - speechStart_);
        segment.assign(pending_.begin() + static_cast<ptrdiff_t>(speechStart_),
                       pending_.begin() + static_cast<ptrdiff_t>(cut));
        Emit(std::move(segment));
    }

    // Keep a little of the tail as the next utterance's pre-roll.
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<ptrdiff_t>(cut));
    if (keepFromTail > 0 && pending_.size() > keepFromTail)
        pending_.erase(pending_.begin(),
                       pending_.begin() + static_cast<ptrdiff_t>(pending_.size() - keepFromTail));

    speechStart_ = 0;
    speechSamples_ = 0;
    silenceRun_ = 0;
    lastConfirmedSpeechEnd_ = 0;
    trailingTailSamples_ = 0;
    trailingTailClosed_ = false;
    inSpeech_ = false;
    loudRunFrames_ = 0;
    loudRunSamples_ = 0;
    unvoicedRunSamples_ = 0;
}

void Vad::Process(const int16_t* samples, size_t count)
{
    // Filter the stream once here and buffer into fixed 20 ms frames. Callers
    // feed arbitrary WASAPI/resampler block sizes (~10 ms); without this the
    // detector's frame was 10 ms instead of the configured 20 ms, and debounce
    // / confirmation windows silently halved.
    for (size_t i = 0; i < count; ++i) {
        const double x = samples[i] / 32768.0;
        const double n = notchB0_ * x + notchB1_ * notchX1_ + notchB2_ * notchX2_ -
                         notchA1_ * notchY1_ - notchA2_ * notchY2_;
        notchX2_ = notchX1_;
        notchX1_ = x;
        notchY2_ = notchY1_;
        notchY1_ = n;
        const double h = hpB0_ * n + hpB1_ * hpX1_ + hpB2_ * hpX2_ -
                         hpA1_ * hpY1_ - hpA2_ * hpY2_;
        hpX2_ = hpX1_;
        hpX1_ = n;
        hpY2_ = hpY1_;
        hpY1_ = h;
        const long scaled = std::lround(std::max(-32768.0, std::min(32767.0, h * 32768.0)));
        carry_[carryFill_++] = static_cast<int16_t>(scaled);
        if (carryFill_ >= frameSamples_) {
            carryFill_ = 0;
            ProcessFrame(carry_.data(), frameSamples_);
        }
    }
}

void Vad::ProcessFrame(const int16_t* samples, size_t count)
{
    const double rms = FrameRms(samples, count);
    const double zcr = FrameZcr(samples, count);
    const double periodic = FramePeriodicity(samples, count);
    const bool voiced = zcr <= cfg_.maxZcr;
    peakRms_ = std::max(peakRms_, rms);

    // --- UI meter: fast attack, slow release, so the ring looks alive --------
    const float target = static_cast<float>(std::min(1.0, std::pow(rms / 0.09, 0.55)));
    const float k = target > level_ ? 0.55f : 0.12f;
    level_ += (target - level_) * k;

    if (!inSpeech_) {
        pending_.insert(pending_.end(), samples, samples + count);
        TrimPreRoll();
        UpdateNoiseFloor(rms, periodic >= 0.50, false, 0.0);

        // Right after the stream opens the buffers contain the device's pop.
        // Do not let it open an utterance and do not let it seed the floor:
        // the audio still lands in the pre-roll, so nothing spoken this early
        // is thrown away. Starting speech at once (push-to-talk) must not lift
        // the floor to the voice level either; the tracker above adapts to
        // real background on its own.
        if (warmupSamples_ > 0) {
            warmupSamples_ = warmupSamples_ > count ? warmupSamples_ - count : 0;
            onsetFrames_ = 0;
            return;
        }

        const double startGate = std::max(noiseFloor_ * cfg_.startRatio, cfg_.absFloorRms);

        // Loud clicks/fricatives bypass the zero-crossing gate so a
        // fricative-initial word is not lost to a single unlucky frame, but
        // only up to a little beyond the voiced limit: broadband noise jumps
        // further (ZCR near 0.5) and must be left to raise the floor instead
        // of opening a phantom utterance. Two fixed 20 ms frames (40 ms) are
        // needed; quiet voiced vowels sit at 0.002-0.005 RMS after filtering.
        const bool aboveGate = rms > startGate;
        const bool loudUnvoiced = zcr <= cfg_.maxZcr * 1.25 && rms > startGate * 2.5;
        onsetFrames_ = (aboveGate && (voiced || loudUnvoiced)) ? onsetFrames_ + 1 : 0;
        if (onsetFrames_ >= 2) {
            inSpeech_ = true;
            speechSamples_ = 0;
            silenceRun_ = 0;
            onsetFrames_ = 0;
            loudRunFrames_ = 0;
            loudRunSamples_ = 0;
            unvoicedRunSamples_ = 0;
            speechStart_ = pending_.size() > prerollSamples_
                              ? pending_.size() - prerollSamples_
                              : 0;
            lastConfirmedSpeechEnd_ = pending_.size();
            trailingTailSamples_ = 0;
            trailingTailClosed_ = false;
            speechSamples_ += count;
        }
        return;
    }

    // --- inside an utterance ------------------------------------------------
    // Periodic frames (voiced vowels) continue speech. Aperiodic ones - even
    // with a low ZCR, like fan noise or breath through cotton - only do so for
    // ~300 ms: that keeps short unvoiced consonants (sibilants, /s/, /sh/)
    // inside the phrase, while continuous background noise stops extending it
    // and lets the pause close. Without the cap a quiet room (floor 0.0005)
    // let breath-level noise hold the phrase open forever.
    pending_.insert(pending_.end(), samples, samples + count);

    const double startGate = std::max(noiseFloor_ * cfg_.startRatio, cfg_.absFloorRms);
    const double stopGate = std::max(noiseFloor_ * cfg_.stopRatio, cfg_.absFloorRms * 0.8);
    bool speechLike = false;
    bool aperiodicCapped = false;
    if (rms > stopGate) {
        if (periodic >= 0.50) {
            unvoicedRunSamples_ = 0;
            speechLike = true;
        } else {
            const size_t maxAperiodic = MsToSamples(300.0, sampleRate_);
            if (unvoicedRunSamples_ + count <= maxAperiodic) {
                unvoicedRunSamples_ += count;
                speechLike = true;
            } else {
                unvoicedRunSamples_ = maxAperiodic;
                aperiodicCapped = true;
            }
        }
    } else {
        unvoicedRunSamples_ = 0;
    }
    // Once an aperiodic run is capped we have decided it is background noise,
    // not voice: let the floor climb towards it (even while nominally inside
    // the phrase) so the gates rise, the phrase closes and steady fan/breath
    // noise cannot keep reopening phantom utterances every second.
    if (aperiodicCapped)
        UpdateNoiseFloor(rms, false, true, 1e9);
    else
        UpdateNoiseFloor(rms, periodic >= 0.50, true, startGate);
    constexpr int kConfirmLoudFrames = 3;   // ~60 ms of speech cancels the pause
    if (speechLike) {
        ++loudRunFrames_;
        loudRunSamples_ += count;
        if (loudRunFrames_ == kConfirmLoudFrames) {
            speechSamples_ += loudRunSamples_;
            loudRunSamples_ = 0;
            silenceRun_ = 0;
            lastConfirmedSpeechEnd_ = pending_.size();
            trailingTailSamples_ = 0;
            trailingTailClosed_ = false;
        } else if (loudRunFrames_ > kConfirmLoudFrames) {
            speechSamples_ += count;
            loudRunSamples_ = 0;
            silenceRun_ = 0;
            lastConfirmedSpeechEnd_ = pending_.size();
            trailingTailSamples_ = 0;
            trailingTailClosed_ = false;
        }
        // A run shorter than kConfirmLoudFrames is a blip: it is not speech
        // and must not interrupt the pause. It is counted as silence when the
        // run ends below.
    } else {
        if (loudRunFrames_ > 0 && loudRunFrames_ < kConfirmLoudFrames)
            silenceRun_ += loudRunSamples_;
        loudRunFrames_ = 0;
        loudRunSamples_ = 0;
        silenceRun_ += count;

        // Remember at most ~200 ms of above-gate unvoiced tail right after the
        // last confirmed speech frame (the final "СЃ"/"С€"/"С„" of a word). Once a
        // frame falls below stopGate the consonant is over; later pause noise
        // does not extend the tail.
        if (!trailingTailClosed_) {
            if (rms > stopGate) {
                const size_t maxTail = MsToSamples(200.0, sampleRate_);
                trailingTailSamples_ =
                    std::min(maxTail, trailingTailSamples_ + count);
            } else {
                trailingTailClosed_ = true;
            }
        }
    }

    const size_t utteranceLength = pending_.size() - speechStart_;

    if (silenceRun_ >= silenceSamples_) {
        CloseSegment(prerollSamples_);
        return;
    }

    if (utteranceLength >= maxSegmentSamples_) {
        // Whisper only looks at 30 s anyway; cut at a frame boundary and keep
        // going so a long monologue arrives as several ordered chunks.
        const size_t cut = pending_.size();
        if (speechSamples_ >= minSpeechSamples_) {
            std::vector<int16_t> segment(pending_.begin() + static_cast<ptrdiff_t>(speechStart_),
                                         pending_.begin() + static_cast<ptrdiff_t>(cut));
            Emit(std::move(segment));
        }
        const size_t keep = std::min(cut, prerollSamples_);
        pending_.assign(pending_.end() - static_cast<ptrdiff_t>(keep), pending_.end());
        // The kept tail is context for the next chunk, not text to emit again:
        // starting after it avoids duplicating the words at the cut.
        speechStart_ = keep;
        speechSamples_ = 0;
        silenceRun_ = 0;
        lastConfirmedSpeechEnd_ = keep;
        trailingTailSamples_ = 0;
        trailingTailClosed_ = false;
        loudRunFrames_ = 0;
        loudRunSamples_ = 0;
        unvoicedRunSamples_ = 0;
    }
}

void Vad::Flush()
{
    if (inSpeech_) {
        CloseSegment(0);
    } else {
        pending_.clear();
        speechStart_ = 0;
        speechSamples_ = 0;
        silenceRun_ = 0;
    }
    level_ = 0.0f;
}
