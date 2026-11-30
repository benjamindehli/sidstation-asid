#include "AsidProcessor.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "AsidEditor.h"

using namespace sidstation;

namespace {
juce::AudioParameterInt *intParam(const char *id, const char *name, int lo,
                                  int hi, int def) {
  return new juce::AudioParameterInt(juce::ParameterID{id, 1}, name, lo, hi,
                                     def);
}

// Approximate 6581 envelope release time in ms (full-level to zero) per release
// nibble 0..15. Used to tell whether a just-released note is still ringing when
// a new note attacks, which is when the ADSR bug bites and a hard restart is
// worth it.
double sidReleaseMs(int r) {
  static const double t[16] = {6,   24,  48,   72,   114,  168,  204,   240,
                               300, 750, 1500, 2400, 3000, 9000, 15000, 24000};
  return t[r < 0 ? 0 : (r > 15 ? 15 : r)];
}
} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout
AsidProcessor::makeLayout() {
  juce::AudioProcessorValueTreeState::ParameterLayout layout;
  using Choice = juce::AudioParameterChoice;

  // Which SID voice this instance drives. Saved per instance.
  layout.add(std::make_unique<Choice>(
      juce::ParameterID{"asidVoice", 1}, "SID Voice",
      juce::StringArray{"Voice 1", "Voice 2", "Voice 3"}, 0));

  // Per-voice waveform: the SID's four waveforms combine (their outputs are
  // logically ANDed), so these are four independent toggles. Sawtooth on by
  // default matches the player's default voice. On the 6581, noise mixed with
  // another waveform locks the other waveforms, so it is treated as exclusive
  // in waveBits().
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"waveTri", 1}, "Triangle", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"waveSaw", 1}, "Sawtooth", true));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"wavePulse", 1}, "Pulse", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"waveNoise", 1}, "Noise", false));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("attack", "Attack", 0, 15, 0)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("decay", "Decay", 0, 15, 0)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("sustain", "Sustain", 0, 15, 15)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("release", "Release", 0, 15, 0)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("pulseWidth", "Pulse Width", 0, 4095, 2048)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("coarse", "Coarse Tune", -24, 24, 0)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("fine", "Fine Tune", -50, 50, 0)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("pitchBendRange", "Pitch Bend Range", 0, 24, 2)));
  // Portamento: glide time in ms (0 = off), trigger, and stepped/smooth type.
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("portaTime", "Portamento", 0, 2000, 0)));
  layout.add(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{"portaTrigger", 1}, "Portamento Trigger",
      juce::StringArray{"Legato", "Always"}, 0));
  layout.add(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{"portaType", 1}, "Portamento Type",
      juce::StringArray{"Smooth", "Stepped"}, 0));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"sync", 1}, "Sync", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"ring", 1}, "Ring Mod", false));
  // TEST bit: holds the oscillator in reset (silent) while on. Advanced.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"test", 1}, "Test (osc reset)", false));

  // Shared across all three voices (one physical SID filter and master volume).
  // Filter routing is per voice (filt1/2/3) but shared, so any instance can
  // route any voice. Filter mode bits (LP/BP/HP) combine, as the SID allows.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"filt1", 1}, "Filter Voice 1", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"filt2", 1}, "Filter Voice 2", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"filt3", 1}, "Filter Voice 3", false));
  // External audio input through the filter (4th bit of the routing nibble).
  // Shared.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"filtExt", 1}, "Filter External In", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"modeLP", 1}, "Filter Low Pass", true));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"modeBP", 1}, "Filter Band Pass", false));
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"modeHP", 1}, "Filter High Pass", false));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("cutoff", "Cutoff", 0, 2047, 2047)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("resonance", "Resonance", 0, 15, 0)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("volume", "Volume", 0, 15, 15)));
  // Disconnects voice 3 from the output while it keeps running, so it can be
  // used purely as a ring/sync modulation source ($18 bit 7). Shared, only
  // affects V3.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"voice3off", 1}, "Voice 3 Silent", false));
  // Milliseconds added to each note's scheduled play time, to line the
  // hardware sound up with the DAW's audio output. Shared by all instances.
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("latency", "Output Latency", 0, 500, 0)));

  // Modulation: one plugin-side LFO per target (the SID has none). Pitch and
  // pulse width are per voice; cutoff is the one shared filter. Depth 0 = off.
  auto addLfo = [&layout](const juce::String &prefix,
                          const juce::String &name) {
    using C = juce::AudioParameterChoice;
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{prefix + "On", 1}, name + " On", false));
    layout.add(std::make_unique<C>(
        juce::ParameterID{prefix + "Shape", 1}, name + " Shape",
        juce::StringArray{"Sine", "Triangle", "Saw Up", "Saw Down", "Square",
                          "Sample & Hold", "Random"},
        0));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{prefix + "Sync", 1}, name + " Sync", false));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID{prefix + "Rate", 1}, name + " Rate",
        juce::NormalisableRange<float>(0.05f, 20.0f, 0.0f, 0.35f), 2.0f));
    layout.add(std::make_unique<C>(juce::ParameterID{prefix + "Div", 1},
                                   name + " Division", divisionChoices(), 2));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID{prefix + "Depth", 1}, name + " Depth", 0, 100, 50));
    // Mod-wheel control (depth becomes the maximum, scaled by the wheel) and a
    // fade-in delay in ms that ramps the LFO up on each note trigger.
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{prefix + "Wheel", 1}, name + " Mod Wheel", false));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID{prefix + "Delay", 1}, name + " Delay", 0, 4000, 0));
  };
  addLfo("pitchLfo", "Pitch LFO");
  addLfo("pwLfo", "PW LFO");
  addLfo("cutLfo", "Cutoff LFO");

  // One modulation clock for the whole voice: every source (LFOs, glide,
  // wavetable) is sampled on this tick and sent in a single combined ASID
  // frame, so the frame rate stays within what the SidStation applies per SID
  // frame. PAL 50 Hz is the native SID rate; Smooth over-sends and can drop.
  layout.add(std::make_unique<Choice>(
      juce::ParameterID{"modRate", 1}, "Mod Rate",
      juce::StringArray{"Eco 25 Hz", "PAL 50 Hz", "NTSC 60 Hz", "HiFi 100 Hz"},
      1));

  // Tempo the BPM-synced LFOs lock to in the standalone app, or in a host that
  // reports no tempo. A host that reports a tempo supplies the BPM, and this
  // one is ignored then. Saved per instance.
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("bpm", "Tempo (BPM)", 20, 300, 120)));

  // Wavetable: a per-voice table stepped once per PAL frame (~50 Hz), the SID
  // "waveform table" done in software. Each of the 8 steps sets a waveform and
  // an arpeggio offset; the table advances every `wtSpeed` frames and loops.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"wtOn", 1}, "Wavetable On", false));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("wtSpeed", "WT Rate", 1, 16, 2))); // id kept, label follows the
                                                  // UI's Rate knob
  // Tempo sync: the step lasts a note division, so an arpeggio table stays in
  // time when the tempo changes. Named TempoSync, because the name Sync already
  // belongs to wtSync0..7, the per-step SID hard-sync bits. The table still
  // restarts from step 0 on each note-on, which is how tracker tables and
  // arpeggiators behave.
  layout.add(std::make_unique<juce::AudioParameterBool>(
      juce::ParameterID{"wtTempoSync", 1}, "WT Tempo Sync", false));
  layout.add(std::make_unique<Choice>(juce::ParameterID{"wtDiv", 1},
                                      "WT Division", divisionChoices(), 6));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("wtLength", "WT Length", 1, kWtSteps, 1)));
  layout.add(std::unique_ptr<juce::AudioParameterInt>(
      intParam("wtLoop", "WT Loop", 0, kWtSteps - 1, 0)));
  // Each step's waveform is combinable toggles, like the oscillator (noise is
  // exclusive in wtStepWaveBits). Triangle on by default matches the old
  // default.
  for (int i = 0; i < kWtSteps; ++i) {
    const juce::String s(i), n(i + 1);
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtTri" + s, 1}, "WT Tri " + n, true));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtSaw" + s, 1}, "WT Saw " + n, false));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtPulse" + s, 1}, "WT Pulse " + n, false));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtNoise" + s, 1}, "WT Noise " + n, false));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtSync" + s, 1}, "WT Sync " + n, false));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtRing" + s, 1}, "WT Ring " + n, false));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID{"wtTest" + s, 1}, "WT Test " + n, false));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID{"wtPw" + s, 1}, "WT Pulse Width " + n, 0, 4095,
        2048));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        juce::ParameterID{"wtArp" + s, 1}, "WT Arp " + n, -24, 24, 0));
  }
  return layout;
}

