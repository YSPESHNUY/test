#include <juce_audio_utils/juce_audio_utils.h>
#include <array>
#include <atomic>

constexpr int kSteps = 16, kVoices = 12, kKnobs = 8;
static const char* kIds[kKnobs]   = { "sens", "gate", "nudge", "chance", "tight", "rnd", "pitch", "out" };
static const char* kNames[kKnobs] = { "Sensitivity", "Gate", "Nudge", "Chance", "Tight", "Rnd Pitch", "Pitch", "Out dB" };

struct Loop { juce::AudioBuffer<float> audio; double rate = 44100; std::vector<int> starts; };
struct Voice { bool on = false; double pos = 0, inc = 1; int start = 0, end = 0, age = 0, length = 0, fade = 64; };

class Processor : public juce::AudioProcessor {
public:
    juce::AudioProcessorValueTreeState params { *this, nullptr, "P", layout() };
    std::array<std::atomic<int>, kSteps> pattern;   // slice index, -1 = rest
    std::atomic<bool> preview { false };
    std::atomic<int> playStep { -1 };
    juce::SpinLock lock;
    std::unique_ptr<Loop> loop;                     // written only on the message thread, under lock
    juce::File file;

    Processor() : AudioProcessor(BusesProperties().withOutput("Out", juce::AudioChannelSet::stereo(), true))
    { for (int i = 0; i < kSteps; ++i) pattern[i] = i; }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout() {
        const float lo[] { 0, .1f, 0, 0, -1, 0, -12, -48 }, hi[] { 1, 1, 1, 1, 1, 1, 12, 12 },
                    def[] { .5f, 1, 0, 1, 0, 0, 0, 0 };
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        for (int i = 0; i < kKnobs; ++i)
            l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID { kIds[i], 1 }, kNames[i], lo[i], hi[i], def[i]));
        return l;
    }
    float get(int i) const { return params.getRawParameterValue(kIds[i])->load(); }
    int numSlices() const { return loop ? (int) loop->starts.size() : 0; }

    // Onsets: a hop whose energy jumps above the recent average, at least 50 ms apart
    std::vector<int> findSlices(const Loop& l) const {
        std::vector<int> s { 0 };
        const int hop = 256, gap = int(l.rate * .05);
        const float ratio = 4.0f - 2.8f * get(0);
        float avg = 0;
        for (int p = 0; p + hop <= l.audio.getNumSamples() && s.size() < 64; p += hop) {
            float e = 0;
            for (int c = 0; c < l.audio.getNumChannels(); ++c) e = juce::jmax(e, l.audio.getRMSLevel(c, p, hop));
            if (e > 0.01f && e > avg * ratio && p - s.back() >= gap) s.push_back(p);
            avg = 0.8f * avg + 0.2f * e;
        }
        return s;
    }
    bool load(const juce::File& f) {
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(f));
        if (!r || r->lengthInSamples < 512 || r->lengthInSamples > r->sampleRate * 60) return false;
        auto n = std::make_unique<Loop>();
        n->rate = r->sampleRate;
        n->audio.setSize((int) juce::jmin(2u, r->numChannels), (int) r->lengthInSamples);
        r->read(&n->audio, 0, (int) r->lengthInSamples, 0, true, true);
        n->starts = findSlices(*n);
        const juce::SpinLock::ScopedLockType sl(lock);
        std::swap(loop, n); file = f;
        for (auto& v : voices) v.on = false;
        return true;
    }
    void reslice() {
        if (!loop) return;
        auto s = findSlices(*loop);
        const juce::SpinLock::ScopedLockType sl(lock);
        loop->starts.swap(s);
    }
    void randomize(bool rests) {
        auto& r = juce::Random::getSystemRandom();
        const int n = juce::jmax(1, numSlices());
        for (auto& p : pattern)
            if (rests) p = r.nextFloat() < .2f ? -1 : r.nextInt(n);
            else if (p >= 0) p = r.nextInt(n);
    }

    void prepareToPlay(double sr, int) override { hostRate = sr; lastStep = -1; freePpq = 0; }
    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& out, juce::MidiBuffer& midi) override {
        juce::ScopedNoDenormals noDenormals;
        out.clear();
        const juce::SpinLock::ScopedTryLockType sl(lock);
        if (!sl.isLocked() || !loop) return;

        double bpm = 120, ppq = freePpq; bool host = false;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition()) {
                bpm = pos->getBpm().orFallback(120.0);
                if (pos->getIsPlaying()) { host = true; ppq = pos->getPpqPosition().orFallback(0.0); }
            }
        const bool run = host || preview;
        const double perSample = bpm / 60.0 / hostRate;
        const int stepLen = int(hostRate * 15.0 / bpm);
        const float gain = juce::Decibels::decibelsToGain(get(7), -48.0f);
        auto ev = midi.begin();

        for (int i = 0; i < out.getNumSamples(); ++i) {
            for (; ev != midi.end() && (*ev).samplePosition <= i; ++ev) {
                const auto m = (*ev).getMessage();
                if (m.isNoteOn() && m.getNoteNumber() >= 36) trigger(m.getNoteNumber() - 36, 0, 0);
            }
            if (run) {
                const auto step = (long long) std::floor((ppq + i * perSample) * 4.0);
                if (step != lastStep) {
                    lastStep = step;
                    const int k = int(((step % kSteps) + kSteps) % kSteps);
                    playStep = k;
                    int s = pattern[k];
                    if (rand.nextFloat() < get(2)) s = rand.nextInt(numSlices());
                    if (s >= 0 && rand.nextFloat() <= get(3))
                        trigger(s, int(stepLen * get(1)), juce::roundToInt((rand.nextFloat() * 2 - 1) * 12 * get(5)));
                }
            }
            for (auto& v : voices) {
                if (!v.on) continue;
                const int p = (int) v.pos;
                if (p >= v.end - 1 || v.age >= v.length) { v.on = false; continue; }
                const float frac = float(v.pos - p);
                const float env = juce::jmin(1.0f, v.age / 64.0f,
                    juce::jmin(float(v.length - v.age), float((v.end - p) / v.inc)) / v.fade);
                for (int c = 0; c < out.getNumChannels(); ++c) {
                    const float* d = loop->audio.getReadPointer(juce::jmin(c, loop->audio.getNumChannels() - 1));
                    out.addSample(c, i, (d[p] + frac * (d[p + 1] - d[p])) * env * gain);
                }
                v.pos += v.inc; ++v.age;
            }
        }
        if (run) freePpq = ppq + out.getNumSamples() * perSample;
        else { lastStep = -1; playStep = -1; freePpq = 0; }
    }

    void getStateInformation(juce::MemoryBlock& dest) override {
        auto state = params.copyState();
        juce::StringArray p;
        for (auto& x : pattern) p.add(juce::String(x.load()));
        state.setProperty("pattern", p.joinIntoString(","), nullptr);
        state.setProperty("file", file.getFullPathName(), nullptr);
        if (auto xml = state.createXml()) copyXmlToBinary(*xml, dest);
    }
    void setStateInformation(const void* data, int size) override {
        auto xml = getXmlFromBinary(data, size);
        if (!xml) return;
        auto state = juce::ValueTree::fromXml(*xml);
        params.replaceState(state);
        auto p = juce::StringArray::fromTokens(state["pattern"].toString(), ",", "");
        for (int i = 0; i < juce::jmin(kSteps, p.size()); ++i) pattern[i] = p[i].getIntValue();
        const juce::String path = state["file"].toString();
        if (path.isNotEmpty()) load(juce::File(path));
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "ShardLoop"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

private:
    std::array<Voice, kVoices> voices;
    juce::Random rand;
    double hostRate = 44100, freePpq = 0;
    long long lastStep = -1;
    int next = 0;

    // length 0 = play the whole slice (MIDI)
    void trigger(int s, int length, int semis) {
        if (s < 0 || s >= numSlices()) return;
        for (auto& v : voices) if (v.on) v.length = juce::jmin(v.length, v.age + 128); // choke
        auto& v = voices[next = (next + 1) % kVoices];
        v.start = loop->starts[s];
        v.end = s + 1 < numSlices() ? loop->starts[s + 1] : loop->audio.getNumSamples();
        v.pos = v.start; v.age = 0;
        v.inc = loop->rate / hostRate * std::pow(2.0, (semis + get(6)) / 12.0);
        const int full = int((v.end - v.start) / v.inc);
        v.length = length > 0 ? juce::jmin(length, full) : full;
        const float t = get(4);   // <0 longer fade-out, >0 softer overall edges
        v.fade = juce::jmax(64, int(v.length * std::abs(t) * (t < 0 ? .9f : .4f)));
        v.on = true;
    }
};

