# Sonora Kickstract (PLG-17)

Pulls a clean kick out of a full mix. Built-in device (catalog `SonoraKickstract`, Audio Effects > EQ & Filters) and a
VST3 (`cmake --build build --target SonoraKickstract_VST3`, plug-in code `SnKk`, `Sonora Kickstract.vst3`).

## The idea

A common producer trick: find a spot where the kick plays with few other sounds, duplicate it three times, filter the
copies into low (low-pass 150 Hz), mid (band-pass 150 Hz - 1.5 kHz) and high (high-pass 1.5 kHz), cut each copy short
right after the hit, then play them together. Kickstract does that live, on every hit, with the bands adjustable.

## Signal flow (`src/devices/native/Kickstract.cpp`)

1. Input gain.
2. **Detector** on the undelayed input: the low band (LR4 low-pass at the low split), a fast (0.3 ms / 20 ms) and a slow
   (15 ms / 250 ms) envelope follower. A hit is fast > Threshold and fast > 1.5 x slow, armed again when fast < 1.15 x slow
   and at least Retrigger ms after the last hit.
   On continuous bass, a kick can fall short of that ratio. Since PLG-17g a parallel detector compares a
   130–330 Hz burst with both its own running level and the overall level below 330 Hz. It needs a simultaneous
   rise in the wider band and an established low band above Threshold. Both paths share the same trigger,
   rearm and Retrigger controls. The extra filters only feed the detector. Leave Low|Mid at 150 Hz to start
   and adjust the split for tone. There is no training step, tempo input or new parameter.
3. **Lookahead** 25 ms on the audio path (the device's latency: 1103 samples at 44.1 kHz). A pitch-dropping kick's
   low band only rises above 150 Hz's reach 13-21 ms after its beater click (measured on a real drum stem), so on a hit
   the device looks back through a broadband envelope ring (3 ms release) to where it falls to the window's floor (the
   hats / bass / pad before the kick): floor x 1.3 + 1 % of the rise. That is the onset; the gates finish their 1 ms
   opening ramp half a millisecond before it, so the click survives. History: 5 ms without backtracking left a spike
   at every kick in Removed; 15 ms with a bar at 8 % of the body's peak still started 1-2 ms late.
   For bursts over bass, an earlier sharp envelope rise within the same window can recover a click
   hidden by a later dip. The ramp still takes 1 ms and latency stays at 25 ms.
4. **3-band split**: Linkwitz-Riley 4th order (two Butterworth TPT SVF stages per side) at Low|Mid and Mid|High, the low
   band through the high split's allpass: the three bands sum flat (unit test: within 0.1 dB, 40 Hz - 12 kHz).
5. **Chop** (per band): on a hit the gate opens (1 ms ramp ending at the onset), holds Length ms after the onset, then closes over Fade ms
   (quadratic). Defaults: Low 180/140 ms, Mid 60/50 ms, High 12/20 ms. Chop off = the bands pass through (filters only).
   Gain, On and Solo per band.
6. **Finish**: Punch (compressor with a 10 ms attack: the hit passes, the body is held; threshold -6..-30 dB, ratio
   1..6, half makeup), Drive (tanh soft clip), Output.
7. **Listen**: Kick (the result), Removed (everything the gates took out: hats, bass, pads between kicks), Input
   (the delayed input, for A/B at equal latency).

## Save a kick as a sample (PLG-17h)

Enable Chop and play through a kick with at least one band audible. When **Save WAV** lights up, click
it and choose a filename. The button is below the bands in the dock and beside Timeline in the full
editor and VST3. You can stop playback first. The dialog holds the hit selected at click time even
while new hits play. After changing a parameter, play another hit to capture the new sound.

The sample starts at the gate opening and ends when the last audible gate closes. If another kick arrives
sooner, the sample stops before its attack and gets a 2 ms fade at the cut. The file contains the Kick
signal after Punch, Drive and Output regardless of Listen mode. It uses the processing sample rate and
24-bit stereo PCM. Peaks above full scale are brought to -1 dBFS with a common stereo gain. Other levels
are unchanged. The last hit stays in memory across transport resets until the device is prepared again.
Save it before closing the project.