// Resolves every parameter the audio thread reads into a raw-value pointer,
// once. All the juce::String work and map lookups happen here, on the message
// thread, at construction. A jassert catches an unknown id, which
// would otherwise leave that parameter silently reading 0 for the life of the
// instance.
void AsidProcessor::buildParamPtrs() {
  auto at = [this](const juce::String &id) {
    auto *p = apvts.getRawParameterValue(id);
    jassert(p != nullptr); // id typo, or a parameter missing from makeLayout()
    return p;
  };

  pp.asidVoice = at("asidVoice");
  pp.waveTri = at("waveTri");
  pp.waveSaw = at("waveSaw");
  pp.wavePulse = at("wavePulse");
  pp.waveNoise = at("waveNoise");
  pp.attack = at("attack");
  pp.decay = at("decay");
  pp.sustain = at("sustain");
  pp.release = at("release");
  pp.pulseWidth = at("pulseWidth");
  pp.coarse = at("coarse");
  pp.fine = at("fine");
  pp.pitchBendRange = at("pitchBendRange");
  pp.portaTime = at("portaTime");
  pp.portaTrigger = at("portaTrigger");
  pp.portaType = at("portaType");
  pp.sync = at("sync");
  pp.ring = at("ring");
  pp.test = at("test");
  pp.filt1 = at("filt1");
  pp.filt2 = at("filt2");
  pp.filt3 = at("filt3");
  pp.filtExt = at("filtExt");
  pp.modeLP = at("modeLP");
  pp.modeBP = at("modeBP");
  pp.modeHP = at("modeHP");
  pp.voice3off = at("voice3off");
  pp.cutoff = at("cutoff");
  pp.resonance = at("resonance");
  pp.volume = at("volume");
  pp.latency = at("latency");
  pp.modRate = at("modRate");
  pp.bpm = at("bpm");
  pp.wtOn = at("wtOn");
  pp.wtSpeed = at("wtSpeed");
  pp.wtTempoSync = at("wtTempoSync");
  pp.wtDiv = at("wtDiv");
  pp.wtLength = at("wtLength");
  pp.wtLoop = at("wtLoop");

  // The three LFO targets share one parameter naming scheme, as do the
  // wavetable steps, so build those ids from their prefix.
  const char *lfoPrefix[3] = {"pitchLfo", "pwLfo", "cutLfo"};
  ParamPtrs::Lfo *lfos[3] = {&pp.pitchLfo, &pp.pwLfo, &pp.cutLfo};
  for (int i = 0; i < 3; ++i) {
    const juce::String p(lfoPrefix[i]);
    lfos[i]->on = at(p + "On");
    lfos[i]->shape = at(p + "Shape");
    lfos[i]->sync = at(p + "Sync");
    lfos[i]->rate = at(p + "Rate");
    lfos[i]->div = at(p + "Div");
    lfos[i]->depth = at(p + "Depth");
    lfos[i]->wheel = at(p + "Wheel");
    lfos[i]->delay = at(p + "Delay");
  }
  for (int i = 0; i < kWtSteps; ++i) {
    const juce::String n(i);
    auto &s = pp.wt[i];
    s.tri = at("wtTri" + n);
    s.saw = at("wtSaw" + n);
    s.pulse = at("wtPulse" + n);
    s.noise = at("wtNoise" + n);
    s.sync = at("wtSync" + n);
    s.ring = at("wtRing" + n);
    s.test = at("wtTest" + n);
    s.pw = at("wtPw" + n);
    s.arp = at("wtArp" + n);
  }
}

double AsidProcessor::lfoAmount(const ParamPtrs::Lfo &ids, double nowMs) const {
  double amt = paramInt(ids.depth) / 100.0;
  if (paramInt(ids.wheel))
    amt *= modWheelValue / 127.0; // wheel scales depth
  const int delayMs = paramInt(ids.delay);
  if (delayMs > 0)
    amt *= juce::jlimit(0.0, 1.0, (nowMs - noteOnMs) / delayMs); // fade in
  return amt;
}

void AsidProcessor::updatePitchOffset() {
  // Pitch wheel: 14-bit, centre 8192, mapped to +-pitchBendRange semitones.
  const double bend =
      (pitchWheelValue - 8192) / 8192.0 * paramInt(pp.pitchBendRange);
  asidPlayer.setPitchOffset(paramInt(pp.coarse) + paramInt(pp.fine) / 100.0 +
                            bend);
}

