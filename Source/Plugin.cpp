#include "Dsp.h"
using APVTS = juce::AudioProcessorValueTreeState;
using juce::Colour; using R = juce::Rectangle<int>;
namespace db { static float g (float d) { return juce::Decibels::decibelsToGain (d); } }

struct P { const char* id; float lo, hi, def; int x, y, w, h, style; }; // 0 knob, 1 barra, 2 vertical, 3 botón
static const P params[] = {
 {"in",-18,18,0, 50,42,78,78,0}, {"out",-18,18,0, 1488,42,78,78,0}, {"loud",0,18,0, 655,420,302,302,0},
 {"low",-9,9,0, 60,620,122,122,0}, {"mid",-9,9,0, 245,620,122,122,0}, {"high",-9,9,0, 428,620,122,122,0},
 {"lowc",0,1,0, 190,624,24,94,2}, {"midc",0,1,0, 372,624,24,94,2}, {"highc",0,1,0, 556,624,24,94,2},
 {"midf",800,10000,800, 260,575,92,32,1}, {"presence",-1,1,0, 632,724,98,32,1}, {"smooth",0,1,0, 881,724,98,32,1},
 {"thickf",0,1,.5f, 1070,575,92,32,1}, {"tone",0,1,.5f, 1295,575,90,32,1},
 {"thick",0,1,0, 1053,621,123,123,0}, {"thickmix",0,1,.5f, 1186,672,62,62,0}, {"tape",0,1,0, 1279,623,123,123,0},
 {"glow",0,1,0, 1433,623,123,123,0},
 {"calm",0,1,0, 63,831,135,56,1}, {"clean",0,1,0, 243,831,135,56,1}, {"aura",0,1,0, 423,831,135,56,1},
 {"body",0,1,0, 740,831,134,56,1}, {"wide",0,1,0, 1055,832,500,58,1},
 {"silk",0,1,0, 442,575,96,32,3}, {"auto",0,1,0, 47,124,84,28,3}, {"bypass",0,1,0, 1484,124,86,27,3},
 {"unity",0,1,0, 1484,158,86,27,3}, {"dc",0,1,1, 1054,45,46,50,3}, {"tp",0,1,1, 1106,45,46,50,3} };

struct Proc : juce::AudioProcessor {
    juce::UndoManager undo; APVTS state;
    Filt dc, clean, mud, lowS, midP, highS, silk, calm, body, aura, pres, smooth, tone, sideHp, thickLp, glowHp;
    juce::dsp::LinkwitzRileyFilter<float> x1, x2, ap; juce::dsp::Compressor<float> comp[3];
    juce::dsp::Oversampling<float> os { 2, 2, juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple, true, true };
    Limiter lim; Meter meter; juce::dsp::DelayLine<float> dry { 8192 };
    juce::AudioBuffer<float> dryBuf; double sr = 48000; float inG = 1, outG = 1, loudG = 1, env = 0, histPeak = 0, histGr = 1;
    int histCount = 0; std::atomic<int> histPos { 0 }; std::atomic<float> wave[800] {}, gr[800] {};
    juce::ValueTree slots[3]; int slot = 0;

