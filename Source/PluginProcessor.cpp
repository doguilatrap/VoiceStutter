#include <juce_audio_processors/juce_audio_processors.h>

// Voice Stutter - effetto stutter sincronizzato al tempo di FL Studio.
// Quando "Stutter" e' attivo, l'ultima porzione di audio (1/4, 1/8, 1/16 o 1/32)
// viene catturata e ripetuta in loop.

class VoiceStutterProcessor : public juce::AudioProcessor
{
public:
    VoiceStutterProcessor()
        : AudioProcessor(BusesProperties()
              .withInput("Input", juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          apvts(*this, nullptr, "PARAMS", createLayout())
    {
    }

    //==============================================================================
    void prepareToPlay(double sampleRate, int) override
    {
        sr = sampleRate;
        ringSize = (int)(sr * 4.0);
        ring.setSize(2, ringSize);
        frozen.setSize(2, ringSize);
        ring.clear();
        frozen.clear();
        writePos = 0;
        readPos = 0;
        frozenLen = 0;
        wasActive = false;
        recording = false;
        recPos = 0;
        wetAmount = 0.0f;
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported(const BusesLayout& l) const override
    {
        auto out = l.getMainOutputChannelSet();
        if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
            return false;
        return out == l.getMainInputChannelSet();
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;

        const int numCh = juce::jmin(2, buffer.getNumChannels());
        const int numSamples = buffer.getNumSamples();

        const bool active = apvts.getRawParameterValue("active")->load() > 0.5f;
        const int divIndex = (int)apvts.getRawParameterValue("division")->load();
        const bool firstMode = (int)apvts.getRawParameterValue("mode")->load() == 1;
        const float mix = apvts.getRawParameterValue("mix")->load();
        const float fadeMs = apvts.getRawParameterValue("fade")->load();

        // Tempo dell'host (FL Studio). Se non disponibile, 120 BPM.
        double bpm = 120.0;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
                if (auto b = pos->getBpm())
                    if (*b > 20.0) bpm = *b;

        static const double beatsPerDivision[4] = { 1.0, 0.5, 0.25, 0.125 };
        int sliceLen = (int)(sr * 60.0 / bpm * beatsPerDivision[divIndex]);
        sliceLen = juce::jlimit(64, ringSize - 1, sliceLen);

        const int fadeSamples = juce::jmax(1, (int)(sr * fadeMs * 0.001));
        const float smoothCoeff = 1.0f / (float)juce::jmax(1.0, sr * 0.005);
        const float targetWet = active ? mix : 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            float in[2] = { 0.0f, 0.0f };
            for (int ch = 0; ch < numCh; ++ch)
                in[ch] = buffer.getReadPointer(ch)[i];

            // Se lo stutter viene spento mentre sta ancora registrando, scarta il pezzo incompleto
            if (!active && recording)
            {
                recording = false;
                frozenLen = 0;
            }

            // Se si attiva lo stutter (o a fine giro se la divisione e' cambiata)
            if (active && (!wasActive || (!recording && readPos >= frozenLen && frozenLen != sliceLen)))
            {
                if (firstMode)
                {
                    // PRIMO PEZZO: registra l'audio che arriva DA ORA, poi lo ripete
                    recording = true;
                    recPos = 0;
                    frozenLen = sliceLen;
                    readPos = 0;
                }
                else
                {
                    // ULTIMO PEZZO: cattura l'audio appena passato
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        const float* r = ring.getReadPointer(ch);
                        float* f = frozen.getWritePointer(ch);
                        int start = writePos - sliceLen;
                        if (start < 0) start += ringSize;
                        for (int n = 0; n < sliceLen; ++n)
                            f[n] = r[(start + n) % ringSize];
                    }
                    frozenLen = sliceLen;
                    readPos = 0;
                }
            }

            // Registra sempre l'audio in ingresso
            for (int ch = 0; ch < numCh; ++ch)
                ring.getWritePointer(ch)[writePos] = in[ch];
            writePos = (writePos + 1) % ringSize;

            // Transizione morbida dry <-> wet
            if (wetAmount < targetWet) wetAmount = juce::jmin(targetWet, wetAmount + smoothCoeff);
            else if (wetAmount > targetWet) wetAmount = juce::jmax(targetWet, wetAmount - smoothCoeff);

            float wet[2] = { 0.0f, 0.0f };
            if (recording)
            {
                // Primo pezzo: si sente l'audio normale mentre viene registrato
                for (int ch = 0; ch < numCh; ++ch)
                {
                    frozen.getWritePointer(ch)[recPos] = in[ch];
                    wet[ch] = in[ch];
                }
                if (++recPos >= frozenLen)
                {
                    recording = false;
                    readPos = 0;
                }
            }
            else if (frozenLen > 0 && (active || wetAmount > 0.0f))
            {
                if (readPos >= frozenLen) readPos = 0;

                // Mini fade a inizio/fine di ogni ripetizione per evitare click
                float env = 1.0f;
                if (readPos < fadeSamples)
                    env = (float)readPos / (float)fadeSamples;
                const int toEnd = frozenLen - readPos;
                if (toEnd < fadeSamples)
                    env = juce::jmin(env, (float)toEnd / (float)fadeSamples);

                for (int ch = 0; ch < numCh; ++ch)
                    wet[ch] = frozen.getReadPointer(ch)[readPos] * env;

                ++readPos;
            }

            for (int ch = 0; ch < numCh; ++ch)
                buffer.getWritePointer(ch)[i] = in[ch] * (1.0f - wetAmount) + wet[ch] * wetAmount;

            wasActive = active;
        }
    }

    //==============================================================================
    juce::AudioProcessorEditor* createEditor() override
    {
        return new juce::GenericAudioProcessorEditor(*this);
    }
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Voice Stutter"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        if (auto xml = apvts.copyState().createXml())
            copyXmlToBinary(*xml, dest);
    }
    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(apvts.state.getType()))
                apvts.replaceState(juce::ValueTree::fromXml(*xml));
    }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout layout;
        layout.add(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID{ "active", 1 }, "Stutter", false));
        layout.add(std::make_unique<juce::AudioParameterChoice>(
            juce::ParameterID{ "mode", 1 }, "Cattura",
            juce::StringArray{ "Ultimo pezzo", "Primo pezzo" }, 1));
        layout.add(std::make_unique<juce::AudioParameterChoice>(
            juce::ParameterID{ "division", 1 }, "Divisione",
            juce::StringArray{ "1/4", "1/8", "1/16", "1/32" }, 2));
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "mix", 1 }, "Mix",
            juce::NormalisableRange<float>(0.0f, 1.0f), 1.0f));
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID{ "fade", 1 }, "Fade anti-click (ms)",
            juce::NormalisableRange<float>(1.0f, 20.0f), 4.0f));
        return layout;
    }

    juce::AudioProcessorValueTreeState apvts;

    double sr = 44100.0;
    int ringSize = 0, writePos = 0, readPos = 0, frozenLen = 0;
    bool wasActive = false, recording = false;
    int recPos = 0;
    float wetAmount = 0.0f;
    juce::AudioBuffer<float> ring, frozen;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceStutterProcessor)
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VoiceStutterProcessor();
}
