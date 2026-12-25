# Sonora Phase Align (PLG-21)

Keeps a bass in phase with the kick, hit by hit. Built-in device (catalog `SonoraPhaseAlign`, Audio Effects > Utilities)
and a VST3 (`cmake --build build --target SonoraPhaseAlign_VST3`, code `SnPa`, `Sonora Phase Align.vst3`, a stereo
sidechain bus). Requested 2026-11-11. Sonora's own device: no reference face to match.

## What "in phase" can mean here

Kick and bass play different pitches, so they cannot be in phase everywhere all the time. What matters is the low end
where they overlap, while the kick sounds: if the bass's lows point the other way at that moment, the two cancel and the
low end gets thinner. Phase Align rotates the low band. Auto can also reverse the polarity of both
channels across the entire spectrum if rotation alone would miss a recoverable cancellation (PLG-21c).

## Signal flow (`src/devices/native/PhaseAlign.cpp`)

1. Bass -> Linkwitz-Riley 4th order split at **Crossover** (60-400 Hz, 150 default).
2. Low band -> Olli Niemitalo's 90-degree allpass pair (two chains of four 2nd-order allpasses; A one sample late): A and
   B are 90 degrees apart within about a degree from 20 Hz up at 44.1/48 kHz. Rotated low = cos(angle) A - sin(angle) B
   (180 = polarity flip). Output = rotated low + high band, times **Output**.
3. Kick (sidechain, mono) -> the same low-pass -> onset detector: fast (0.5/30 ms) and slow (30/300 ms) envelopes; a hit
   is fast > **Threshold** and fast > 1.4 x slow, at least 60 ms after the last.
4. **Analysis** (original parameter ID Window) runs from the onset. Accumulate only after the mono bass exceeds 1% of the peak fast envelope.
   If the bass is late and the kick envelope remains above 25% of its peak, wait up to a second window (waiting
   capped at 300 ms for shorter settings). Keep at least min(Analysis, 60 ms) from entry. The sums are Ca = sum(kick x A), Cb = sum(kick x B) with the kick as heard (unfiltered: the
   low-pass would shift its phase; A/B only hold the bass's lows anyway). Best angle = atan2(-Cb, Ca) (no search).
   Coherence = |C| / sqrt(kick low energy x bass low energy); hits under **Min. Coherence** are ignored.
5. **Mode**: Auto follows each coherent hit; Hold keeps the angle learned so far; Manual uses **Angle**. The applied angle
   glides along the shortest arc, a half turn in **Speed** ms.
6. **Listen**: Bass (normal), Sum (+ the kick, to hear them together), Orig. (the bass as it came in + the kick: A/B).

7. **Auto** compares the measured dry sum with the candidate rotation. It calculates the energy of
   kick + high + cos(angle) A − sin(angle) B with the cross terms for the selected angle. When this would gain
   less than 0.25 dB and kick minus original bass would gain at least 0.25 dB, it selects direct full-band
   polarity inversion. Require two consecutive useful hits meeting Min. Shared and a bass level at least
   −40 dB relative to the kick. Fade in over 150 ms. One unhelpful hit, disconnection or a one-second gap
   between detections releases Auto. Hold retains the learned correction. Manual uses the rotation path.
8. An attack guard checks 8 ms and 24 ms from entry. If the previous attack was destructive and the new one
   is constructive but the applied correction loses over 2 dB, release over 3 ms. This limits the damage from a
   sudden reversal. It cannot repair samples already heard. There is no lookahead or reported latency.
   PLG-21b remains open. Keep Crossover just above the overlap to limit interaction with the high band.
9. The display and history use the actual pre-trim mono sum over the measured interval, including the fade.
   Potential is an estimate for the selected candidate. The two learning hits can show a potential gain with
   zero applied gain. Listen and Output are for audition and level, excluded from the estimate.

## In the app

Put it on the bass track, then pick the kick track: the title-row button ("Choose the kick track...") or the device menu
> Sidechain. That is PLG-14i's chooser (`ui::sidechainActions`), the same one Hush, Compressor, Glue and Gate use.

## Musical monitoring (PLG-21d)

**Window** above the full display selects the duration of the captured waveforms. The compact device uses
the Window knob. Choose 1/64, 1/32, 1/16, 1/8, 1/4 (default), 1/2 or 1/1. The milliseconds underneath
follow the project tempo in Sonora and the host playhead in the VST3. If the host supplies no tempo the
default is 120 BPM. Each division 1/N lasts 240000 / (BPM × N) ms.

At 138 BPM, 1/4 displays a KBBB pulse in 434.78 ms. The lines mark sixteenths. Select 1/8 to zoom in on
the first 217.39 ms. Captures begin at kick detection, including the gap before the bass. The display updates
after a complete capture. A new division starts on the next detected kick. Tempo changes during capture
advance the remaining bins at the new tempo. Longer views may contain multiple kicks.

The Monitor parameter is appended to preserve automation. The independent **Analysis** knob in Detect keeps
the existing 20–400 ms range and 150 ms default. Auto continues to learn on every detected hit regardless of
the monitor zoom. The gain readout describes the measured overlap, even if it falls outside the zoomed view.

## When there is nothing to align

An off-beat bass (common in psytrance) is ducked or silent while the kick sounds and only comes in as the kick's tail
fades; where both sound, they are often at different pitches. Then the correlation is about 0 and no angle adds low end
(measured on a real 139 BPM set: the bass -119 dB under the kick, 0.00 dB to gain at any window from 90 to 300 ms). Up to
0.1.37 the bass still went through the allpass pair (a different waveform, the same energy); since PLG-23 it passes
untouched and the verdict says why.

## Face (`src/ui/views/PhaseAlignFace.cpp`, ProFace kit: docs/PRO_FACES.md)

Full (1100 x 600): the kick's source (a click opens the chooser in the app); the VERDICT in words; PHASE (the dial: applied
angle on a plate, "rotating" / "inverted" / "untouched", target dot, coherence ring; Auto / Hold / Manual); LAST KICK (kick, bass before
and after, each scaled to be seen with "bass drawn +x dB"; below, kick + bass as it was against aligned); HITS (per hit the
potential gain as an outline and the applied gain filled, unusable hits as dots; bass under the kick, shared low end);
ALIGN, DETECT, OUT (Listen: Bass / Kick + Bass / Original + Kick, Output); the help line. Compact (the chain, 760 x 170):
the dial, the verdict over the last kick, the kick button, modes, Listen, Crossover, Window, Angle, Output.