void AsidProcessor::applyControlChanges(int voice, bool forceAll) {
  if (voice != sent.voice) {
    forceAll = true;
    sent.voice = voice;
  }
  if (!forceAll) {
    const double nowMs = juce::Time::getMillisecondCounterHiRes();
    if (nowMs - lastControlMs < kControlIntervalMs)
      return; // coalesce rapid knob drags
    lastControlMs = nowMs;
  }
  auto flush = [&](const Bytes &f) {
    if (!f.empty()) {
      sendAsid(f);
      sendAsid(f);
    } // send twice to apply
  };

  // The wavetable owns the waveform register while it runs; leave it alone
  // then.
  const int wave = waveBits();
  if (!wtOwnsWave && (forceAll || wave != sent.wave)) {
    sent.wave = wave;
    flush(asidPlayer.setWaveform(voice, static_cast<Byte>(wave)));
  }
  const int s = paramInt(pp.sustain), rel = paramInt(pp.release);
  const int a = paramInt(pp.attack);
  // Notes go missing on the unit as decay and sustain rise, worst with both
  // at 15. The root cause is unknown, and a chip limitation is unproven: the
  // SidStation's own mode, outside ASID, plays high decay + sustain cleanly, so
  // the fault may well be in how this plugin sequences the ASID register writes
  // - the conditional hard restart in scheduleNotes keys off release alone and
  // ignores decay, which is one place to look. Until then this is a targeted
  // workaround: at full sustain the decay is inaudible anyway (it "decays" from
  // the peak to the peak), so send 0 and keep the failure out of the one case
  // where dropping the decay is inaudible. The editor greys the knob to match
  // but leaves the parameter alone, so the user's value survives.
  const int d = (s == 15) ? 0 : paramInt(pp.decay);
  if (forceAll || a != sent.attack || d != sent.decay) {
    sent.attack = a;
    sent.decay = d;
    flush(asidPlayer.setAttackDecay(voice, a, d));
  }
  if (forceAll || s != sent.sustain || rel != sent.release) {
    sent.sustain = s;
    sent.release = rel;
    flush(asidPlayer.setSustainRelease(voice, s, rel));
  }
  const int pw = paramInt(pp.pulseWidth);
  // Skip the static pulse width while the LFO or the wavetable drives it.
  if (!lfoOwnedPw && !wtOwnsWave && (forceAll || pw != sent.pw)) {
    sent.pw = pw;
    flush(asidPlayer.setPulseWidth(voice, pw));
  }
  const int coarse = paramInt(pp.coarse), fine = paramInt(pp.fine),
            bendRange = paramInt(pp.pitchBendRange);
  if (forceAll || coarse != sent.coarse || fine != sent.fine ||
      bendRange != sent.bendRange) {
    sent.coarse = coarse;
    sent.fine = fine;
    sent.bendRange = bendRange;
    updatePitchOffset(); // coarse + fine + current pitch-wheel bend
    flush(asidPlayer.setPitchMod(voice,
                                 0.0)); // retune a held note (empty if none)
  }
  // Skip the static sync/ring while the wavetable drives them per step.
  const int sync = paramInt(pp.sync);
  if (!wtOwnsWave && (forceAll || sync != sent.sync)) {
    sent.sync = sync;
    flush(asidPlayer.setSync(voice, sync != 0));
  }
  const int ring = paramInt(pp.ring);
  if (!wtOwnsWave && (forceAll || ring != sent.ring)) {
    sent.ring = ring;
    flush(asidPlayer.setRing(voice, ring != 0));
  }
  // TEST bit holds the oscillator in reset while on. The wavetable can drive it
  // per step, so skip the static write while the table owns the voice.
  const int test = paramInt(pp.test);
  if (!wtOwnsWave && (forceAll || test != sent.test)) {
    sent.test = test;
    flush(asidPlayer.setTest(voice, test != 0));
  }
  // Filter routing (3 shared voice bits) and resonance both live in register
  // 0x17. Routing and resonance are shared, so only the instance where the
  // value actually changed sends it (a synced-in echo is skipped).
  const int routing = routingMask();
  const int res = paramInt(pp.resonance);
  bool reg17dirty = false;
  // echo*.exchange(-1) consumes the one-shot echo: a synced-in value is skipped
  // once, and a later user edit to that same value still goes out.
  if (forceAll || routing != sent.routing) {
    sent.routing = routing;
    shared().routing.store(routing);
    if (forceAll || routing != echoRouting.exchange(-1))
      reg17dirty = true;
  }
  if (forceAll || res != sent.resonance) {
    sent.resonance = res;
    if (forceAll || res != echoResonance.exchange(-1))
      reg17dirty = true;
  }
  bool globalSent = false;
  if (reg17dirty) {
    flush(asidPlayer.setResonanceRouting(res, routing));
    globalSent = true;
  }

  // Shared filter and volume: only the instance that changed the value sends
  // it. The others share the one physical filter, so they stay off the wire.
  const int cutoff = paramInt(pp.cutoff);
  if (forceAll || cutoff != sent.cutoff) {
    sent.cutoff = cutoff;
    // Skip while an LFO is sweeping the shared cutoff, or they fight.
    const bool cutoffFree = !shared().cutoffModActive();
    if (cutoffFree && (forceAll || cutoff != echoCutoff.exchange(-1))) {
      flush(asidPlayer.setCutoff(cutoff));
      globalSent = true;
    }
  }
  const int mode = modeMask();
  if (forceAll || mode != sent.mode) {
    sent.mode = mode;
    // Translate the logical LP/BP/HP mask to the SID mode bits (combinable).
    const Byte modeBits = static_cast<Byte>(
        (mode & 1 ? sid::kLowPass : 0) | (mode & 2 ? sid::kBandPass : 0) |
        (mode & 4 ? sid::kHighPass : 0) | (mode & 8 ? sid::kVoice3Off : 0));
    if (forceAll || mode != echoMode.exchange(-1)) {
      flush(asidPlayer.setFilterMode(modeBits));
      globalSent = true;
    }
  }
  const int vol = paramInt(pp.volume);
  if (forceAll || vol != sent.volume) {
    sent.volume = vol;
    if (forceAll || vol != echoVolume.exchange(-1)) {
      flush(asidPlayer.setVolume(vol));
      globalSent = true;
    }
  }
  // The shared filter/volume registers sit outside the per-tick modulation
  // stream. On the one-message-late unit only a following frame commits a
  // change, so a change made while this voice is idle "sticks" until the next
  // edit. A settle frame (a harmless re-write) pushes the pending register
  // through now.
  if (globalSent && asidPlayer.currentNoteOf(voice) < 0)
    flush(asidPlayer.settleFrame(voice));
}

double AsidProcessor::sampleLfo(sidstation::Lfo &lfo, const ParamPtrs::Lfo &ids,
                                double dt, bool playing, double ppq,
                                double bpm) {
  lfo.setShape(static_cast<sidstation::LfoShape>(
      juce::jlimit(0, 6, paramInt(ids.shape))));
  if (paramInt(ids.sync) != 0) {
    const double beats = beatsForDivision(paramInt(ids.div));
    if (playing)
      lfo.setPhase(ppq / beats); // locked to the song
    else
      lfo.advance(dt, (bpm / 60.0) /
                          beats); // free-run at the synced rate when stopped
  } else {
    lfo.advance(dt, static_cast<double>(paramFloat(ids.rate)));
  }
  return lfo.value(); // bipolar [-1, 1]
}