    static APVTS::ParameterLayout layout() {
        APVTS::ParameterLayout l;
        for (auto& p : params) {
            if (p.style == 3) l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { p.id, 1 }, p.id, p.def > 0));
            else l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { p.id, 1 }, p.id, juce::NormalisableRange<float> (p.lo, p.hi), p.def));
        }
        return l;
    }
    Proc() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo()).withOutput ("Out", juce::AudioChannelSet::stereo())),
             state (*this, &undo, "MP2", layout()) {}
    float v (const char* id) const { return state.getRawParameterValue (id)->load(); }

    void update() {
        auto hs = [this] (Filt& f, float hz, float d) { *f.state = Coefs::makeHighShelf (sr, hz, .707f, db::g (d)); };
        auto pk = [this] (Filt& f, float hz, float q, float d) { *f.state = Coefs::makePeakFilter (sr, hz, q, db::g (d)); };
        *dc.state = Coefs::makeHighPass (sr, 10.f);
        *clean.state = Coefs::makeHighPass (sr, 10.f + 22.f * v ("clean"));
        pk (mud, 300, 1.f, -3 * v ("clean"));
        *lowS.state = Coefs::makeLowShelf (sr, 120.f, .707f, db::g (v ("low")));
        pk (midP, v ("midf"), .8f, v ("mid")); hs (highS, 8000, v ("high")); hs (silk, 12000, v ("silk") * 2);
        pk (calm, 3500, 1.4f, -4 * v ("calm")); pk (body, 180, .8f, 3 * v ("body")); hs (aura, 14000, 3 * v ("aura"));
        pk (pres, 4500, .9f, 3 * v ("presence")); hs (smooth, 9000, -3 * v ("smooth"));
        const float t = v ("tone") * 2 - 1; // cálido <-> firme
        if (t < 0) hs (tone, 7000, 2.5f * t); else *tone.state = Coefs::makeLowShelf (sr, 150.f, .707f, db::g (-2.5f * t));
        *sideHp.state = Coefs::makeHighPass (sr, 120.f);
        *thickLp.state = Coefs::makeLowPass (sr, 150.f * std::pow (20.f, v ("thickf")));
        *glowHp.state = Coefs::makeHighPass (sr, 5000.f);
        const char* c[] { "lowc", "midc", "highc" };
        for (int i = 0; i < 3; ++i) { comp[i].setThreshold (-30 * v (c[i])); comp[i].setRatio (1 + 2 * v (c[i])); }
    }
    std::array<Filt*, 16> filters() { return { &dc,&clean,&mud,&lowS,&midP,&highS,&silk,&calm,&body,&aura,&pres,&smooth,&tone,&sideHp,&thickLp,&glowHp }; }

    void prepareToPlay (double rate, int block) override {
        sr = rate; update();
        juce::dsp::ProcessSpec spec { sr, (juce::uint32) block, 2 };
        for (auto* f : filters()) f->prepare (spec);
        for (auto* f : { &x1, &x2, &ap }) f->prepare (spec);
        x1.setCutoffFrequency (150); x2.setCutoffFrequency (3000); ap.setCutoffFrequency (3000);
        ap.setType (juce::dsp::LinkwitzRileyFilterType::allpass);
        for (auto& c : comp) { c.prepare (spec); c.setAttack (20); c.setRelease (150); }
        os.initProcessing ((size_t) block);
        const int look = (int) (sr * 0.002);
        lim.prepare (look * 4 + 1, sr * 4);
        const int latency = look + (int) os.getLatencyInSamples();
        setLatencySamples (latency); dry.prepare (spec); dry.setDelay ((float) latency);
        dryBuf.setSize (2, block); meter.prepare (sr);
        inG = db::g (v ("in")); outG = db::g (v ("out")); loudG = db::g (v ("loud")); env = 0;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override {
        return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override {
        juce::ScopedNoDenormals nd; update();
        const int max = dryBuf.getNumSamples();
        for (int s = 0; s < buf.getNumSamples(); s += max) {
            juce::AudioBuffer<float> part (buf.getArrayOfWritePointers(), 2, s, juce::jmin (max, buf.getNumSamples() - s));
            chunk (part);
        }
    }
    void chunk (juce::AudioBuffer<float>& b) {
        const int n = b.getNumSamples();
        auto* L = b.getWritePointer (0); auto* Rt = b.getWritePointer (1);
        for (int i = 0; i < n; ++i) for (int c = 0; c < 2; ++c) {
            dry.pushSample (c, b.getSample (c, i)); dryBuf.setSample (c, i, dry.popSample (c)); }
        float inDb = v ("in");
        if (v ("auto") > .5f) {
            const float r = .5f * (b.getRMSLevel (0, 0, n) + b.getRMSLevel (1, 0, n));
            if (r > .001f) env += (r * r - env) * (float) (1 - std::exp (-n / (sr * 3)));
            if (env > 0) inDb = juce::jlimit (-12.f, 12.f, -18.f - 10 * std::log10 (env));
        }
        auto ramp = [&] (float& cur, float target) { b.applyGainRamp (0, n, cur, target); cur = target; };
        ramp (inG, db::g (inDb));
        juce::dsp::AudioBlock<float> block (b); juce::dsp::ProcessContextReplacing<float> ctx (block);
        if (v ("dc") > .5f) dc.process (ctx);
        for (auto* f : { &clean,&mud,&lowS,&midP,&highS,&silk,&calm,&body,&aura,&pres,&smooth }) f->process (ctx);

        const float thick = v ("thick") * v ("thickmix"), tape = v ("tape"), glow = v ("glow"), drive = 1 + 3 * tape;
        const bool c0 = v ("lowc") > 0, c1 = v ("midc") > 0, c2 = v ("highc") > 0;
        for (int i = 0; i < n; ++i) for (int c = 0; c < 2; ++c) {
            float low, rest, mid, high;
            x1.processSample (c, b.getSample (c, i), low, rest); x2.processSample (c, rest, mid, high);
            low = ap.processSample (c, low);
            const float a = comp[0].processSample (c, low), m = comp[1].processSample (c, mid), h = comp[2].processSample (c, high);
            b.setSample (c, i, (c0 ? a : low) + (c1 ? m : mid) + (c2 ? h : high));
        }
        juce::AudioBuffer<float> band (2, 1);
        auto one = [&] (Filt& f, float l, float r) { band.setSample (0, 0, l); band.setSample (1, 0, r);
            juce::dsp::AudioBlock<float> bl (band); f.process (juce::dsp::ProcessContextReplacing<float> (bl)); };
        for (int i = 0; i < n; ++i) {
            one (thickLp, L[i], Rt[i]); const float tl = band.getSample (0, 0), tr = band.getSample (1, 0);
            one (glowHp, L[i], Rt[i]); const float gl = band.getSample (0, 0), gr_ = band.getSample (1, 0);
            L[i] += thick * .5f * std::tanh (3 * tl) + glow * .2f * std::tanh (4 * gl);
            Rt[i] += thick * .5f * std::tanh (3 * tr) + glow * .2f * std::tanh (4 * gr_);
            if (tape > 0) { L[i] += tape * (std::tanh (drive * L[i]) / drive - L[i]); Rt[i] += tape * (std::tanh (drive * Rt[i]) / drive - Rt[i]); }
        }
        if (tape > 0) tone.process (ctx);
        const float wide = 1 + v ("wide");
        for (int i = 0; i < n; ++i) { // M/S, graves del lado en mono al ensanchar
            const float m = .5f * (L[i] + Rt[i]); float s = .5f * (L[i] - Rt[i]);
            one (sideHp, s, s); if (wide > 1) s = band.getSample (0, 0) * wide;
            L[i] = m + s; Rt[i] = m - s;
        }
        ramp (loudG, db::g (v ("loud")));
        const float ceil = db::g (-1.f); const bool tp = v ("tp") > .5f; float minGain = 1;
        auto up = os.processSamplesUp (block);
        auto* ul = up.getChannelPointer (0); auto* ur = up.getChannelPointer (1);
        for (size_t i = 0; i < up.getNumSamples(); ++i) {
            const float peak = (tp || i % 4 == 0) ? juce::jmax (std::abs (ul[i]), std::abs (ur[i])) : 0.f;
            minGain = juce::jmin (minGain, lim.process (ul[i], ur[i], peak, ceil));
        }
        os.processSamplesDown (block);
        for (int c = 0; c < 2; ++c) juce::FloatVectorOperations::clip (b.getWritePointer (c), b.getReadPointer (c), -ceil, ceil, n);
        ramp (outG, db::g (v ("unity") > .5f ? -(inDb + v ("loud")) : v ("out")));
        if (v ("bypass") > .5f) for (int c = 0; c < 2; ++c) b.copyFrom (c, 0, dryBuf, c, 0, n);
        for (int i = 0; i < n; ++i) {
            meter.push (L[i], Rt[i]);
            histPeak = juce::jmax (histPeak, std::abs (L[i]), std::abs (Rt[i])); histGr = juce::jmin (histGr, minGain);
            if (++histCount >= (int) (sr / 100)) { const int p = histPos.load(); wave[p] = histPeak; gr[p] = histGr;
                histPos = (p + 1) % 800; histPeak = 0; histGr = 1; histCount = 0; }
        }
    }
    void select (int next) { // memorias A/B/C
        slots[slot] = state.copyState(); slot = next;
        if (slots[slot].isValid()) state.replaceState (slots[slot].createCopy());
    }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Mastering Plan 2"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& d) override { if (auto x = state.copyState().createXml()) copyXmlToBinary (*x, d); }
    void setStateInformation (const void* d, int size) override {
        if (auto x = getXmlFromBinary (d, size)) state.replaceState (juce::ValueTree::fromXml (*x)); }
};

static const Colour gold (0xffffb81c), ink (0xff111111);
struct Look : juce::LookAndFeel_V4 {
    Look() { setColour (juce::TextButton::buttonColourId, Colour (0xff1c160c)); setColour (juce::TextButton::buttonOnColourId, Colour (0xff3a2a06));
             setColour (juce::TextButton::textColourOffId, juce::Colours::white); setColour (juce::TextButton::textColourOnId, gold); }
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s) override {
        auto r = R (x, y, w, h).toFloat().reduced (3); const auto c = r.getCentre(); const float rad = r.getWidth() / 2, a = a0 + pos * (a1 - a0);
        const bool purple = s.getName() == "thickmix", off = s.getName() == "glow" && s.getValue() <= 0;
        g.setColour (Colour (0xffd8d8d8)); g.fillEllipse (r);
        g.setColour (purple ? Colour (0xff8d4f7d) : off ? Colour (0xff666666) : ink); g.fillEllipse (r.reduced (rad * .1f));
        juce::Path arc; arc.addCentredArc (c.x, c.y, rad, rad, 0, a0, a, true);
        g.setColour (gold); g.strokePath (arc, juce::PathStrokeType (4));
        g.setColour (juce::Colours::white); g.drawLine ({ c.getPointOnCircumference (rad * .3f, a), c.getPointOnCircumference (rad * .75f, a) }, 3);
    }
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float, juce::Slider::SliderStyle st, juce::Slider& s) override {
        auto r = R (x, y, w, h).toFloat(); const bool vert = st == juce::Slider::LinearBarVertical; const auto id = s.getName();
        const bool light = vert || id == "midf" || id == "thickf" || id == "tone";
        g.setColour (light ? Colour (0xfff5d283) : ink); g.fillRoundedRectangle (r, 9);
        const float p = (float) s.valueToProportionOfLength (s.getValue()); juce::ignoreUnused (pos);
        g.setColour (light && ! vert ? Colour (0xff8a5a00) : gold);
        if (id == "wide") { g.drawRoundedRectangle (r.withSizeKeepingCentre (160 + p * 320, 40), 20, 4); }
        else if (vert) g.fillRoundedRectangle (r.withTrimmedTop (r.getHeight() * (1 - p)).reduced (3), 6);
        else if (id == "presence" || id == "thickf" || id == "tone") g.fillRect (r.getX() + p * (r.getWidth() - 5), r.getY() + 4, 5.f, r.getHeight() - 8);
        else if (id == "midf") g.fillRoundedRectangle (r.getX() + p * r.getWidth() / 2, r.getY(), r.getWidth() / 2, r.getHeight(), 9);
        else g.fillRoundedRectangle (r.reduced (4).withWidth ((r.getWidth() - 8) * p), 7);
    }
};

