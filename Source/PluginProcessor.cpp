#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <cmath>

// Voice Stutter - effetto stutter sincronizzato al tempo di FL Studio.
// Quando "Stutter" e' attivo, l'ultima porzione di audio (1/4, 1/8, 1/16 o 1/32)
// viene catturata e ripetuta in loop.

class VoiceStutterProcessor : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState apvts;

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
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "VoiceDoguiStutter"; }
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

    double sr = 44100.0;
    int ringSize = 0, writePos = 0, readPos = 0, frozenLen = 0;
    bool wasActive = false, recording = false;
    int recPos = 0;
    float wetAmount = 0.0f;
    juce::AudioBuffer<float> ring, frozen;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceStutterProcessor)
};


//==============================================================================
// INTERFACCIA GRAFICA COLORATA
//==============================================================================
class VoiceStutterEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit VoiceStutterEditor(VoiceStutterProcessor& p)
        : AudioProcessorEditor(&p), proc(p)
    {
        setSize(480, 600);
        setResizable(false, false);
        startTimerHz(30);
    }

    ~VoiceStutterEditor() override { stopTimer(); }

    void resized() override
    {
        bigC = { 240.0f, 215.0f };
        bigR = 90.0f;

        for (int i = 0; i < 4; ++i)
            pads[i] = juce::Rectangle<float>(30.0f + i * 108.0f, 350.0f, 96.0f, 56.0f);

        pillL = juce::Rectangle<float>(100.0f, 450.0f, 140.0f, 44.0f);
        pillR = juce::Rectangle<float>(240.0f, 450.0f, 140.0f, 44.0f);
        mixBar = juce::Rectangle<float>(40.0f, 535.0f, 400.0f, 32.0f);
    }

    void paint(juce::Graphics& g) override
    {
        const bool on = getVal("active") > 0.5f;
        const int div = (int)std::round(getVal("division"));
        const int mode = (int)std::round(getVal("mode"));
        const float mix = getVal("mix");

        // Sfondo sfumato viola -> rosa -> arancio
        juce::ColourGradient bg(juce::Colour(0xff2a0845), 0.0f, 0.0f,
                                juce::Colour(0xffff6a3d), (float)getWidth(), (float)getHeight(), false);
        bg.addColour(0.5, juce::Colour(0xffb0227a));
        g.setGradientFill(bg);
        g.fillRect(getLocalBounds());

        // Titolo
        g.setColour(juce::Colours::white);
        g.setFont(makeFont(32.0f, true));
        g.drawText("VoiceDoguiStutter", juce::Rectangle<float>(0.0f, 18.0f, 480.0f, 42.0f),
                   juce::Justification::centred, false);
        g.setColour(juce::Colours::white.withAlpha(0.7f));
        g.setFont(makeFont(14.0f, false));
        g.drawText("stutter per la voce", juce::Rectangle<float>(0.0f, 58.0f, 480.0f, 20.0f),
                   juce::Justification::centred, false);

        // ---- Pulsante grande STUTTER ----
        const float pulse = 0.5f + 0.5f * std::sin(phase);
        if (on)
        {
            for (int i = 4; i >= 1; --i)
            {
                const float rr = bigR + i * 9.0f + pulse * 8.0f;
                g.setColour(juce::Colour(0xffffe14d).withAlpha(0.06f * (float)(5 - i)));
                g.fillEllipse(bigC.x - rr, bigC.y - rr, rr * 2.0f, rr * 2.0f);
            }
            g.setGradientFill(juce::ColourGradient(juce::Colour(0xffffee58), bigC.x, bigC.y,
                                                   juce::Colour(0xffff4081), bigC.x + bigR, bigC.y, true));
        }
        else
        {
            g.setGradientFill(juce::ColourGradient(juce::Colour(0xff5a3590), bigC.x, bigC.y,
                                                   juce::Colour(0xff1d0b3a), bigC.x + bigR, bigC.y, true));
        }
        g.fillEllipse(bigC.x - bigR, bigC.y - bigR, bigR * 2.0f, bigR * 2.0f);
        g.setColour(juce::Colours::white.withAlpha(0.85f));
        g.drawEllipse(bigC.x - bigR, bigC.y - bigR, bigR * 2.0f, bigR * 2.0f, 4.0f);

        g.setColour(on ? juce::Colour(0xff2a0845) : juce::Colours::white);
        g.setFont(makeFont(28.0f, true));
        g.drawText("STUTTER", juce::Rectangle<float>(bigC.x - 80.0f, bigC.y - 28.0f, 160.0f, 34.0f),
                   juce::Justification::centred, false);
        g.setFont(makeFont(18.0f, true));
        g.drawText(on ? "ACCESO" : "SPENTO", juce::Rectangle<float>(bigC.x - 80.0f, bigC.y + 8.0f, 160.0f, 24.0f),
                   juce::Justification::centred, false);

        // ---- Divisione ----
        drawLabel(g, "VELOCITA'", 326.0f);
        static const char* names[4] = { "1/4", "1/8", "1/16", "1/32" };
        static const juce::uint32 cols[4] = { 0xff00e5ff, 0xff69f0ae, 0xffffea00, 0xffff6e40 };
        for (int i = 0; i < 4; ++i)
        {
            const bool sel = (i == div);
            const juce::Colour c(cols[i]);
            if (sel)
            {
                g.setColour(c);
                g.fillRoundedRectangle(pads[i], 14.0f);
                g.setColour(juce::Colour(0xff2a0845));
            }
            else
            {
                g.setColour(juce::Colours::black.withAlpha(0.3f));
                g.fillRoundedRectangle(pads[i], 14.0f);
                g.setColour(c);
                g.drawRoundedRectangle(pads[i], 14.0f, 2.5f);
            }
            g.setFont(makeFont(22.0f, true));
            g.drawText(names[i], pads[i], juce::Justification::centred, false);
        }

        // ---- Cattura: Primo / Ultimo ----
        drawLabel(g, "COSA RIPETERE", 426.0f);
        g.setColour(juce::Colours::black.withAlpha(0.3f));
        g.fillRoundedRectangle(juce::Rectangle<float>(100.0f, 450.0f, 280.0f, 44.0f), 22.0f);
        const juce::Rectangle<float> selRect = (mode == 1) ? pillL : pillR;
        g.setColour(juce::Colour(0xffff4081));
        g.fillRoundedRectangle(selRect.reduced(3.0f), 19.0f);
        g.setFont(makeFont(17.0f, true));
        g.setColour(juce::Colours::white);
        g.drawText("PRIMO PEZZO", pillL, juce::Justification::centred, false);
        g.drawText("ULTIMO PEZZO", pillR, juce::Justification::centred, false);

        // ---- Mix ----
        drawLabel(g, "QUANTO EFFETTO", 511.0f);
        g.setColour(juce::Colours::black.withAlpha(0.3f));
        g.fillRoundedRectangle(mixBar, 16.0f);
        auto fill = mixBar.withWidth(juce::jmax(32.0f, mixBar.getWidth() * mix));
        g.setGradientFill(juce::ColourGradient(juce::Colour(0xff00e5ff), fill.getX(), 0.0f,
                                               juce::Colour(0xffffea00), mixBar.getRight(), 0.0f, false));
        g.fillRoundedRectangle(fill, 16.0f);
        g.setColour(juce::Colour(0xff2a0845));
        g.setFont(makeFont(16.0f, true));
        g.drawText(juce::String((int)std::round(mix * 100.0f)) + "%", mixBar,
                   juce::Justification::centred, false);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        const auto pt = e.position;

        if (pt.getDistanceFrom(bigC) <= bigR)
        {
            setVal("active", getVal("active") > 0.5f ? 0.0f : 1.0f);
            return;
        }
        for (int i = 0; i < 4; ++i)
            if (pads[i].contains(pt)) { setVal("division", (float)i); return; }

        if (pillL.contains(pt)) { setVal("mode", 1.0f); return; }
        if (pillR.contains(pt)) { setVal("mode", 0.0f); return; }

        if (mixBar.expanded(0.0f, 10.0f).contains(pt))
        {
            draggingMix = true;
            updateMix(pt.x);
        }
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (draggingMix) updateMix(e.position.x);
    }

    void mouseUp(const juce::MouseEvent&) override { draggingMix = false; }