// Every modulation source runs on one clock and its register changes go out in
// a single combined ASID frame per tick, so the SidStation (which applies ~one
// ASID update per SID frame) gets at most as many frames as it can use. Running
// many mods with separate frames overran that limit and starved some registers.
void AsidProcessor::updateModulation(int voice, bool blockHasNotes) {
  using sidstation::SidState;
  const int base = SidState::voiceBase(voice);

  bool playing = false, hostHasBpm = false;
  double ppq = 0.0, bpm = 120.0, blockPlayheadMs = 0.0;
  if (auto *ph = getPlayHead()) {
    if (const auto pos = ph->getPosition()) {
      playing = pos->getIsPlaying();
      if (const auto q = pos->getPpqPosition())
        ppq = *q;
      if (const auto b = pos->getBpm(); b && *b > 0.0) {
        bpm = *b;
        hostHasBpm = true;
      }
      const double srr = juce::jmax(1.0, getSampleRate());
      if (const auto s = pos->getTimeInSamples())
        blockPlayheadMs = *s * 1000.0 / srr;
      else if (const auto t = pos->getTimeInSeconds())
        blockPlayheadMs = *t * 1000.0;
    }
  }
  // Standalone (or a host that reports no tempo): lock the synced LFOs to the
  // user BPM param. Expose the host BPM to the editor: 0 means "none", so it
  // shows an editable field; a positive value is the fixed host tempo it
  // displays read-only.
  const bool useParamBpm = wrapperType == wrapperType_Standalone || !hostHasBpm;
  if (useParamBpm)
    bpm = static_cast<double>(paramInt(pp.bpm));
  hostBpmValue.store(useParamBpm ? 0.0 : bpm, std::memory_order_relaxed);
  // On the block where the transport just stopped, scheduleNotes releases the
  // held note. Streaming this voice's control register here would carry the
  // still-high gate and, scheduled at now+latency, land after that release and
  // re-gate the voice (with two voices the per-instance timing differs, so one
  // hangs). Skip it.
  const bool modStopTransition = !playing && lastModPlaying;
  lastModPlaying = playing ? 1 : 0;
  // Modulation plays on the same aligned timeline as the notes, so on an
  // ahead-rendered track the pitch/PW stream stays in time with the note it
  // belongs to. Stopped: now. Playing: the block's playhead mapped to wall
  // time.
  const double nowMs = juce::Time::getMillisecondCounterHiRes();
  double sendTimeMs = nowMs + static_cast<double>(paramInt(pp.latency));
  if (playing) {
    const double aligned = blockPlayheadMs - shared().playOffset() +
                           static_cast<double>(paramInt(pp.latency));
    const double ahead = aligned - nowMs;
    if (ahead >= -50.0 && ahead <= kMaxScheduleAheadMs)
      sendTimeMs = aligned;
  }

  const int curNote = asidPlayer.currentNoteOf(voice);

  // Park the envelope once the fade has finished (see parkAtMs). Checked on
  // every block, including the blocks between modulation ticks, and before the
  // idle early-return below - an idle voice, with every modulator off, is
  // exactly the one that needs parking. The frames are the same pair the
  // pre-roll drain uses: fast release, then the write that commits it. Both
  // leave the stored registers as they are, so the next note-on restores the
  // real release, which it always writes as part of its attack frame.
  if (parkPending && curNote < 0 && nowMs >= parkAtMs) {
    parkPending = false;
    for (const auto &f : asidPlayer.hardRestartFrames(voice))
      sendAsid(f);
  }

  // A released note is still sounding: the gate is low but the envelope is
  // still fading, audibly, until releaseTailUntilMs. Everything that has to
  // keep playing through that fade keys off this - the pitch stream further
  // down, and the wavetable, which would otherwise stop on whatever step the
  // release landed on while the vibrato carried on moving.
  const bool releasing =
      curNote < 0 && releaseTailNote >= 0.0 && nowMs < releaseTailUntilMs;

  // Ownership and active-state bookkeeping (every block, so hand-offs are
  // prompt).
  const bool wtOn = paramInt(pp.wtOn) != 0;
  const bool wtActive = wtOn && (curNote >= 0 || releasing);
  if (wtActive)
    wtPlayer.configure(paramInt(pp.wtLength), paramInt(pp.wtLoop),
                       paramInt(pp.wtSpeed));
  else {
    wtPlayer.stop();
    wtArp = 0;
    wtStepDisplay.store(-1, std::memory_order_relaxed); // -1: table stopped
  }
  // Hand the waveform / sync / ring / pulse-width registers back to the static
  // controls when the wavetable is switched off (its on->off edge), whether a
  // note is playing or the voice is silent, so the SID leaves the last table
  // waveform at once. This happens on the switch-off edge alone. On a note
  // release the envelope is still sounding, so the table plays on through the
  // fade.
  // sent.*=-1 forces applyControlChanges to resend the oscillator settings.
  if (lastWtOn && !wtOn) {
    sent.wave = sent.sync = sent.ring = sent.pw = sent.test = -1;
  }
  lastWtOn = wtOn;
  wtOwnsWave = wtActive;

  const int pwDepth = paramInt(pp.pwLfo.depth);
  // PW mod only matters when the pulse waveform actually sounds (noise would
  // suppress it), and the wavetable takes over pulse width while it plays.
  const bool pwOn = paramInt(pp.pwLfo.on) && pwDepth > 0 &&
                    paramInt(pp.wavePulse) && !paramInt(pp.waveNoise) &&
                    !wtActive;
  if (!pwOn && lfoOwnedPw)
    sent.pw = -1;
  lfoOwnedPw = pwOn;

  const int cutDepth = paramInt(pp.cutLfo.depth);
  // Only modulate the shared cutoff when at least one voice is actually routed
  // through the filter. The cutoff affects filtered voices only, so with an
  // empty routing the stream would be wasted MIDI bandwidth. Routing is shared,
  // so a routed voice of any instance counts.
  const bool filterInUse = routingMask() != 0;
  if (paramInt(pp.cutLfo.on) && cutDepth > 0 && filterInUse)
    shared().claimCutoffMod(this);
  else
    shared().releaseCutoffMod(this);
  const bool cutOn =
      cutDepth > 0 && filterInUse && shared().isCutoffModOwner(this);
  if (!cutOn && lfoOwnedCutoff)
    sent.cutoff = -1;
  lfoOwnedCutoff = cutOn;

  const int portaTimeMs = paramInt(pp.portaTime);
  const int pitchDepth = paramInt(pp.pitchLfo.depth);
  const bool vibratoOn = paramInt(pp.pitchLfo.on) && pitchDepth > 0;

  bool gliding = false;
  if (curNote >= 0) {
    if (glidePitch < 0.0)
      glidePitch = curNote;
    gliding = portaTimeMs > 0 && std::abs(glidePitch - curNote) > 0.01;
  }
  // Stream this voice's frequency every tick whenever a note is sounding,
  // modulated or plain. A quiet voice needs the steady flow both so it keeps
  // its share of frames beside a busy voice and, as testing showed, so a glide
  // plays correctly (it depends on the continuous stream through its held
  // portions as well as the sliding part). Dropping this to modulating-only
  // broke glide playback.
  //
  // It also keeps running through the release (see `releasing` above): the gate
  // is low but the envelope is still fading, and stopping the stream there
  // froze the tail at whatever pitch the vibrato last wrote, so a released note
  // faded out detuned.
  const bool pitchOn = curNote >= 0 || releasing;
  const bool anyMod = pitchOn || pwOn || cutOn || wtActive;

  // Frequency/pulse writes skip a note-event block, since a write landing on
  // one is the stuck note. Idle while anyMod is false, zeroing the clock so the
  // next active tick starts with a fresh dt (else a resumed glide leaps).
  const double interval = modIntervalForRate(paramInt(pp.modRate));
  if (blockHasNotes || !anyMod || modStopTransition) {
    modTickMs = 0.0;
    return;
  }
  if (modTickMs > 0.0 && nowMs - modTickMs < interval)
    return;
  double dt = (modTickMs <= 0.0)
                  ? interval
                  : juce::jmin(nowMs - modTickMs, 4.0 * interval);
  dt /= 1000.0;
  modTickMs = nowMs;

  const auto &sid = asidPlayer.state();
  std::vector<sidstation::SidWrite> writes;
  auto addReg = [&](int reg) {
    writes.push_back({static_cast<sidstation::Byte>(reg), sid.reg[reg]});
  };

  // Wavetable: apply the current step's waveform, then advance for the next
  // tick (wtSpeed counts ticks, or the step lasts a note division when tempo
  // sync is on). Its arpeggio folds into the pitch below.
  if (wtActive) {
    if (const int step = wtPlayer.currentStep(); step >= 0 && step < kWtSteps) {
      const auto &sp = pp.wt[step];
      // Waveform + Sync + Ring share the control register; Pulse Width has its
      // own. The wavetable drives all of them per step while it plays.
      asidPlayer.setWaveform(
          voice, static_cast<sidstation::Byte>(wtStepWaveBits(step)));
      asidPlayer.setSync(voice, paramInt(sp.sync) != 0);
      asidPlayer.setRing(voice, paramInt(sp.ring) != 0);
      asidPlayer.setTest(voice, paramInt(sp.test) != 0);
      asidPlayer.setPulseWidth(voice, paramInt(sp.pw));
      addReg(base + 2);
      addReg(base + 3);
      wtArp = paramInt(sp.arp);
      wtStepDisplay.store(step, std::memory_order_relaxed); // for the editor
    }
    // Tempo sync clocks the step by elapsed time. Step boundaries still land
    // on modulation ticks only, so a step is quantised to 10-40 ms depending
    // on Mod Rate. The player carries the remainder, so that shows up as
    // jitter on a boundary while the long-run timing stays exact.
    if (paramInt(pp.wtTempoSync) != 0)
      wtPlayer.advanceSeconds(dt, (bpm / 60.0) /
                                      beatsForDivision(paramInt(pp.wtDiv)));
    else
      wtPlayer.advanceFrame();
  }

  // Pitch: portamento glide + vibrato + wavetable arpeggio, one frequency
  // value. Written as an absolute note so the release tail, where curNote is
  // -1, can use the same path and keep its vibrato moving.
  if (pitchOn) {
    double soundingNote;
    if (curNote >= 0) {
      if (gliding) {
        const double step =
            (12.0 / (portaTimeMs / 1000.0)) * dt; // ms per octave
        if (glidePitch < curNote)
          glidePitch =
              std::min(static_cast<double>(curNote), glidePitch + step);
        else
          glidePitch =
              std::max(static_cast<double>(curNote), glidePitch - step);
      }
      soundingNote = (paramInt(pp.portaType) == 1)
                         ? std::round(glidePitch)
                         : glidePitch; // stepped glide
    } else {
      soundingNote =
          releaseTailNote; // fading: pitch is fixed, vibrato still moves
    }
    const double vibrato =
        vibratoOn ? sampleLfo(pitchStream, pp.pitchLfo, dt, playing, ppq, bpm) *
                        lfoAmount(pp.pitchLfo, nowMs) * 12.0
                  : 0.0;
    asidPlayer.setPitchTo(voice, soundingNote + vibrato + wtArp);
    addReg(base + 0);
    addReg(base + 1);
  }

  if (pwOn) {
    const double v = sampleLfo(pwStream, pp.pwLfo, dt, playing, ppq, bpm);
    asidPlayer.setPulseWidth(
        voice, juce::jlimit(0, 4095,
                            paramInt(pp.pulseWidth) +
                                static_cast<int>(
                                    v * lfoAmount(pp.pwLfo, nowMs) * 2047.0)));
    addReg(base + 2);
    addReg(base + 3);
  }

  if (cutOn) {
    const double v = sampleLfo(cutStream, pp.cutLfo, dt, playing, ppq, bpm);
    asidPlayer.setCutoff(juce::jlimit(
        0, 2047,
        paramInt(pp.cutoff) +
            static_cast<int>(v * lfoAmount(pp.cutLfo, nowMs) * 2047.0)));
    addReg(21); // cutoff low/high (registers 21, 22)
    addReg(22);
  }

  if (writes.empty())
    return;
  // This voice's control register goes last (highest slot), so on the
  // one-message-late unit it is the deferred write and everything before it
  // (this voice's freq/pw) flushes inside the frame. It also carries the
  // wavetable waveform when active. One frame per voice, each stamped with that
  // voice's own aligned time, so a voice rendered ahead stays in sync (a
  // single combined frame carries one time only, which brings the double
  // trigger back when Logic runs voices at different times).
  addReg(base + 4);
  sendAsid(sidstation::encodeAsidUpdate(writes), sendTimeMs);
}