The title arrow folds the device to a 300 × 170 monitor (PLG-21e). The monitor keeps the kick source
chooser, current verdict, angle and overlaid kick and bass waveforms. Expand it for the routing panel and
controls, or use the separate window button for the full editor. The project remembers the fold per instance.

## Verification

- `sonora_tests "phase align"`: bass at 180 / 90 / -120 / 45 degrees from a decaying 60 Hz kick -> correlation with the
  kick 0.98 after alignment in every case (it was -0.98 / 0.00 / -0.49 / 0.70), +13.8 dB low end for the polarity flip;
  Hold keeps, Manual follows Angle, no sidechain = no hits and level within 0.5 dB; Listen Orig. = bass + kick; state.
- VST3 with the kick on the sidechain bus (channels 2-3) through `processBlock`; the chain face names the kick track.
- PLG-23: in phase already -> InPhase and the output is the input (1e-5); an off-beat bass ducked under the kick -> Silent,
  untouched; a 97 Hz bass against a 60 Hz kick -> Unrelated, untouched; a polarity flip -> Aligning, processed, +x dB
  potential in the history; no sidechain -> NoKick and bit-exact; the full face's verdict and modes/Listen/Crossover by
  click (`sonora_phase_align_plugin.png`); the compact face and the window (`sonora_phase_align_chain.png`).

### PLG-21c verification

- The regression suite uses original synthetic material at 138 BPM with KBBB, K-BB, K-B- and KB== (sustained).
  It checks negative to positive correlation, 127/512-sample block invariance, learning, reset, disjoint events,
  release on polarity changes or a silent key, and a brief tail that needs direct inversion.
- For a listening check use a gated bass sample, a kick with a tail beyond the first bass attack and a dry kick
  on the main bus. Keep Listen on Bass, output 0 dB. Measure both sums at the same gain. Check for stronger
  addition over the first 70 ms and across the whole beat separately. A short kick with no overlap should leave
  the bass alone. The panel measures a full-band sum over its own interval. A filtered sub-band meter can differ.
