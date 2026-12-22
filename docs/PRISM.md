# Sonora Prism

The native instrument and VST3 share the preset reader, browser and synthesis engine. The instructions below apply to the 0.1.83 local macOS candidate.

## Trace modulation

Click an ENV or LFO tab or click a source drag handle. Its destinations light up while other modulation
indicators keep moving in grey. The strip under the preset name lists destinations, including the built-in
ENV 1 amplitude envelope. Open the strip for individual matrix routes and click one to jump to its slot.
This also finds auxiliary sources and the Y output of the selected LFO. Click the same source again
or choose **Clear focus** to return. Focus changes the display only.

## Reopening an imported sound

Reduce the track level before opening the original preset again. Older saved conversions retain their settings.
The updated importer distinguishes high-pass and low-pass FX filters and skips unsupported shapes. It
approximates some filter orders. FXP imports also retain the end of a one-way LFO ramp and use corrected
compressor threshold mapping. On this Mac 1,978 one-note instrument renders completed. The number
below −45 dBFS peak fell from 22 to 8. Some presets exceed 0 dBFS. No per-preset normalization is applied.

## Find installed sounds

Click the preset name and select a bank. Search filters the selected bank. Serum 1 sounds are usually in **S1 Presets**. FXPs saved under a Serum 2 bank appear in that bank, including **User**. The menu also opens individual files. The table selector lists WAV wavetables. The oscillator mode menu lists **Samples** and **Multisamples** (SFZ). The noise menu offers **Noises** and **Samples** (WAV, AIFF, AIF or FLAC).

Prism checks the following locations when it scans.

- Its own library at `~/Music/Sonora/Prism`
- The `Serum Presets Path` setting in `~/Library/Preferences/Serum2Prefs.json` and `SerumPrefs.json`
- Both `Serum 2 Presets` and `Serum Presets` inside `/Library/Audio/Presets/Xfer Records`, `~/Library/Audio/Presets/Xfer Records`, `~/Documents/Xfer` and `~/Documents/Xfer Records`

Linked files are listed once. Two separate files with the same name can appear in different banks. Keep external sample libraries available when moving projects. Presets retain their original source and Prism edits for recall, and some instruments still use external media.

## Compatibility

Start with the track turned down. Some imports have considerable gain and may clip. Import approximates the source instrument. Check the sound, modulation and level before substituting an instance in an existing mix.

- Serum 1 instrument FXPs use a bounded reader for the `CcnK` / `FPCh` / `XfsX` chunk, compressed state and optional embedded float tables. The reader checks lengths and the state checksum. It maps A/B oscillators, sub and noise, usual filter types, envelopes, LFOs, macros, common modulation routes and effects. It tries embedded tables first and resolves file references from the local bank and discovered libraries. Other products' FXPs are rejected.
- Serum 2 instrument `.SerumPreset` files use the existing state importer. SerumFX templates are effects. Unsupported modules or routes can be skipped. The importer resolves external tables, samples, SFZ regions, noise and impulse responses. A 60-second SFZ release is valid for the factory auxiliary kit.
- Custom tuning, remaps, some warp and filter modes, unusual modulation destinations, timing and effects can differ. The Serum 2 sequencer and some advanced playback features are incomplete. See UI-28l and DEV-18i in [ROADMAP](ROADMAP.md).
- The instrument's own `.prism` file is also the VST3 processor state. For diagnostics, `native_wavetable_probe <file> --save-prism <out.prism> --save-set <out.als> --json <report.json>` exports a converted state, a disposable set and import warnings.

The independent reader used [public FXP layout notes](https://github.com/btesser/serum2vital/blob/main/docs/FORMATS.md), [parameter index descriptions](https://github.com/btesser/serum2vital/blob/main/serum2vital/serum_params.py) and [menu references](https://github.com/btesser/serum2vital/blob/main/serum2vital/serum_tables.py). The local checks used installed files. Repository tests generate synthetic data.

## Performance

Release measurements on the development Mac compare Prism before this work and 0.1.63. Each value is median user CPU time for four new processes including startup, loading, 10 seconds of stereo audio at 48 kHz, and writing the WAV. The probe uses 512-frame blocks. For chords, send simultaneous notes at sample 17, starting at MIDI 48 and rising three semitones per note, velocity 101. Idle sends only a note-off. The default quality settings were unchanged.

| Patch | Held notes | Before (ms) | 0.1.63 (ms) | Reduction |
|---|---:|---:|---:|---:|
| Initial, idle | 0 | 40.7 | 33.8 | 17% |
| Initial | 1 | 85.6 | 66.9 | 22% |
| Initial | 8 | 405.0 | 292.7 | 28% |
| Analog Butter | 6 | 3009.1 | 2292.7 | 24% |
| Analog Silk Sweep | 6 | 2919.0 | 2166.2 | 26% |
| Analog Classics 2 | 1 | 264.6 | 209.1 | 21% |
| Rolling Over | 4 | 858.1 | 724.7 | 16% |

All seven before/after WAV hashes matched. One initial-patch process rendering one second had a peak footprint of 15.5 MB before and 12.9 MB after (`/usr/bin/time -l`). These results include host overhead. Actual project load depends on the active voices, modulation, media and effects.

The preset sweep checked one second of audio per instrument using MIDI note 60, or 36 for drum kits except the auxiliary kit (60). All 1,299 FXPs and 679 Serum 2 instruments produced finite, non-silent audio. Two SerumFX templates were excluded. There were 234 renders above 0 dBFS. One note only tests basic playback. For one FXP lead and one Serum 2 pad, the packaged VST3 restored the converted state and produced the same float samples as the native instrument.

### Two hosted instruments

For a separate diagnostic, a temporary Release build of `plugin_probe` summed process CPU time around each recorded `processBlock` call. The same host played the six-note fixture above through the 0.1.63 package and Serum 2.1.5 on the same Mac, alternating three runs each. Median CPU seconds per ten seconds of audio exclude plugin setup, preset loading and 4,096 frames of preroll. The probe used the converted Prism state and the Serum processor form of each factory preset, with 500 ms to settle after state restore.

| Factory sound | Prism | Serum 2 | Prism RMS | Serum 2 RMS |
|---|---:|---:|---:|---:|
| Analog Butter | 1.619 s | 2.106 s | 0.0347 | 0.0989 |
| Analog Silk Sweep | 1.639 s | 1.386 s | 0.1532 | 0.1599 |

The output levels and implemented features differ. The two workloads illustrate patch sensitivity and cannot establish equivalent sound quality or a general performance ranking.