namespace {
// One step in the history: the normalised values of everything that moved in
// one edit.
class ParameterEdit final : public juce::UndoableAction {
public:
  struct Change {
    juce::RangedAudioParameter *param;
    float before, after;
  };

  explicit ParameterEdit(std::vector<Change> movedIn)
      : moved(std::move(movedIn)) {}

  // The first call only marks the step as pushed, since a step is pushed after
  // its change has already happened. A redo writes the values.
  bool perform() override {
    if (std::exchange(pushed, true))
      apply(&Change::after);
    return true;
  }

  bool undo() override {
    apply(&Change::before);
    return true;
  }

  int getSizeInUnits() override { return (int)(moved.size() * sizeof(Change)); }

private:
  // Each value inside a gesture of its own, so a host that records automation
  // sees an edit, as it would from the control.
  void apply(float Change::*which) {
    for (const auto &change : moved) {
      change.param->beginChangeGesture();
      change.param->setValueNotifyingHost(change.*which);
      change.param->endChangeGesture();
    }
  }

  std::vector<Change> moved;
  bool pushed = false;
};
} // namespace

static const char *kSharedIds[] = {
    "cutoff", "resonance", "volume", "latency", "modRate", "filt1",    "filt2",
    "filt3",  "filtExt",   "modeLP", "modeBP",  "modeHP",  "voice3off"};

