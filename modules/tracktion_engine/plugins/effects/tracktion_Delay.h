/*
    ,--.                     ,--.     ,--.  ,--.
  ,-'  '-.,--.--.,--,--.,---.|  |,-.,-'  '-.`--' ,---. ,--,--,      Copyright 2024
  '-.  .-'|  .--' ,-.  | .--'|     /'-.  .-',--.| .-. ||      \   Tracktion Software
    |  |  |  |  \ '-'  \ `--.|  \  \  |  |  |  |' '-' '|  ||  |       Corporation
    `---' `--'   `--`--'`---'`--'`--' `---' `--' `---' `--''--'    www.tracktion.com

    Tracktion Engine uses a GPL/commercial licence - see LICENCE.md for details.
*/

namespace tracktion { inline namespace engine
{

struct DelayBufferBase
{
    DelayBufferBase()  {}

    void ensureMaxBufferSize (int size)
    {
        if (++size > bufferSamples)
        {
            bufferSamples = size;
            buffers[0].ensureSize ((size_t) bufferSamples * sizeof (float) + 32, true);
            buffers[1].ensureSize ((size_t) bufferSamples * sizeof (float) + 32, true);

            if (bufferPos >= bufferSamples)
                bufferPos = 0;
        }
    }

    void clearBuffer()
    {
        buffers[0].fillWith (0);
        buffers[1].fillWith (0);
        toneLowpassState[0] = 0.0f;
        toneLowpassState[1] = 0.0f;
    }

    void releaseBuffer()
    {
        bufferSamples = 0;
        bufferPos = 0;
        buffers[0].setSize (0);
        buffers[1].setSize (0);
        toneLowpassState[0] = 0.0f;
        toneLowpassState[1] = 0.0f;
    }

    int bufferPos = 0, bufferSamples = 0;
    juce::MemoryBlock buffers[2];
    float toneLowpassState[2] = { 0.0f, 0.0f };

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DelayBufferBase)
};


//==============================================================================
class DelayPlugin  : public Plugin
{
public:
    DelayPlugin (PluginCreationInfo);
    ~DelayPlugin() override;

    //==============================================================================
    static const char* getPluginName()                  { return NEEDS_TRANS("Delay"); }
    static const char* xmlTypeName;

    juce::String getName() const override               { return TRANS("Delay"); }
    juce::String getPluginType() override               { return xmlTypeName; }
    juce::String getSelectableDescription() override    { return TRANS("Delay Plugin"); }

    int getNumOutputChannelsGivenInputs (int numInputChannels) override     { return juce::jmin (numInputChannels, 2); }
    void initialise (const PluginInitialisationInfo&) override;
    void deinitialise() override;
    void reset() override;
    void applyToBuffer (const PluginRenderContext&) override;

    void restorePluginStateFromValueTree (const juce::ValueTree&) override;

    juce::CachedValue<float> feedbackValue, mixValue, toneValue;
    juce::CachedValue<int> lengthMs;

    AutomatableParameter::Ptr feedbackDb, mixProportion, toneAmount;

    static float getMinDelayFeedbackDb() noexcept       { return -30.0f; }


private:
    DelayBufferBase delayBuffer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DelayPlugin)
};

}} // namespace tracktion { inline namespace engine