private:
    static juce::Font makeFont(float h, bool bold)
    {
        return juce::Font(juce::FontOptions(h, bold ? juce::Font::bold : juce::Font::plain));
    }

    void drawLabel(juce::Graphics& g, const juce::String& text, float y)
    {
        g.setColour(juce::Colours::white.withAlpha(0.75f));
        g.setFont(makeFont(13.0f, true));
        g.drawText(text, juce::Rectangle<float>(0.0f, y, 480.0f, 20.0f),
                   juce::Justification::centred, false);
    }

    float getVal(const char* id) const
    {
        if (auto* prm = proc.apvts.getParameter(id))
            return prm->convertFrom0to1(prm->getValue());
        return 0.0f;
    }

    void setVal(const char* id, float v)
    {
        if (auto* prm = proc.apvts.getParameter(id))
        {
            prm->beginChangeGesture();
            prm->setValueNotifyingHost(prm->convertTo0to1(v));
            prm->endChangeGesture();
        }
    }

    void updateMix(float x)
    {
        const float v = juce::jlimit(0.0f, 1.0f, (x - mixBar.getX()) / mixBar.getWidth());
        setVal("mix", v);
    }

    void timerCallback() override
    {
        phase += 0.2f;
        repaint();
    }

    VoiceStutterProcessor& proc;
    juce::Point<float> bigC { 240.0f, 215.0f };
    float bigR = 90.0f;
    juce::Rectangle<float> pads[4], pillL, pillR, mixBar;
    float phase = 0.0f;
    bool draggingMix = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VoiceStutterEditor)
};

juce::AudioProcessorEditor* VoiceStutterProcessor::createEditor()
{
    return new VoiceStutterEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VoiceStutterProcessor();
}
