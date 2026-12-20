# Changelog

All notable changes to SidStation ASID are recorded here. This project follows [semantic versioning](https://semver.org) and the format of [Keep a Changelog](https://keepachangelog.com). The full notes for each release are in [release-notes/](release-notes/).

## [Unreleased]

### Changed

- Built on JUCE 9.0.7, up from 9.0.6. It fixes VST3 state that could be corrupted when a host hands it back in several reads, and hardens the VST3 and AU wrappers against bad input from the host.

## [1.3.0] - 2026-11-22

### Added

- The version number, at the right end of the preset bar, so it can be read off when reporting a problem.
- Names for screen readers on every control. A control set by a parameter is read out by the parameter's name, as hosts show it for automation, and the voice switch can now be reached and set from a screen reader as well as with the mouse.
- MIDI Learn. Right-click a control (or Ctrl-click on a Mac) and choose Learn MIDI CC, then move a controller. While it waits the control flashes and the preset bar says so, with Cancel, and Esc cancels too. The same menu names the learned CC and can forget it. Learned controllers are kept with the session. The mod wheel and the channel mode messages (CC 120 to 127) are never learned, and controller moves are not undo steps.
- A resizable window, from its natural size to twice that, keeping its shape. Drag the grip in the bottom-right corner or the window's edge. The size is kept with the session.
- Undo and Redo, as buttons in the preset bar and on Cmd+Z and Shift+Cmd+Z (Ctrl on Windows and Linux). Each knob move, switch press, preset load and Init is one step. Automation and changes made in another instance are not recorded, and restoring a session starts a new history.
- An opt-in check for a new version. The first time the window opens, the preset bar asks whether to check when the window opens. If allowed, it reads one small file from the project's website and sends nothing about you. A newer release shows at the right end of the bar, and clicking the version there opens a menu with the release page and the setting. On Linux this needs libcurl, which most systems already have.

### Fixed

- A host that unloads the plugin while it keeps running, as FL Studio and Reaper do on Windows once no instance is left, could crash, because the stuck-note watchdog and the MIDI sender kept running in the unloaded plugin. The state the instances share now lives as long as any instance does, and the last one to close stops both and closes the MIDI port.
- A saved session or preset holding a value that is not a number, as a damaged or hand-edited file can, handed it on to the host and the SID. Such a value now goes back to its control's default when the session or preset is loaded.

### Changed

- Built on JUCE 9.0.6, up from 9.0.4. JUCE 9.0.6 includes the fix for the second cause of Logic Pro quitting unexpectedly, reported as [JUCE issue #1776](https://github.com/juce-framework/JUCE/issues/1776), so the local patch to JUCE is gone.
- Hover hints and the value readout shown while turning a knob are plain boxes in the C64 colours instead of speech bubbles, and a hint for a control at the edge of the window stays inside it. The hint for the version at the right end of the preset bar was half cut off.

## [1.2.1] - 2026-10-22

### Fixed

- Every note playing about 26 cents sharp. Notes were converted to SID frequency values using the clock of a PAL Commodore 64, which runs at 985248 Hz, but the SidStation runs its SID at 1 MHz. The offset was the same on every voice and waveform, with or without pitch modulation. With Coarse and Fine centred, A4 now plays at 440 Hz.
- Logic Pro reporting that it quit unexpectedly every time it was closed with the plugin loaded. Two JUCE bugs caused it. JUCE 9.0.4 fixes the first, where a MIDI device listener never unregistered itself. The second is a JUCE MIDI callback that can still run after the plugin's static objects are destroyed at exit, and a small local patch to JUCE now fixes it until JUCE does. Tested in Logic Pro 12.2 on macOS 15.7.

### Notes

- A preset tuned by ear to make up for the old offset now plays about a quarter of a semitone flat. Raising its Fine control by 26 cents restores the old pitch.
- Built on JUCE 9.0.4, up from 8.0.15. JUCE 9 changed how Windows sends SysEx, which carries every ASID frame, and the Windows build has not been tested on hardware. If ASID timing on Windows sounds different from 1.2.0, please open an issue.

## [1.2.0] - 2026-08-12

### Added

- BPM sync for the wavetable. A step can last a note division at the host tempo instead of a number of frames, so an arpeggio table keeps time when the tempo changes. The Rate control becomes the division when it is on, and the table still restarts from step 0 on each note-on.
- Two shorter note divisions, 1/32 and 1/64, offered to the wavetable and to the LFOs. A wavetable step is far shorter than an LFO cycle, and 1/64 at 120 BPM lands near the PAL frame the table was designed around.

### Fixed

- Modulation stopping partway through a long release. 1.1.1 kept vibrato moving through the envelope's fade, but only for the first 4 seconds of it, so on release 13, 14 and 15, which fade for 9, 15 and 24 seconds, the movement froze while the note was still clearly sounding. It now runs for the whole fade. The old limit saved no bandwidth: a voice streams a held note or a fading one, never both.
- The wavetable stopping on whichever step a note-off landed on, rather than playing on through the envelope's fade like the rest of the voice. Its arpeggio offset was dropped at the same moment, so a note released on an offset step snapped back in pitch as it faded.

### Notes

- The wavetable's Speed control is now called Rate, matching the LFOs. Only the label changed, so automation and presets that used it carry over.
- Two parameters were added, WT Tempo Sync and WT Division. Presets and automation from 1.1.2 carry over, and a preset saved before this version loads with BPM sync off, which is the previous behaviour.
- Step boundaries still land on the modulation clock, so a step is quantised to between 10 and 40 ms depending on Clock. The remainder carries from step to step, so a step of a few ticks turns over a tick early or late rather than drifting. A step shorter than one tick is skipped instead, since the table crosses it between ticks, and the Rate control's hint says so when that happens. 1/64 starts skipping above roughly 94 BPM on Eco 25 Hz and 188 BPM on PAL 50 Hz.

## [1.1.2] - 2026-08-11

No changes to the plugin. The macOS package failed to build in 1.1.1, so that version published without a DMG and this one carries the same fixes to macOS users.

### Fixed

- The macOS release job ran out of disk while building the DMG. The universal build tree is now removed once the installer package exists, since nothing after that step reads it.

## [1.1.1] - 2026-08-11

### Fixed

- Notes dropping out on fast passages with a high decay, a 6581 envelope rate counter problem now handled by sending decay 0 at full sustain, draining the envelope before a fresh attack that lands on a releasing note, and parking the envelope once its fade has finished.
- Muted notes on legato and quick re-attacks: a note landing on an oscillator that is already sounding retunes instead of retriggering.
- Pitch modulation stopping during the envelope's release period.
- Tempo synced LFOs drifting, by counting cycle boundaries from the song position instead of inferring them from the phase.
- The editor zeroing the decay parameter at full sustain instead of leaving the value and showing the control as inactive.
- Preset names are sanitised before being used as filenames.
- MIDI frames queued while no output port is open are dropped rather than flushed when one opens.
- A shutdown crash in some hosts caused by the look and feel being destroyed while still in use.
- A race in the state shared between plugin instances.

### Changed

- Parameter lookups are cached off the audio thread.
- Unused MIDI receive and bulk send paths removed from the device layer.

### Notes

- No parameters were added or removed, so presets and automation from 1.1.0 carry over unchanged.
- A high decay with sustain below 15 can still drop notes on fast parts. That is a limit of the chip, and keeping decay lower is the workaround.

## [1.1.0] - 2026-08-09

### Added

- Windows setup installer (Inno Setup) that installs the VST3 and Standalone.
- Linux tarball with the VST3 and Standalone plus install notes, for x86_64.

### Notes

- The Windows and Linux builds compile and package but are not yet hardware-tested. The macOS build is unchanged.

## [1.0.0] - 2026-08-09

First stable release: a cross platform plugin (VST3, AU, Standalone) that plays the three SID voices of the Elektron SidStation directly over the ASID protocol, one voice per instance.

### Added

- Per voice: the four combinable SID waveforms (noise exclusive as on the real chip), an ADSR envelope, pulse width, coarse and fine tuning, pitch bend, hard sync, ring modulation, the raw TEST bit, portamento, an eight step wavetable, and three LFOs on pitch, pulse width and cutoff.
- Shared across the three voices: the filter (cutoff, resonance, per voice routing, external input, and combinable low, band and high pass modes), master volume, and a switch to silence voice 3.
- A Commodore 64 styled pixel interface with per voice colour coding, voice sound presets, an Init and a Panic, a tempo readout, a MIDI load meter, and hover hints that can be toggled from the preset bar.
- A signed and notarized universal macOS installer (a .pkg inside a .dmg).

[1.3.0]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.3.0
[1.2.1]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.2.1
[1.2.0]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.2.0
[1.1.2]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.1.2
[1.1.1]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.1.1
[1.1.0]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.1.0
[1.0.0]: https://github.com/benjamindehli/sidstation-asid/releases/tag/v1.0.0