The device preallocates three stereo buffers in prepare. The audio thread publishes a finished slot by
exchanging an index with the middle slot. The UI takes the latest slot and copies it for the file dialog.
Only prepare and the UI take the storage mutex. The writer finishes a temporary file before replacing the
destination. The display bins and Timeline remain separate from the full-resolution capture.

## Face (`src/ui/views/KickstractFace.cpp`)

Since PLG-17f (0.1.52, owner: "more standard with the other Sonora plug-ins") the face is a ProFace (docs/PRO_FACES.md):
the dark studio look of Stutter, Sweep, Phrase and Seraph, accent orange `0xFFFF6A3D` (the Low band's colour).

Full (1180 x 570; the VST3 window letterboxed on `pro::kBackground`, and the app's own window from the chain's window
icon): the wordmark, the bands in words ("Low < 150 Hz < Mid < 1.50 kHz < High  ·  Chop on"), LISTEN (Kick / Removed /
Input) and Timeline on top; DETECT (Threshold, Retrigger, Input, Chop, the detector meter with the threshold line and a
hit lamp); SPECTRUM (input in grey, result in each band's colour; drag the split lines, double-click resets; band
regions glow with their gate); LAST KICK (the captured hit: input in grey, each band after its gate, the result's
waveform, each band's gate envelope; drag the dots: top = Length, middle = Fade); LOW / MID / HIGH panels in their
colours (On, Solo, Length, Fade, Gain, the gate level as a lit strip); FINISH (Punch, Drive, Output); the help line.
Compact (1100 x 170, the device chain): the two displays (handles work there too), the three bands (On, S, Length,
Fade, Gain), Listen, Punch and Output. MIDI mapping through the ProFace kit (`wireProFace`).

TIMELINE window (PLG-17e, `src/ui/views/KickstractTimeline.cpp`): the face's Timeline button opens it (the app: its own
window, `app/AppKickstractWindow.cpp`; the VST3: a window owned by the editor). Three lanes scroll live: Input (delayed, so it
lines up with the result), Kick and Removed, with an orange line wherever the gates opened. The device keeps the last 10.24 s
as 2.5 ms min/max bins (`Kickstract::timelineBin`, lock-free atomics written by the audio thread). Freeze (button, F,
double-click, or grabbing the picture) stops the scrolling while the sound keeps playing: drag to move back in time, the wheel
zooms around the pointer, 2 / 5 / 10 s buttons, Now jumps back to the newest moment; the pointer shows its time.

Kickstract is Sonora's own device: there is no reference device face to match (AGENTS rule 7 does not apply).

## Verification

- PLG-17g adds synthetic tests for a descending kick over a steady 50 Hz tone and for bright offbeats
  over that tone without a kick. For manual checks, play a dense loop for several passes at factory settings.
  Let the envelopes settle, then count Timeline marks and check the start of each hit against Input. Starting
  in the middle of loud bass can itself open the gates once. Very soft kicks buried in bass can still be missed.
  Check Output headroom before exporting loud masters with Punch enabled.

- `sonora_tests kickstract`: flat sum, band solo, 8/8 hits found in a synthetic mix (kick + hats + pad), the gaps drop
  > 40 dB while the hit stays within 1.5 dB of the isolated kick, its first 4 ms (the click) within 2 dB of the same mix
  with every gate open (0.003 dB measured; a gate 4 ms late gives 9.3 dB), Removed/Input modes, thresholds, capture,
  punch/drive bounds, catalog/factory/state; the VST3 window and the chain face with real mouse input, PNG renders.
- `fx_render "<path>/Sonora Kickstract.vst3" --in mix.wav --out kick.wav` (add `--set "Listen=0.5"` for Removed) for
  real material. On 20 s of a real drum stem (44.1 kHz, latency 1103): 46 hits; Removed's peak around each onset is 0.035
  median against 1.27 at the input (it had a spike at every kick before the backtracking); the bumps left in Removed
  are the end of each body that the Low band's Fade cuts, as intended.