AsidProcessor::AsidProcessor()
    : juce::AudioProcessor(BusesProperties().withOutput(
          "Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "ASID", makeLayout()) {
  buildParamPtrs(); // before anything reads a parameter
  for (const char *id : kSharedIds)
    apvts.addParameterListener(id, this);
  // Track this instance's voice so the editor can mark/block voices already in
  // use.
  apvts.addParameterListener("asidVoice", this);

  // Listens to its own gestures to tell a person's edits from automation.
  addListener(this);

  shared().addClient(this);
  // Match the filter and volume of instances that are already open.
  if (shared().hasData.load())
    sharedUpdated();
  shared().setClientVoice(this, paramInt(pp.asidVoice));
}

AsidProcessor::~AsidProcessor() {
  removeListener(this);
  // Filter routing is shared state (filt1/2/3) that the other instances keep
  // using, so leave it for them. Drop only this instance's cutoff-mod claim.
  shared().releaseCutoffMod(this);
  shared().removeClient(this);
  for (const char *id : kSharedIds)
    apvts.removeParameterListener(id, this);
  apvts.removeParameterListener("asidVoice", this);
}

// ---- The edit history -------------------------------------------------------

void AsidProcessor::beginEdit() {
  forgetPendingEdits();
  editBaseline.clear();
  for (const auto *param : getParameters())
    editBaseline.push_back(param->getValue());
}

void AsidProcessor::endEdit(const juce::String &name) {
  const auto &params = getParameters();
  if (editBaseline.size() != (size_t)params.size()) {
    editBaseline.clear();
    return;
  }

  std::vector<ParameterEdit::Change> moved;
  for (int i = 0; i < params.size(); ++i) {
    const auto before = editBaseline[(size_t)i];
    const auto after = params[i]->getValue();
    // Exact comparison: these are stored values, so a control moved and moved
    // back holds its original bits. Two comparisons keep the float-equality
    // warning quiet.
    if (!(before < after) && !(after < before))
      continue;
    auto *ranged = dynamic_cast<juce::RangedAudioParameter *>(params[i]);
    // Which voice this instance drives is a setup choice, separate from the
    // sound, and another instance may have taken the old one since.
    if (ranged != nullptr && ranged->getParameterID() != "asidVoice")
      moved.push_back({ranged, before, after});
  }
  editBaseline.clear();

  if (moved.empty())
    return;

  // Its own transaction, so one edit is one step.
  undoManager.beginNewTransaction(name);
  undoManager.perform(new ParameterEdit(std::move(moved)));
}

void AsidProcessor::forgetEdits() {
  undoManager.clearUndoHistory();
  openGestures = 0;
  editBaseline.clear();
}

void AsidProcessor::forgetPendingEdits() {
  if (forgetEditsPending.exchange(false))
    forgetEdits();
}

void AsidProcessor::undo() {
  forgetPendingEdits();
  // A gesture still open would take its baseline before the step undone.
  if (openGestures == 0) {
    // The step opens gestures for the host, and the guard keeps them out of
    // the edit history.
    const juce::ScopedValueSetter<bool> guard(recording, true);
    undoManager.undo();
  }
}

void AsidProcessor::redo() {
  forgetPendingEdits();
  if (openGestures == 0) {
    // The step opens gestures for the host, and the guard keeps them out of
    // the edit history.
    const juce::ScopedValueSetter<bool> guard(recording, true);
    undoManager.redo();
  }
}

bool AsidProcessor::canUndo() {
  forgetPendingEdits();
  return undoManager.canUndo();
}

bool AsidProcessor::canRedo() {
  forgetPendingEdits();
  return undoManager.canRedo();
}

void AsidProcessor::recordEdit(const juce::String &name,
                               const std::function<void()> &change) {
  if (change == nullptr)
    return;
  // A nested recording would take its own baseline, so the outer one records
  // everything.
  if (recording || openGestures > 0) {
    change();
    return;
  }
  const juce::ScopedValueSetter<bool> guard(recording, true);
  beginEdit();
  change();
  endEdit(name);
}

void AsidProcessor::windowClosing() {
  if (openGestures > 0) {
    openGestures = 0;
    endEdit("Move a control");
  }
}

void AsidProcessor::audioProcessorParameterChangeGestureBegin(
    juce::AudioProcessor *, int) {
  // Only on the message thread. A host may open a gesture from the audio
  // thread, and taking a baseline there would allocate.
  if (recording || !juce::MessageManager::existsAndIsCurrentThread())
    return;
  if (openGestures++ == 0)
    beginEdit();
}

void AsidProcessor::audioProcessorParameterChangeGestureEnd(
    juce::AudioProcessor *, int) {
  if (recording || !juce::MessageManager::existsAndIsCurrentThread())
    return;
  if (openGestures > 0 && --openGestures == 0)
    endEdit("Move a control");
}

void AsidProcessor::parameterChanged(const juce::String &id, float value) {
  // Track which SID voice this instance drives, so the editor can mark and
  // block voices already taken by another instance.
  if (id == "asidVoice") {
    shared().setClientVoice(this, juce::jlimit(0, 2, juce::roundToInt(value)));
    return;
  }
  if (!AsidShared::isShared(id))
    return;
  auto &sh = shared();
  // Ignore an echo of a value we just synced in from another instance.
  if (static_cast<int>(std::lround(value)) == sh.valueFor(id))
    return;
  // The user changed a shared control here: publish it to the other instances.
  sh.publish(paramInt(pp.cutoff), paramInt(pp.resonance), modeMask(),
             routingMask(), paramInt(pp.volume), paramInt(pp.latency),
             paramInt(pp.modRate), this);
}

bool AsidProcessor::voiceUsedByOthers(int v) const {
  return shared().usersOnVoice(v, this) > 0;
}

void AsidProcessor::resetVoiceToDefault() {
  for (auto *p : getParameters())
    if (auto *wid = dynamic_cast<juce::AudioProcessorParameterWithID *>(p))
      if (isVoiceSoundParam(wid->paramID) &&
          apvts.getParameter(wid->paramID) != nullptr)
        p->setValueNotifyingHost(p->getDefaultValue());
}

juce::File AsidProcessor::presetsDir() const {
  auto dir =
      juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
          .getChildFile("DehliMusikk")
          .getChildFile("SidStation ASID")
          .getChildFile("Presets");
  if (!dir.isDirectory())
    dir.createDirectory();
  return dir;
}

juce::StringArray AsidProcessor::presetNames() const {
  juce::StringArray names;
  for (const auto &f :
       presetsDir().findChildFiles(juce::File::findFiles, false, "*.xml"))
    names.add(f.getFileNameWithoutExtension());
  names.sortNatural();
  return names;
}

bool AsidProcessor::savePreset(const juce::String &name) {
  const auto key = presetKey(name);
  if (key.isEmpty())
    return false;
  // Message thread, and it walks every parameter by id, so an APVTS lookup per
  // parameter is fine here - unlike the audio thread, which uses the cached
  // pointers.
  auto rawById = [this](const juce::String &id) {
    auto *v = apvts.getRawParameterValue(id);
    return v != nullptr ? v->load() : 0.0f;
  };
  juce::ValueTree tree("SidStationAsidPreset");
  for (auto *p : getParameters())
    if (auto *wid = dynamic_cast<juce::AudioProcessorParameterWithID *>(p))
      if (isVoiceSoundParam(wid->paramID) &&
          apvts.getParameter(wid->paramID) != nullptr)
        tree.setProperty(wid->paramID, rawById(wid->paramID),
                         nullptr); // raw value
  const auto xml = tree.createXml();
  // Only claim the preset once it is actually on disk, so a failed write leaves
  // the editor's preset name as it was.
  if (xml == nullptr || !xml->writeTo(presetFile(key)))
    return false;
  currentPresetName = key;
  return true;
}

bool AsidProcessor::loadPreset(const juce::String &name) {
  const auto key = presetKey(name);
  if (key.isEmpty())
    return false;
  auto xml = juce::XmlDocument::parse(presetFile(key));
  if (xml == nullptr)
    return false;
  const auto tree = juce::ValueTree::fromXml(*xml);
  if (!tree.isValid())
    return false;
  resetVoiceToDefault(); // params absent from an older preset fall back to
                         // default
  for (int i = 0; i < tree.getNumProperties(); ++i) {
    const auto id = tree.getPropertyName(i).toString();
    // A NaN or infinite value keeps the default set above.
    const auto value = (double)tree.getProperty(id);
    if (!isVoiceSoundParam(id) || !std::isfinite(value))
      continue;
    if (auto *p = apvts.getParameter(id))
      p->setValueNotifyingHost(p->convertTo0to1((float)value));
  }
  currentPresetName = key;
  return true;
}

void AsidProcessor::deletePreset(const juce::String &name) {
  const auto key = presetKey(name);
  if (key.isEmpty())
    return;
  const auto file = presetFile(key);
  if (file.existsAsFile())
    file.moveToTrash(); // recoverable
  if (currentPresetName == key)
    currentPresetName.clear();
}

void AsidProcessor::sharedUpdated() {
  auto &sh = shared();
  // Set the param and remember it as an echo, so applyControlChanges knows this
  // value came from another instance and leaves it off the hardware.
  setParamValue("cutoff", sh.cutoff.load());
  echoCutoff.store(sh.cutoff.load());
  setParamValue("resonance", sh.resonance.load());
  echoResonance.store(sh.resonance.load());
  setParamValue("volume", sh.volume.load());
  echoVolume.store(sh.volume.load());
  setParamValue("latency", sh.latency.load());
  setParamValue("modRate",
                sh.modRate.load()); // shared modulation clock, plugin-side only
  const int r = sh.routing.load();
  setParamValue("filt1", (r >> 0) & 1);
  setParamValue("filt2", (r >> 1) & 1);
  setParamValue("filt3", (r >> 2) & 1);
  setParamValue("filtExt", (r >> 3) & 1);
  echoRouting.store(r);
  const int md = sh.mode.load();
  setParamValue("modeLP", (md >> 0) & 1);
  setParamValue("modeBP", (md >> 1) & 1);
  setParamValue("modeHP", (md >> 2) & 1);
  setParamValue("voice3off", (md >> 3) & 1);
  echoMode.store(md);
}

void AsidProcessor::setParamValue(const char *id, int value) {
  if (auto *p = apvts.getParameter(id))
    p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(value)));
}

bool AsidProcessor::isBusesLayoutSupported(const BusesLayout &layouts) const {
  const auto out = layouts.getMainOutputChannelSet();
  return out == juce::AudioChannelSet::mono() ||
         out == juce::AudioChannelSet::stereo();
}

void AsidProcessor::sendAsid(const Bytes &asidMessage, double sendTimeMs) {
  if (asidMessage.size() < 2)
    return;
  const double t = (sendTimeMs < 0.0) ? juce::Time::getMillisecondCounterHiRes()
                                      : sendTimeMs;
  shared().addBytes(static_cast<int>(asidMessage.size())); // for the load meter
  // Route through the same timed background sender as the notes (at "now"), so
  // control and modulation frames stay ordered with the note frames on the one
  // port. Sending some frames immediately from the audio thread while notes go
  // out on the background thread races them, which scrambles the one-message-
  // late flush and, for pitch (shared frequency register), stuck/lost notes.
  juce::MidiBuffer buf;
  buf.addEvent(
      juce::MidiMessage::createSysExMessage(
          asidMessage.data() + 1, static_cast<int>(asidMessage.size()) - 2),
      0);
  midi().sendScheduled(buf, t, 1000.0);
}

void AsidProcessor::addFrame(juce::MidiBuffer &out, const Bytes &frame,
                             int samplePos) {
  if (frame.size() < 2)
    return;
  shared().addBytes(static_cast<int>(frame.size())); // for the load meter
  out.addEvent(juce::MidiMessage::createSysExMessage(
                   frame.data() + 1, static_cast<int>(frame.size()) - 2),
               samplePos);
}