class Editor : public juce::AudioProcessorEditor, public juce::FileDragAndDropTarget, private juce::Timer {
public:
    explicit Editor(Processor& pr) : AudioProcessorEditor(pr), p(pr) {
        for (auto* b : { &open, &play, &rnd, &shuffle, &reset }) addAndMakeVisible(b);
        open.onClick = [this] {
            chooser = std::make_unique<juce::FileChooser>("Choose a loop", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
            chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [this](const juce::FileChooser& c) { if (c.getResult().existsAsFile()) p.load(c.getResult()); repaint(); });
        };
        play.onClick    = [this] { p.preview = !p.preview; };
        rnd.onClick     = [this] { p.randomize(true); };
        shuffle.onClick = [this] { p.randomize(false); };
        reset.onClick   = [this] { for (int i = 0; i < kSteps; ++i) p.pattern[i] = i; };
        for (int i = 0; i < kKnobs; ++i) {
            auto& k = knobs[i];
            k.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 70, 18);
            addAndMakeVisible(k);
            att[i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(p.params, kIds[i], k);
            k.setNumDecimalPlacesToDisplay(2);
        }
        knobs[0].onDragEnd = [this] { p.reslice(); };
        setSize(760, 420);
        startTimerHz(30);
    }
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff17140f));
        const auto accent = juce::Colour(0xffffa530);
        g.setColour(juce::Colour(0xff25201a)); g.fillRect(wave);
        g.setColour(accent);
        if (p.loop) {
            auto& a = p.loop->audio;
            const int per = juce::jmax(1, a.getNumSamples() / wave.getWidth());
            for (int x = 0; x < wave.getWidth() && x * per + per <= a.getNumSamples(); ++x) {
                const float h = a.getMagnitude(0, x * per, per) * wave.getHeight() * .5f;
                g.drawVerticalLine(wave.getX() + x, wave.getCentreY() - h, wave.getCentreY() + h + 1);
            }
            g.setColour(juce::Colours::white.withAlpha(.5f));
            for (int s : p.loop->starts)
                g.drawVerticalLine(wave.getX() + int((double) s / a.getNumSamples() * wave.getWidth()), (float) wave.getY(), (float) wave.getBottom());
        } else g.drawText("Drop a loop here", wave, juce::Justification::centred);

        for (int i = 0; i < kSteps; ++i) {
            auto r = stepRect(i);
            const int s = p.pattern[i];
            g.setColour(i == p.playStep ? juce::Colours::white : s < 0 ? juce::Colour(0xff25201a) : accent);
            g.fillRoundedRectangle(r.toFloat(), 4);
            g.setColour(juce::Colours::black);
            if (s >= 0) g.drawText(juce::String(s + 1), r, juce::Justification::centred);
        }
        g.setColour(juce::Colours::white);
        for (int i = 0; i < kKnobs; ++i)
            g.drawText(kNames[i], knobs[i].getX(), knobs[i].getY() - 16, knobs[i].getWidth(), 16, juce::Justification::centred);
    }
    void resized() override {
        int x = 12;
        for (auto* b : { &open, &play, &rnd, &shuffle, &reset }) { b->setBounds(x, 10, 120, 28); x += 128; }
        for (int i = 0; i < kKnobs; ++i) knobs[i].setBounds(12 + i * 92, 310, 92, 95);
    }
    void mouseDown(const juce::MouseEvent& e) override {
        for (int i = 0; i < kSteps; ++i)
            if (stepRect(i).contains(e.getPosition())) {
                const int n = juce::jmax(1, p.numSlices());
                p.pattern[i] = e.mods.isPopupMenu() ? -1 : (p.pattern[i] + 1) % n;
            }
    }
    bool isInterestedInFileDrag(const juce::StringArray&) override { return true; }
    void filesDropped(const juce::StringArray& f, int, int) override { p.load(juce::File(f[0])); repaint(); }
private:
    Processor& p;
    juce::TextButton open { "Choose a loop" }, play { "Play / Stop" }, rnd { "Randomize" }, shuffle { "Slices" }, reset { "Original order" };
    std::array<juce::Slider, kKnobs> knobs;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>, kKnobs> att;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> wave { 12, 48, 736, 150 };
    juce::Rectangle<int> stepRect(int i) const { return { 12 + i * 46, 212, 42, 60 }; }
    void timerCallback() override { repaint(); }
};

juce::AudioProcessorEditor* Processor::createEditor() { return new Editor(*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Processor(); }