struct Canvas : juce::Component, juce::Timer {
    Proc& p; Look look; juce::OwnedArray<juce::Slider> sliders; juce::OwnedArray<juce::TextButton> buttons;
    std::vector<std::unique_ptr<APVTS::SliderAttachment>> sa; std::vector<std::unique_ptr<APVTS::ButtonAttachment>> ba;
    bool bipolar = true, scroll = true;
    juce::TextButton* add (juce::String text, R r, std::function<void()> fn) {
        auto* b = buttons.add (new juce::TextButton (text)); b->setBounds (r); b->onClick = std::move (fn); addAndMakeVisible (b); return b; }
    Canvas (Proc& pr) : p (pr) {
        setLookAndFeel (&look); setSize (1614, 975);
        for (auto& q : params) {
            R r (q.x, q.y, q.w, q.h);
            if (q.style == 3) {
                juce::String t = juce::String (q.id);
                t = t == "silk" ? "Silk" : t.length() == 2 ? t.toUpperCase() : t.substring (0, 1).toUpperCase() + t.substring (1);
                auto* b = add (t, r, {}); b->setClickingTogglesState (true);
                ba.push_back (std::make_unique<APVTS::ButtonAttachment> (p.state, q.id, *b));
            } else {
                auto* s = sliders.add (new juce::Slider (q.id));
                s->setSliderStyle (q.style == 0 ? juce::Slider::RotaryVerticalDrag : q.style == 2 ? juce::Slider::LinearBarVertical : juce::Slider::LinearBar);
                s->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0); s->setPopupDisplayEnabled (true, false, this);
                s->setBounds (r); addAndMakeVisible (s);
                sa.push_back (std::make_unique<APVTS::SliderAttachment> (p.state, q.id, *s));
                s->setNumDecimalPlacesToDisplay (2);
            }
        }
        add ("Undo", { 370,45,55,50 }, [this] { p.undo.undo(); });
        add ("Redo", { 428,45,55,50 }, [this] { p.undo.redo(); });
        for (int i = 0; i < 3; ++i) add (juce::String::charToString ((juce::juce_wchar) ('A' + i)), { 490 + i * 34,45,32,50 }, [this, i] { p.select (i); });
        add ("Bipolar", { 606,137,80,35 }, [this] { bipolar = true; });
        add ("Unipolar", { 692,137,90,35 }, [this] { bipolar = false; });
        add ("Scan", { 802,137,66,35 }, [this] { scroll = false; });
        add ("Scroll", { 874,137,66,35 }, [this] { scroll = true; });
        add ("Reset LUFS", { 1170,45,130,50 }, [this] { p.meter.reset(); });
        startTimerHz (30);
    }
    ~Canvas() override { setLookAndFeel (nullptr); }
    void timerCallback() override { p.undo.beginNewTransaction(); repaint(); }
    void text (juce::Graphics& g, const juce::String& s, int cx, int cy, float size, Colour c) {
        g.setColour (c); g.setFont (juce::Font (juce::FontOptions (size, juce::Font::bold)));
        g.drawText (s, cx - 250, cy - 30, 500, 60, juce::Justification::centred); }
    void paint (juce::Graphics& g) override {
        g.fillAll (Colour (0xff0c0904));
        const int pos = p.histPos.load();
        for (int x = 0; x < 1614; x += 2) {
            int i = x * 800 / 1614; if (scroll) i = (pos + i) % 800;
            const float a = juce::jlimit (0.f, 1.f, (juce::Decibels::gainToDecibels (p.wave[i].load()) + 30) / 30);
            const float h = a * (bipolar ? 160.f : 320.f), base = bipolar ? 375.f : 535.f;
            g.setColour (gold.withAlpha (.8f)); g.fillRect ((float) x, base - h, 2.f, bipolar ? 2 * h : h);
            g.setColour (juce::Colours::white); g.fillRect ((float) x, 212 - juce::Decibels::gainToDecibels (p.gr[i].load()) * 8, 2.f, 2.f);
        }
        for (int i = 0; i < 6; ++i) text (g, juce::String (-6 * i), 30, 198 + i * 66, 17, juce::Colours::white);
        g.setGradientFill ({ Colour (0xffeeeeee), 0, 540, Colour (0xffc4c4c4), 0, 975, false }); g.fillRect (0, 540, 1614, 435);
        g.setColour (Colour (0xffd8d8d8)); g.fillEllipse (648, 412, 316, 316);
        text (g, "Mastering Plan 2", 808, 56, 50, gold);
        text (g, "Flakito Gil", 808, 104, 38, juce::Colours::white);
        text (g, "AI Plugin", 270, 70, 24, gold);
        text (g, "In", 89, 28, 20, juce::Colours::white); text (g, "Out", 1527, 28, 20, juce::Colours::white);
        const float i = p.meter.integrated, pk = p.meter.peak;
        const float values[] { i, p.meter.shortTerm, pk, p.meter.rms, i > -70 ? pk - i : 0 };
        const char* names[] { "LUFS-I", "LUFS-S", "PEAK", "RMS", "PLR" }; const int xs[] { 1048, 1164, 1283, 1394, 1508 };
        for (int k = 0; k < 5; ++k) { text (g, names[k], xs[k], 464, 21, juce::Colours::white);
            text (g, values[k] <= -70 ? "--" : juce::String (values[k], 1), xs[k], 500, 28, juce::Colours::white); }
        text (g, "CRUSH", 77, 464, 20, juce::Colours::white); text (g, "OPTIMAL", 325, 464, 20, juce::Colours::white); text (g, "SAFE", 580, 464, 20, juce::Colours::white);
        g.setColour (juce::Colours::white); g.drawRect (70, 484, 511, 36, 2);
        if (i > -70) { const float w = juce::jlimit (0.f, 1.f, (pk - i - 5) / 12) * 507; g.fillRect (72.f, 486.f, w, 32.f); }
        struct T { const char* s; int x, y; };
        for (auto t : { T {"Low",121,768}, {"Mid",307,768}, {"High",489,768}, {"C",202,734}, {"C",384,734}, {"C",568,734},
              {"Presence",681,772}, {"Loud",806,769}, {"Smooth",930,772}, {"Thick",1115,769}, {"Tape",1340,769}, {"Glow",1494,769},
              {"Calm",130,915}, {"Clean",310,915}, {"Aura",491,915}, {"Body",807,916}, {"Wide",1307,916},
              {"800",238,590}, {"10k",372,590}, {"lo",1056,590}, {"hi",1175,590}, {"warm",1263,590}, {"tight",1410,590} })
            text (g, t.s, t.x, t.y, 21, ink);
    }
};

struct Editor : juce::AudioProcessorEditor {
    Canvas canvas;
    Editor (Proc& p) : AudioProcessorEditor (p), canvas (p) {
        addAndMakeVisible (canvas); setResizable (true, true); setResizeLimits (807, 488, 2421, 1463);
        getConstrainer()->setFixedAspectRatio (1614.0 / 975.0); setSize (1210, 731); }
    void resized() override { canvas.setTransform (juce::AffineTransform::scale (getWidth() / 1614.f)); }
};
juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