void AsidProcessor::scheduleNotes(const juce::MidiBuffer &midiMessages,
                                  int voice) {
  const double sr = juce::jmax(1.0, getSampleRate());
  const double nowMs = juce::Time::getMillisecondCounterHiRes();
  const double latencyMs = static_cast<double>(paramInt(pp.latency));

  // While the transport plays, align to a shared reference so every instance
  // and the DAW agree, even though Logic renders tracks at different times.
  bool playing = false;
  double blockPlayheadMs = 0.0;
  if (auto *ph = getPlayHead()) {
    if (const auto pos = ph->getPosition()) {
      playing = pos->getIsPlaying();
      if (const auto s = pos->getTimeInSamples())
        blockPlayheadMs = *s * 1000.0 / sr;
      else if (const auto t = pos->getTimeInSeconds())
        blockPlayheadMs = *t * 1000.0;
    }
  }
  // Reset the shared reference on transport start or a big forward jump. A
  // loop jumps the playhead backward, which lowers the offset, and the running
  // minimum follows that down on its own, so looping stays smooth. A reset
  // there would cause a brief scramble before it re-locks.
  if (playing && (!lastPlaying || blockPlayheadMs > lastPlayheadMs + 500.0))
    shared().resetPlayReference();
  const bool justStopped =
      !playing && lastPlaying; // transport stopped or paused
  lastPlaying = playing ? 1 : 0;
  lastPlayheadMs = blockPlayheadMs;

  if (playing)
    shared().reportPlayOffset(blockPlayheadMs - nowMs);
  const double refOffset = shared().playOffset();

  // Frames are stamped as millisecond offsets from nowMs (sampleRate 1000, so
  // one "sample" is one ms), then handed to the timed background sender.
  juce::MidiBuffer out;
  auto posOf = [nowMs](double timeMs) {
    return juce::jmax(0, juce::roundToInt(timeMs - nowMs));
  };

  // When the transport stops or pauses, the host leaves out the note-off for a
  // note still sounding, so release this voice now to avoid a stuck note.
  // Like any note-off, the gate-off needs a message behind it to take effect on
  // the one-message-late unit; the stream has stopped, so add a settle frame.
  if (justStopped) {
    // Release EVERY voice, ours and the others. A note usually hangs on another
    // instance whose processBlock the host stopped calling, so its own release
    // stays unrun. Whichever instance still gets this stop block releases them
    // all (deduped, so overlapping stop-panics stay within what the unit
    // takes).
    // releaseGen makes each instance clear its stale note on resume.
    shared().panicOnStop();
    glidePitch = -1.0;
    lastGateOffMs =
        nowMs; // a forced release still leaves the ADSR counter parked
    releaseTailUntilMs = -1.0e18; // hard gate-off, so the fade is skipped
    parkPending = false;
  }

  for (const auto meta : midiMessages) {
    const auto m = meta.getMessage();
    const bool on = m.isNoteOn();
    const bool off = m.isNoteOff();
    if (!on && !off)
      continue;

    const int ch = m.getChannel() - 1;
    const double sampleOffsetMs = meta.samplePosition * 1000.0 / sr;
    const double immediateMs = nowMs + sampleOffsetMs + latencyMs;
    // Playing: place the note at its song position mapped through the shared
    // reference. At a loop boundary instances briefly straddle two iterations
    // and the reference can jump by a whole loop, so if the aligned time is
    // implausibly far off, fall back to now, which keeps notes from bursting
    // into the future. Stopped or live: always now. Latency trim applies to
    // both.
    double eventMs = immediateMs;
    if (playing) {
      const double aligned =
          (blockPlayheadMs + sampleOffsetMs) - refOffset + latencyMs;
      const double ahead = aligned - nowMs;
      if (ahead >= -50.0 && ahead <= kMaxScheduleAheadMs)
        eventMs = aligned;
    }

    // Portamento decision, made BEFORE the note-on so the note-on frame itself
    // gates on at the glide start pitch. wasHeld (a note already sounding =
    // overlap) is the legato test and must be read before noteOn retargets.
    bool freshAttack = false;
    if (on) {
      releaseTailUntilMs = -1.0e18; // a new note supersedes any fading tail
      parkPending = false; // ...and its park, or it would land mid-note
      const bool wasHeld = asidPlayer.currentNoteOf(voice) >= 0;
      freshAttack =
          !wasHeld; // silent voice = a real attack, held note = legato
      if (freshAttack)
        noteOnMs = nowMs; // restart the LFO fade-in on a fresh attack
      const bool always = paramInt(pp.portaTrigger) == 1; // 0 Legato, 1 Always
      const bool glide = paramInt(pp.portaTime) > 0 && glidePitch >= 0.0 &&
                         (always || wasHeld);
      if (glide)
        asidPlayer.setNextGlideStart(glidePitch); // start at the held pitch
      else
        glidePitch = m.getNoteNumber(); // jump straight to the note

      wtPlayer.trigger(); // restart the wavetable from step 0 on a fresh attack
      // Gate in on the table's first-step waveform, so the note opens on the
      // table at once. With the static waveform there would be a burst of the
      // plain oscillator before the modulation clock's first tick swaps the
      // waveform in (that gap, and so the burst, grows as the Mod Rate falls).
      if (paramInt(pp.wtOn))
        asidPlayer.setWaveform(
            voice, static_cast<sidstation::Byte>(wtStepWaveBits(0)));
    }

    double target = juce::jmax(eventMs, voiceClockMs);

    // Hard restart: drain the envelope to zero, with the gate held low and the
    // release forced to 0, before a fresh attack whose ADSR counter could still
    // be parked at a large value (see kAdsrWrapMs). Two frames, because the
    // second commits the first on the one-message-late unit; the note-on itself
    // rewrites the real release.
    //
    // The window is the release time PLUS the wrap. Keying it off the release
    // nibble alone missed the case that actually drops notes: sustain 15 with a
    // long decay and release 0. There the generator sits in the long decay
    // phase while the note sounds, so the counter is large even though the
    // release is the fastest there is - and the old `rel > 0` guard skipped
    // that case entirely. PRE-ROLL ONLY: the note itself stays exactly where it
    // is. noteOn mutates the stored SID state right here, while the frame
    // carrying it is scheduled for `target`, and updateModulation broadcasts
    // that SAME control register on its own clock from the stored state. Delay
    // the note past its own modulation frames and they gate the voice on early,
    // after which the drain's gate-low cuts it: heard as a short burst and then
    // silence. So the drain only ever uses room that already exists ahead of
    // the note - the host's render lookahead, or an Output Latency the user has
    // dialled in - and is skipped when there is none.
    if (freshAttack && (target - lastGateOffMs) <
                           sidReleaseMs(paramInt(pp.release)) + kAdsrWrapMs) {
      const double room = target - juce::jmax(nowMs, voiceClockMs);
      const auto hr = (room >= kHardRestartMinMs)
                          ? asidPlayer.hardRestartFrames(voice)
                          : std::vector<sidstation::Bytes>{};
      if (hr.size() == 2) {
        // A partial drain is still worth having: it is the waiting that
        // matters, and a short wait beats none. It ends at the note.
        const double drain =
            juce::jmin(room, kHardRestartFlushMs + kHardRestartMs);
        const double drainAt = target - drain;
        addFrame(out, hr[0], posOf(drainAt));
        addFrame(
            out, hr[1],
            posOf(drainAt + juce::jmin(kHardRestartFlushMs, drain * 0.25)));
      }
    }

    const auto frames =
        on ? asidPlayer.noteOn(ch, m.getNoteNumber(), m.getVelocity())
           : asidPlayer.noteOff(ch, m.getNoteNumber());
    const int posMs = posOf(target);
    for (const auto &f : frames)
      addFrame(out, f, posMs);
    voiceClockMs = target;

    if (off) {
      // Releasing the top note may fall back to a still-held lower note (a
      // hammer-off). The engine retunes the voice, but the pitch stream still
      // drives the frequency from glidePitch, so it must follow. With glide
      // off, jump glidePitch to the held note, else the stream keeps sounding
      // the released note's pitch. With glide on, leave glidePitch where it is
      // so the stream slides back down to the held note on its own.
      const int fellBackTo = asidPlayer.currentNoteOf(voice);
      if (fellBackTo >= 0) {
        if (paramInt(pp.portaTime) == 0)
          glidePitch = fellBackTo;
      } else {
        lastGateOffMs =
            target; // fully released; times the next attack's hard restart
        // Keep the frequency stream alive for the fade, at the pitch that was
        // actually sounding, so the vibrato carries on through the release.
        releaseTailNote = glidePitch;
        // The whole release is audible, so the stream and the park share one
        // deadline: modulation runs for exactly as long as there is something
        // to hear, and the park lands the moment the fade ends.
        const double fadeMs = sidReleaseMs(paramInt(pp.release));
        releaseTailUntilMs = parkAtMs = target + fadeMs;
        parkPending = true;
      }
      // A note-off's gate-low needs a message behind it. Every sounding voice
      // streams its frequency and that stream stops on release, which leaves
      // the gate-low unflushed: add a benign settle frame just after.
      if (fellBackTo < 0) {
        const double settleTarget = target + kSettleMs;
        addFrame(out, asidPlayer.settleFrame(voice), posOf(settleTarget));
        voiceClockMs = settleTarget;
      }
    }
  }

  if (!out.isEmpty())
    midi().sendScheduled(out, nowMs, 1000.0);
}

