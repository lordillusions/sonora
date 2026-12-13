# Production mode · Psytrance

**File > New from Production Template** opens a fresh 4/4 set at the preset tempo. Choose the root and scale in the
template dialog, then click **Create Set**. The indicated choices are the template's defaults. **Production > Add Arrangement
Markers** adds just the locators. **Add Tracks and Arrangement** appends the eight starter tracks, locator map and
editable MIDI to the open set. Placement starts on the selected Arrangement bar or the current playhead bar. Existing
locators at matching beats take precedence. The open set's tempo and key govern material added to it. Use **W** in
Arrangement View to see the full map.

| Family | Factory maps |
| --- | --- |
| Full-On Psytrance | Classic Full-On, Extended DJ Mix, Compact Festival Edit, Twilight Double Peak |
| Progressive Psytrance | Classic Progressive Psy, Slow-Burn DJ Journey, Compact Two-Drop Edit, Triplet Switch |
| Progressive Trance | Classic Progressive Trance, Extended Club Mix, Radio Edit, Melodic Breakdown Mix |

Starter tracks include Kick (Simpler), Bass (Operator with the kick routed to Compressor), Hats and Clap & Percussion
(two Drum Racks), Lead, Arpeggio, Atmosphere and Transition FX. The kick and drums use five original one-shots. The hats
share a choke group. Lead, arp and atmosphere have delay/reverb racks. The builds end with a rising snare and a tempo-synced
Sweep. Swap instruments or sample layers from the Browser. Save As copies the new project's starter samples.
After adding a template to an existing project, Collect All and Save copies shared starter sounds into that project.

## Whole-track bass

Select the bass MIDI track and choose **Production > Set Bass Groove on Selected Track**. Sonora rewrites the notes in
its Arrangement clips as one undo step. Each active bar uses its lowest sounding pitch as the base. Breaks, empty
bars, clip positions, the instrument, sidechain and Session audition clips remain available. Linked clips and loops
that repeat after fractional beats require adjustment before this edit. A new template opens with its Bass track selected.

**Insert Four-Bar Bass Clip** writes one loop on the selected MIDI track in four empty Arrangement bars.
Launch Session scenes to compare the grooves with the same kick and percussion. Use Back to Arrangement to resume
the Arrangement after launching a scene. New production sets make one audition scene per loaded groove.

| Type | Factory grooves |
| --- | --- |
| Rolling | KBBB, Accent Shift, Staccato, Swing |
| Gallop and doubles | Gallop (K-BB), Reverse Gallop (KB-B), Early Double (KBB-), Double Offbeat |
| Offbeat and octaves | Offbeat, Long Gate, Push and Pull, Offbeat Octaves, Alternating Octaves |
| Triplets and syncopation | Triplet (KBB), Triplet Sixteenth Roll, Syncopated Two Beats |

## Key, scale and melodic presets

Choose **Production > Set Key and Scale**, select the root and scale, and click **Apply**. One undoable edit remaps
the bass, lead, arpeggio and atmosphere notes in Arrangement and Session and updates their scale markers. For scales
of the same size, each note keeps its scale degree. For different sizes, scale steps map proportionally. The tonic moves
by the shortest interval to keep the parts in their registers. The edit supports all 35 Sonora scales. Frozen tracks
and linked clips require unfreezing or unlinking first.

New templates use a different factory combination for each family. To change a part's sound and notes, choose
**Production > Lead Presets**, **Arpeggio Presets** or **Atmosphere Presets**. Each choice updates the corresponding
track's native instrument and the phrases inside its existing MIDI clips in one undo step. Select the intended track
first when more than one matching part is present.

| Part | Preset | Patch and phrasing |
| --- | --- | --- |
| Lead | FM Squelch | Sine FM through resonant band-pass with short call-and-response hits |
| Lead | Acid Call | Resonant saw and square with an accented, syncopated reply |
| Lead | Glass Hook | Bell-like FM and a two-bar question and answer |
| Lead | Wide Anthem | Detuned saw layers and a longer, sustained hook |
| Arpeggio | Psy Stepper | Filtered square and pedal notes with gaps and sixteenth-note accents |
| Arpeggio | Dotted Pluck | Triangle and saw pluck with dotted entries and ping-pong delay |
| Arpeggio | Triplet Spiral | Short FM strikes cycling through the chord in triplets |
| Arpeggio | Crystal Up / Down | A bright rise and fall through the chord and its upper octave |
| Atmosphere | Dark Fifth Drone | Slow low-mid fifths with a delayed octave layer |
| Atmosphere | Air Pad | A wide, slowly evolving saw/triangle pad with close voice leading |
| Atmosphere | Glass Shimmer | High FM tones with staggered entrances and a long hall |
| Atmosphere | Gated Nebula | Filtered chord swells in rhythmic pulses |

