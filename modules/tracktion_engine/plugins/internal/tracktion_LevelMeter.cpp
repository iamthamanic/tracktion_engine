/*
    ,--.                     ,--.     ,--.  ,--.
  ,-'  '-.,--.--.,--,--.,---.|  |,-.,-'  '-.`--' ,---. ,--,--,      Copyright 2024
  '-.  .-'|  .--' ,-.  | .--'|     /'-.  .-',--.| .-. ||      \   Tracktion Software
    |  |  |  |  \ '-'  \ `--.|  \  \  |  |  |  |' '-' '|  ||  |       Corporation
    `---' `--'   `--`--'`---'`--'`--' `---' `--' `---' `--''--'    www.tracktion.com

    Tracktion Engine uses a GPL/commercial licence - see LICENCE.md for details.
*/

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace tracktion { inline namespace engine
{

struct LevelMeterPlugin::RealtimeSpectrumCapture
{
    static constexpr int kCaptureRingSize = 1 << 16;
    static constexpr int kWindowSize = 2048;
    static constexpr int kBinCount = 96;

    void pushBuffer (const juce::AudioBuffer<float>& buffer, int startSample, int numSamples, double sampleRate) noexcept
    {
        if (numSamples <= 0 || buffer.getNumChannels() <= 0)
            return;

        if (std::isfinite (sampleRate) && sampleRate > 0.0)
            sampleRateHz.store (sampleRate, std::memory_order_relaxed);

        uint64_t writePos = writeCounter.load (std::memory_order_relaxed);
        const int numChannels = buffer.getNumChannels();

        for (int sample = 0; sample < numSamples; ++sample)
        {
            float mono = 0.0f;
            int contributingChannels = 0;

            for (int channel = 0; channel < numChannels; ++channel)
            {
                const float* channelData = buffer.getReadPointer (channel, startSample);
                if (channelData == nullptr)
                    continue;

                mono += channelData[sample];
                ++contributingChannels;
            }

            if (contributingChannels > 1)
                mono /= static_cast<float> (contributingChannels);

            ringBuffer[static_cast<size_t> (writePos & (kCaptureRingSize - 1))] = mono;
            ++writePos;
        }

        writeCounter.store (writePos, std::memory_order_release);
        lastWriteTimestampMs.store (
            static_cast<int64_t> (std::chrono::duration_cast<std::chrono::milliseconds> (
                std::chrono::system_clock::now().time_since_epoch()).count()),
            std::memory_order_relaxed);
    }

    bool getSnapshot (double& outSampleRate, int& outFftSize, int64_t& outTimestampMs,
                      std::vector<float>& outFreqsHz, std::vector<float>& outPostDb)
    {
        const double sampleRate = sampleRateHz.load (std::memory_order_relaxed);
        const uint64_t writePos = writeCounter.load (std::memory_order_acquire);

        if (! std::isfinite (sampleRate) || sampleRate <= 0.0
            || writePos < static_cast<uint64_t> (kWindowSize))
            return false;

        std::array<float, kWindowSize> window {};

        for (int i = 0; i < kWindowSize; ++i)
        {
            const uint64_t idx = writePos - static_cast<uint64_t> (kWindowSize) + static_cast<uint64_t> (i);
            window[static_cast<size_t> (i)] = ringBuffer[static_cast<size_t> (idx & (kCaptureRingSize - 1))];
        }

        for (int i = 0; i < kWindowSize; ++i)
        {
            const double phase = static_cast<double> (i) / static_cast<double> (kWindowSize - 1);
            const float hann = static_cast<float> (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * phase));
            window[static_cast<size_t> (i)] *= hann;
        }

        prepareTargetFrequencies (sampleRate);
        if (targetFrequenciesHz.empty())
            return false;

        const std::vector<float> rawDb = computeSpectrumDb (window, sampleRate);
        if (rawDb.empty())
            return false;

        if (smoothedDb.size() != rawDb.size())
        {
            smoothedDb = rawDb;
        }
        else
        {
            constexpr float riseAlpha = 0.34f;
            constexpr float fallAlpha = 0.16f;
            for (size_t i = 0; i < rawDb.size(); ++i)
            {
                const float target = rawDb[i];
                const float current = smoothedDb[i];
                const float alpha = target > current ? riseAlpha : fallAlpha;
                smoothedDb[i] = current + ((target - current) * alpha);
            }
        }

        outSampleRate = sampleRate;
        outFftSize = kWindowSize;
        outTimestampMs = lastWriteTimestampMs.load (std::memory_order_relaxed);
        outFreqsHz = targetFrequenciesHz;
        outPostDb = smoothedDb;
        return true;
    }

private:
    void prepareTargetFrequencies (double sampleRate)
    {
        const double nyquist = std::max (1000.0, sampleRate * 0.5);
        const double maxFreq = std::min (20000.0, nyquist * 0.92);
        const double minFreq = 20.0;
        const bool needsRebuild = targetFrequenciesHz.size() != kBinCount
                                  || ! std::isfinite (cachedSampleRate)
                                  || std::abs (cachedSampleRate - sampleRate) > 1.0
                                  || ! std::isfinite (cachedMaxFreq)
                                  || std::abs (cachedMaxFreq - maxFreq) > 1.0;

        if (! needsRebuild)
            return;

        cachedSampleRate = sampleRate;
        cachedMaxFreq = maxFreq;
        targetFrequenciesHz.clear();
        targetFrequenciesHz.reserve (kBinCount);

        const double ratio = maxFreq / minFreq;
        for (int i = 0; i < kBinCount; ++i)
        {
            const double t = kBinCount <= 1 ? 0.0 : static_cast<double> (i) / static_cast<double> (kBinCount - 1);
            const double freq = minFreq * std::pow (ratio, t);
            targetFrequenciesHz.push_back (static_cast<float> (freq));
        }
    }

    std::vector<float> computeSpectrumDb (const std::array<float, kWindowSize>& window, double sampleRate) const
    {
        std::vector<float> out;
        out.reserve (targetFrequenciesHz.size());

        for (float freqHz : targetFrequenciesHz)
        {
            const double omega = juce::MathConstants<double>::twoPi * static_cast<double> (freqHz) / sampleRate;
            const double coeff = 2.0 * std::cos (omega);
            double sPrev = 0.0;
            double sPrev2 = 0.0;

            for (float sample : window)
            {
                const double s = static_cast<double> (sample) + (coeff * sPrev) - sPrev2;
                sPrev2 = sPrev;
                sPrev = s;
            }

            const double power = std::max (0.0, (sPrev * sPrev) + (sPrev2 * sPrev2) - (coeff * sPrev * sPrev2));
            const double magnitude = std::sqrt (power) / static_cast<double> (kWindowSize);
            const double dB = 20.0 * std::log10 (std::max (1.0e-6, magnitude));
            out.push_back (static_cast<float> (juce::jlimit (-96.0, 6.0, dB)));
        }

        return out;
    }

    std::array<float, kCaptureRingSize> ringBuffer {};
    std::atomic<uint64_t> writeCounter { 0 };
    std::atomic<double> sampleRateHz { 48000.0 };
    std::atomic<int64_t> lastWriteTimestampMs { 0 };
    double cachedSampleRate = 0.0;
    double cachedMaxFreq = 0.0;
    std::vector<float> targetFrequenciesHz;
    std::vector<float> smoothedDb;
};

LevelMeterPlugin::LevelMeterPlugin (PluginCreationInfo info)  : Plugin (info)
{
    showMidiActivity.referTo (state, IDs::showMidi, getUndoManager());
    realtimeSpectrumCapture = std::make_unique<RealtimeSpectrumCapture>();

    measurer.setShowMidi (showMidiActivity);
}

LevelMeterPlugin::~LevelMeterPlugin()
{
    notifyListenersOfDeletion();
}

juce::ValueTree LevelMeterPlugin::create()
{
    juce::ValueTree v (IDs::PLUGIN);
    v.setProperty (IDs::type, xmlTypeName, nullptr);
    return v;
}

const char* LevelMeterPlugin::xmlTypeName = "level";

void LevelMeterPlugin::initialise (const PluginInitialisationInfo& info)
{
    measurer.clear();
    initialiseWithoutStopping (info);
}

void LevelMeterPlugin::initialiseWithoutStopping (const PluginInitialisationInfo&)
{
    TRACKTION_ASSERT_MESSAGE_THREAD

    if (auto t = getOwnerTrack())
    {
        controllerTrack = t->getIndexInEditTrackList();
        startTimer (1000 / 50);
        return;
    }

    controllerTrack = -1;
    stopTimer();
}

void LevelMeterPlugin::deinitialise()
{
    measurer.clear();
    stopTimer();
}

bool LevelMeterPlugin::getRealtimeSpectrumSnapshot (double& sampleRate, int& fftSize, int64_t& timestampMs,
                                                    std::vector<float>& freqsHz, std::vector<float>& postDb)
{
    if (realtimeSpectrumCapture == nullptr)
        return false;

    return realtimeSpectrumCapture->getSnapshot (sampleRate, fftSize, timestampMs, freqsHz, postDb);
}

void LevelMeterPlugin::applyToBuffer (const PluginRenderContext& fc)
{
    SCOPED_REALTIME_CHECK

    if (fc.destBuffer != nullptr)
    {
        measurer.processBuffer (*fc.destBuffer, fc.bufferStartSample, fc.bufferNumSamples);

        if (realtimeSpectrumCapture != nullptr)
        {
            double sampleRate = 0.0;
            if (auto* device = engine.getDeviceManager().deviceManager.getCurrentAudioDevice())
                sampleRate = device->getCurrentSampleRate();

            realtimeSpectrumCapture->pushBuffer (*fc.destBuffer, fc.bufferStartSample, fc.bufferNumSamples, sampleRate);
        }
    }

    if (fc.bufferForMidiMessages != nullptr)
    {
        measurer.setShowMidi (showMidiActivity);
        measurer.processMidi (*fc.bufferForMidiMessages, nullptr);
    }
}

void LevelMeterPlugin::timerCallback()
{
    if (controllerTrack >= 0)
    {
        auto& ecm = engine.getExternalControllerManager();

        if (ecm.isAttachedToEdit (edit))
        {
            auto l = measurer.getLevelCache();
            ecm.channelLevelChanged (controllerTrack, dbToGain (l.first), dbToGain (l.second));
        }
    }
}

void LevelMeterPlugin::restorePluginStateFromValueTree (const juce::ValueTree& v)
{
    copyPropertiesToCachedValues (v, showMidiActivity);

    for (auto p : getAutomatableParameters())
        p->updateFromAttachedValue();
}

}} // namespace tracktion { inline namespace engine
