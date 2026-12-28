#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

// A grain is one short, faded fragment replayed from the recent past.
struct Grain
{
    double pos = 0, speed = 1;
    int age = 0, len = 0;
    float panL = 1, panR = 1;
    bool active() const { return age < len; }
};

class BackOfHead : public juce::AudioProcessor
{
public:
    BackOfHead()
        : AudioProcessor (BusesProperties()
              .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
              .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
          params (*this, nullptr, "STATE", layout()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        auto add = [&] (const char* id, const char* name, float def)
        {
            l.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { id, 1 }, name,
                juce::NormalisableRange<float> (0.0f, 1.0f), def));
        };
        add ("memory",  "Memory",     0.55f);
        add ("rain",    "Rain",       0.30f);
        add ("room",    "Glass Room", 0.50f);
        add ("shimmer", "Shimmer",    0.25f);
        add ("mix",     "Mix",        0.45f);
        return l;
    }

    void prepareToPlay (double sampleRate, int) override
    {
        sr = sampleRate;
        tape.setSize (2, (int) (sr * 8.0));
        tape.clear();
        write = 0;
        memoryClock = rainClock = shimmerClock = 0;
        for (auto& g : grains) g = {};
        reverb.setSampleRate (sr);
        reverb.reset();
    }
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        return b.getMainInputChannelSet()  == juce::AudioChannelSet::stereo()
            && b.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const float memory  = *params.getRawParameterValue ("memory");
        const float rain    = *params.getRawParameterValue ("rain");
        const float room    = *params.getRawParameterValue ("room");
        const float shimmer = *params.getRawParameterValue ("shimmer");
        const float mix     = *params.getRawParameterValue ("mix");

        juce::Reverb::Parameters rv;
        rv.roomSize = 0.35f + 0.6f * room;
        rv.damping  = 0.25f;
        rv.wetLevel = 0.5f * room;
        rv.dryLevel = 1.0f - 0.4f * room;
        rv.width    = 1.0f;
        reverb.setParameters (rv);

        const int size = tape.getNumSamples();
        auto* left  = buffer.getWritePointer (0);
        auto* right = buffer.getWritePointer (1);

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            if (--memoryClock <= 0)
            {
                spawn (0.6f, 1.0, 0.3f + rnd.nextFloat() * 3.5f);
                memoryClock = (int) (sr * 0.22);
            }
            if (--shimmerClock <= 0)
            {
                if (shimmer > 0.01f)
                    spawn (0.25f, 2.0, 0.4f + rnd.nextFloat(), shimmer);
                shimmerClock = (int) (sr * 0.12);
            }
            if (--rainClock <= 0)
            {
                if (rain > 0.01f && rnd.nextFloat() < rain)
                {
                    const double speeds[] = { 1.0, -1.0, 2.0 };
                    spawn (0.03f + 0.07f * rnd.nextFloat(), speeds[rnd.nextInt (3)],
                           0.2f + rnd.nextFloat() * 2.0f, 0.8f);
                }
                rainClock = (int) (sr * (0.04 + 0.1 * rnd.nextFloat()));
            }

            float wetL = 0, wetR = 0;
            for (auto& g : grains)
            {
                if (! g.active()) continue;
                const float w = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi
                                                        * (float) g.age / (float) g.len);
                wetL += read (0, g.pos) * w * g.panL;
                wetR += read (1, g.pos) * w * g.panR;
                g.pos += g.speed;
                while (g.pos >= size) g.pos -= size;
                while (g.pos < 0)     g.pos += size;
                ++g.age;
            }
            wetL *= 0.6f;
            wetR *= 0.6f;

            const float inL = left[i], inR = right[i];
            const float fb = 0.6f * memory;
            tape.setSample (0, write, std::tanh (inL + wetR * fb));  // crossed for width
            tape.setSample (1, write, std::tanh (inR + wetL * fb));
            write = (write + 1) % size;

            left[i]  = inL * (1.0f - mix) + wetL * mix;
            right[i] = inR * (1.0f - mix) + wetR * mix;
        }
        reverb.processStereo (left, right, buffer.getNumSamples());
    }

    juce::AudioProcessorEditor* createEditor() override
    {
        return new juce::GenericAudioProcessorEditor (*this);
    }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Back of Head"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 8.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml()) copyXmlToBinary (*xml, data);
    }
    void setStateInformation (const void* data, int bytes) override
    {
        if (auto xml = getXmlFromBinary (data, bytes))
            params.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    void spawn (float seconds, double speed, float secondsBack, float level = 1.0f)
    {
        for (auto& g : grains)
        {
            if (g.active()) continue;
            const int size = tape.getNumSamples();
            g.len = (int) (seconds * sr);
            g.age = 0;
            g.speed = speed;
            // start far enough back that fast grains never overtake the recording head
            const double back = secondsBack * sr + (speed > 1 ? g.len * (speed - 1) : 0);
            g.pos = std::fmod (write - back + 2.0 * size, (double) size);
            const float pan = rnd.nextFloat();
            g.panL = level * std::sqrt (1.0f - pan);
            g.panR = level * std::sqrt (pan);
            return;
        }
    }

    float read (int channel, double pos) const
    {
        const int a = (int) pos % tape.getNumSamples();
        const int b = (a + 1) % tape.getNumSamples();
        const float f = (float) (pos - std::floor (pos));
        return tape.getSample (channel, a) * (1.0f - f) + tape.getSample (channel, b) * f;
    }

    juce::AudioProcessorValueTreeState params;
    juce::AudioBuffer<float> tape;
    std::array<Grain, 48> grains;
    juce::Reverb reverb;
    juce::Random rnd;
    double sr = 44100.0;
    int write = 0, memoryClock = 0, rainClock = 0, shimmerClock = 0;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BackOfHead(); }