The presets use original note patterns and built-in Operator, Delay and Reverb sounds. The lead rhythms take their
cue from Dash Glitch's FM and rhythmic-squelch lessons. Layered melodic voices, arpeggiated chords and animated pads
draw on Protoculture's synthesis and arrangement lessons. [Dash Glitch, Robotic Psytrance Leads](https://idmmag.com/tech/tutorials/robotic-psytrance-lead/),
[Dash Glitch, Rhythmic Squelch](https://idmmag.com/tech/tutorials/create-astrix-style-rhythmic-squelch-sounds/),
[Protoculture, Sketching Out the Melodic Elements](https://www.sonicacademy.com/courses/progressive-trance-2019-with-protoculture/tutorial-06-sketching-out-the-melodic-elements),
[Protoculture, Dual Filter Trance Lead](https://www.sonicacademy.com/courses/ana-2-sound-design-secrets/tutorial-09-dual-filter-trance-lead).

## Add a preset file

1. Choose **Production > Open Production Presets Folder**.
2. Copy one UTF-8 JSON file per preset into that folder. Use the suffix `.sonora-production.json` and a unique `id`. Start with
   [the bass example](../resources/production/examples/rolling_variation.sonora-production.json) and
   [the arrangement example](../resources/production/examples/dj_sketch.sonora-production.json). The arrangement example uses that bass ID.
3. Choose **Production > Reload Production Presets**. Valid presets appear in the menu. The status bar shows the number
   loaded and the first rejected file when there are errors. Sonora also loads the folder at startup.

The [version 1 schema](../schemas/production/v1/preset.schema.json) describes the arrangement and bass fields. Those files have a `version`, `kind`,
`mode`, `id` and display `name`. This version supports the three Psytrance arrangement families. The
[factory catalog](../resources/production/factory.json) contains working examples.

- **Arrangement.** `root` is a pitch class from C = 0 to B = 11. `scale` is Sonora's [scale index](../src/core/Scales.h)
  (Major 0, Minor 1, Phrygian 5). The four `harmony` values are zero-based scale degrees. The groove IDs must already exist
  in the factory catalog or in the same preset folder. Section lengths are multiples of four bars, with up to 512 bars total.
- **Bass.** A cycle contains one, two or four beats, with 48 ticks per beat. A normal rolling onset falls at ticks 12, 24 and
  36. Triplet onsets fall at 16 and 32 after the kick. Steps are sorted, leave the downbeat clear, and end before the next
  kick. `octave` is 0, 1 or 2 octaves above the bass note.

Preset files contain only musical data. Sonora accepts regular files in the folder itself, bounds file size, nesting,
section lengths and step counts, checks every field, and keeps factory IDs reserved. Format version, unknown properties,
invalid timings, symbolic links and duplicate IDs prevent a file from loading. Presets have no command, plugin, URL or
file-path fields. Reloading changes the menu catalog. Edits already applied to sets are saved as editable clips and locators.

The section maps use DJ intros/outros, builds and breakdowns as described in the producers' own lessons. The bass patterns
use common KBBB, offbeat, gallop and triplet rhythms. Section lengths, voicings and timing variations are Sonora presets.
[Dash Glitch, Psytrance build-ups and breaks](https://idmmag.com/tech/tutorials/create-compelling-psytrance-build-ups-breaks-drops-tutorial/),
[Protoculture, Basic Arrangement](https://www.sonicacademy.com/courses/progressive-trance-with-protoculture/tutorial-07-basic-arrangement),
[Mikas, Progressive Trance Intro, Breakdown and Drop](https://www.wemakedancemusic.com/en/news/how-to-arrange-trance-music-tutorial),
[E-Clip, Psytrance Bassline Processing](https://www.eclipmusic.com/post/complete-psytrance-bassline-processing).

## Implementation

The versioned factory catalog and user presets pass through `control/ProductionPresets` into the same typed arrangement
and bass models. `control/ProductionEdits` defines the Psytrance track recipe for general section roles and stages edits
through Sonora's normal track, clip and locator commands. MCP exposes the catalog and the same edits through
`production.catalog` and `workflow.production`. Adding a genre with a different track recipe requires a new mode in code.
The saved project carries role and progression metadata in each generated pitched track's source fragment. This makes
the tools usable after renaming the track and reopening the set. Earlier previews identify the parts from the complete
starter track sequence. Musical notes, locators and native devices use the existing save paths.