void AsidProcessor::processBlock(juce::AudioBuffer<float> &buffer,
                                 juce::MidiBuffer &midiMessages) {
  juce::ScopedNoDenormals noDenormals;

  // This instance drives one SID voice. Set it before any note handling.
  const int voice = paramInt(pp.asidVoice);
  asidPlayer.setTargetVoice(voice);

  // If the shared watchdog released our voice while our processBlock was
  // stalled (the host stopped calling it), clear the stale note here on resume
  // so the voice stays gated off until the transport's own notes play.
  if (const int rg = shared().releaseGen(voice); rg != lastReleaseGen) {
    lastReleaseGen = rg;
    if (asidPlayer.currentNoteOf(voice) >= 0) {
      asidPlayer.allNotesOff();
      glidePitch = -1.0;
      releaseTailUntilMs = -1.0e18;
      parkPending = false;
      // The watchdog gated the voice off behind our back, which leaves the ADSR
      // counter parked exactly as a normal release would. Record it, or the
      // next attack skips its hard restart and can come out silent.
      lastGateOffMs = juce::Time::getMillisecondCounterHiRes();
    }
  }

  // Any instance opening the shared device bumps the generation; re-push then.
  if (const int gen = shared().outGeneration.load(); gen != lastOutGeneration) {
    lastOutGeneration = gen;
    initRequest.store(true);
  }

  // On first block or after a device (re)open, push the full state.
  bool forceControls = false;
  if (initRequest.exchange(false)) {
    asidPlayer.reset();
    for (const auto &msg : asidPlayer.start()) {
      sendAsid(msg);
      sendAsid(msg);
    }
    forceControls =
        true; // push the current control values after the start state
  }

  // Controls go out immediately (they sit outside the rhythm, and this sets the
  // filter before any note that depends on it plays).
  applyControlChanges(voice, forceControls);

  bool blockHasNotes = false;
  for (const auto meta : midiMessages) {
    const auto m = meta.getMessage();
    // A learned controller moves its control alone. The mod wheel is reserved
    // from learning, see MidiLearn::isReserved.
    if (m.isController() &&
        midiLearn.handle(m.getControllerNumber(), m.getControllerValue()))
      continue;
    if (m.isNoteOn() || m.isNoteOff())
      blockHasNotes = true;
    else if (m.isPitchWheel()) {
      pitchWheelValue = m.getPitchWheelValue();
      updatePitchOffset();
    } else if (m.isController() && m.getControllerNumber() == 1)
      modWheelValue = m.getControllerValue();
  }
  updateModulation(voice, blockHasNotes);

  scheduleNotes(midiMessages, voice);

  // Heartbeat for the shared stuck-note watchdog: report our voice's held note
  // (or -1). If we stop reporting (the host stops calling processBlock) while a
  // note is held, the watchdog thread releases it - the one context that stays
  // alive when a track is unselected and the transport stops.
  shared().reportVoiceNote(voice, asidPlayer.currentNoteOf(voice),
                           juce::Time::getMillisecondCounterHiRes());

  buffer.clear(); // sound comes from the hardware
}

juce::AudioProcessorEditor *AsidProcessor::createEditor() {
  return new AsidWindow(*this);
}

void AsidProcessor::getStateInformation(juce::MemoryBlock &destData) {
  auto state = apvts.copyState();
  state.setProperty("currentPreset", currentPresetName,
                    nullptr); // for the editor's display
  state.setProperty("showTooltips", tooltipsOn,
                    nullptr);                         // editor "Tips" toggle
  state.setProperty("uiScale", windowScale, nullptr); // the window's size
  // The MIDI output is shared by all instances, so every instance stores the
  // same device; the name is a fallback for when an identifier changes between
  // sessions.
  state.setProperty("midiOut", midi().outputIdentifier(), nullptr);
  state.setProperty("midiOutName", midi().outputName(), nullptr);
  // The learned controllers, replacing any copy the state already holds.
  state.removeChild(state.getChildWithName(asid::MidiLearn::kTreeType),
                    nullptr);
  state.appendChild(midiLearn.toTree(), nullptr);
  if (auto xml = state.createXml())
    copyXmlToBinary(*xml, destData);
}

void AsidProcessor::setStateInformation(const void *data, int sizeInBytes) {
  if (auto xml = getXmlFromBinary(data, sizeInBytes)) {
    auto tree = juce::ValueTree::fromXml(*xml);
    currentPresetName = tree.getProperty("currentPreset", "").toString();
    tooltipsOn = (bool)tree.getProperty("showTooltips", true);
    setUiScale((double)tree.getProperty("uiScale", 1.0));
    // A session from before MIDI Learn lacks the child and clears the table.
    midiLearn.fromTree(tree.getChildWithName(asid::MidiLearn::kTreeType),
                       *this);

    // A NaN or infinite value, from a damaged or hand-edited session, goes
    // back to its parameter's default before anything reads it. NaN is the one
    // value the parameters' range clamps let through, and replaceState hands it
    // straight on, so the host would show and save NaN and the SID would be
    // sent whatever std::lround makes of it.
    for (auto child : tree)
      if (child.hasProperty("value") &&
          !std::isfinite((double)child.getProperty("value")))
        if (auto *ranged = dynamic_cast<juce::RangedAudioParameter *>(
                apvts.getParameter(child.getProperty("id").toString())))
          child.setProperty("value",
                            ranged->convertFrom0to1(ranged->getDefaultValue()),
                            nullptr);
    apvts.replaceState(tree);

    // The steps before belong to another session. Cleared now on the message
    // thread, or by the next call that reads the history.
    if (juce::MessageManager::existsAndIsCurrentThread())
      forgetEdits();
    else
      forgetEditsPending.store(true);

    // Reopen the saved MIDI output unless the shared hub already has it open
    // (another instance restored it first). Try the identifier, then the name.
    const auto outId = tree.getProperty("midiOut", "").toString();
    const auto outName = tree.getProperty("midiOutName", "").toString();
    if (outId.isNotEmpty() && midi().outputIdentifier() != outId) {
      const bool ok =
          midi().openOutputByIdentifier(outId) ||
          (outName.isNotEmpty() && midi().openOutputMatching(outName));
      if (ok)
        shared().outGeneration.fetch_add(1); // make instances re-push
    }
  }
}

juce::AudioProcessor *JUCE_CALLTYPE createPluginFilter() {
  return new AsidProcessor();
}
