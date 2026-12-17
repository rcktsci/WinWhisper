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

    frame_.resize(frameSamples_);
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
    inSpeech_ = false;
    onsetFrames_ = 0;
    loudRunFrames_ = 0;
    loudRunSamples_ = 0;
    warmupSamples_ = warmupTotal_;
    // Start at the bottom and let the tracker climb when the room turns out
    // to be noisy. Starting at absFloorRms put the initial gate twice as high
    // as the steady-state one in a quiet room, so a soft first phrase could
    // fail to open at all.
    noiseFloor_ = cfg_.absFloorRms * 0.5;
    level_ = 0.0f;
    peakRms_ = 0.0;
}

void Vad::UpdateNoiseFloor(double rms, double zcr, bool inSpeech, double startGate)
{
    // Track the room all the time. Down fast towards a quieter frame; creep up
    // slowly for frames already close to the floor. Louder voiced frames are
    // speech (or a sound that may open one) and must not raise the floor:
    // otherwise a quiet speaker who stays below the gate lifts the gate toward
    // their own voice until only a shout gets through.
    // Broadband noise (high zero-crossing rate: fan, hiss, street) is not
    // voice, though, and must raise the floor - otherwise a room that got
    // noisier leaves stopGate below ambient noise, so pauses never close.
    // During an utterance only broadband frames quieter than startGate (i.e.
    // the pause itself) may raise the floor; loud sibilants stay out. The
    // relative cap keeps a single loud blip from jumping the floor.
    if (rms < noiseFloor_) {
        noiseFloor_ = noiseFloor_ * 0.80 + rms * 0.20;
    } else if (rms < noiseFloor_ * 1.5) {
        noiseFloor_ = noiseFloor_ * 0.995 + rms * 0.005;
    } else if (zcr > cfg_.maxZcr && (!inSpeech || rms < startGate)) {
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

    // Everything after the last confirmed speech frame is room tone: drop it.
    size_t cut = total - std::min(silenceRun_, total);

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
    inSpeech_ = false;
    loudRunFrames_ = 0;
    loudRunSamples_ = 0;
}

void Vad::Process(const int16_t* samples, size_t count)
{
    size_t offset = 0;
    while (offset < count) {
        const size_t take = std::min(count - offset, frameSamples_);
        std::copy(samples + offset, samples + offset + take, frame_.begin());
        ProcessFrame(frame_.data(), take);
        offset += take;
    }
}

void Vad::ProcessFrame(const int16_t* samples, size_t count)
{
    const double rms = FrameRms(samples, count);
    const double zcr = FrameZcr(samples, count);
    peakRms_ = std::max(peakRms_, rms);

    // --- UI meter: fast attack, slow release, so the ring looks alive --------
    const float target = static_cast<float>(std::min(1.0, std::pow(rms / 0.09, 0.55)));
    const float k = target > level_ ? 0.55f : 0.12f;
    level_ += (target - level_) * k;

    if (!inSpeech_) {
        pending_.insert(pending_.end(), samples, samples + count);
        TrimPreRoll();
        UpdateNoiseFloor(rms, zcr, false, 0.0);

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
        // of opening a phantom utterance. Two frames in a row are needed so a
        // lone noise spike cannot open one either.
        const bool aboveGate = rms > startGate;
        const bool voiced = zcr <= cfg_.maxZcr;
        const bool loudUnvoiced = zcr <= cfg_.maxZcr * 1.25 && rms > startGate * 2.5;
        onsetFrames_ = (aboveGate && (voiced || loudUnvoiced)) ? onsetFrames_ + 1 : 0;
        if (onsetFrames_ >= 2) {
            inSpeech_ = true;
            speechSamples_ = 0;
            silenceRun_ = 0;
            onsetFrames_ = 0;
            loudRunFrames_ = 0;
            loudRunSamples_ = 0;
            speechStart_ = pending_.size() > prerollSamples_
                              ? pending_.size() - prerollSamples_
                              : 0;
            speechSamples_ += count;
        }
        return;
    }

    // --- inside an utterance ------------------------------------------------
    // Voiced frames do not raise the floor, so a voice can never lift its own
    // gate. Ambient broadband noise in the pause still does, so stopGate keeps
    // up with the room; blips shorter than kConfirmLoudFrames are ignored.
    pending_.insert(pending_.end(), samples, samples + count);

    const double startGate = std::max(noiseFloor_ * cfg_.startRatio, cfg_.absFloorRms);
    UpdateNoiseFloor(rms, zcr, true, startGate);
    const double stopGate = std::max(noiseFloor_ * cfg_.stopRatio, cfg_.absFloorRms * 0.8);
    // Continuation has to look like voice, not merely be louder than the
    // stop gate. Breathing, cotton rustle and other broadband room noise can
    // easily stay above stopGate for a whole pause while a quiet room holds
    // the floor at 0.002; counting that as speech kept the utterance open
    // until the 20 s maxSegment cut. Only voiced frames (or really loud
    // unvoiced ones) may cancel a pause.
    const bool speechLike = rms > stopGate && (zcr <= cfg_.maxZcr || rms > startGate * 4.0);
    constexpr int kConfirmLoudFrames = 3;   // ~60 ms of loud frames means speech resumed
    if (speechLike) {
        ++loudRunFrames_;
        loudRunSamples_ += count;
        if (loudRunFrames_ == kConfirmLoudFrames) {
            speechSamples_ += loudRunSamples_;
            loudRunSamples_ = 0;
            silenceRun_ = 0;
        } else if (loudRunFrames_ > kConfirmLoudFrames) {
            speechSamples_ += count;
            loudRunSamples_ = 0;
            silenceRun_ = 0;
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
        speechStart_ = 0;
        speechSamples_ = 0;
        silenceRun_ = 0;
        loudRunFrames_ = 0;
        loudRunSamples_ = 0;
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