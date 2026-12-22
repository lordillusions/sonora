# Sonora DAW

Record audio, program MIDI and mix a track in a free, open-source studio for macOS, Windows and Linux. Work in Arrangement or launch clips in Session, play your own plug-ins, and invite another producer into the same project.

## Download

Latest version: **0.1.96**

| Platform | Installer |
| --- | --- |
| macOS 13 or later · Apple silicon | [Download for Mac (.dmg)](https://github.com/lordillusions/sonora/releases/download/v0.1.96/Sonora-0.1.96.dmg) |
| Windows 10 or 11 · x64 | [Download for Windows (.exe)](https://github.com/lordillusions/sonora/releases/download/v0.1.96/Sonora-0.1.96-windows-x64-setup.exe) |
| Debian / Ubuntu · x64 | [Download the Debian package (.deb)](https://github.com/lordillusions/sonora/releases/download/v0.1.96/sonora_0.1.96_amd64.deb) |
| Other Linux distributions · x64 | [Download the AppImage](https://github.com/lordillusions/sonora/releases/download/v0.1.96/Sonora-0.1.96-x86_64.AppImage) |

[Installation and first launch](https://sonoradaw.com/download.html#first-launch) · [Release notes, checksums and previous versions](https://github.com/lordillusions/sonora/releases)

## Hear Sonora in a real session

[![See the Borrowed Lights arrangement in Sonora DAW](site/assets/img/borrowed-lights.webp)](https://sonoradaw.com/#studio-demo)

Shaviz produced, mixed and mastered **Borrowed Lights** entirely in Sonora DAW. [Play the full track](https://sonoradaw.com/#borrowed-lights) or [watch the 32-second studio tour](https://sonoradaw.com/#studio-demo) from the CPU meter and Prism to Mix Check and Sonora Master. The [eight-track psytrance session](https://sonoradaw.com/#groove-demo) is also available in English and Brazilian Portuguese.

## DJ View with Auto Mix

[![Two decks playing at 138 BPM with Auto Mix engaged in Sonora DAW](site/assets/img/dj-automix.webp)](https://sonoradaw.com/features.html#dj)

Here **Borrowed Lights** blends into the next track over 16 bars. Follow the kick sync on both waveforms and take over with the crossfader whenever you like.

## Free instruments and effects

[Explore all eleven plug-ins](https://sonoradaw.com/#plugins) on the home page. They run inside Sonora DAW and are available as individual VST3 installers for Apple silicon Macs.

| Plug-in | Listen for |
| --- | --- |
| [Master](https://sonoradaw.com/download.html#master) | Nine mastering modules with assisted settings, multiband processing and a final ceiling. |
| [Phase Align](https://sonoradaw.com/download.html#phase-align) | A controlled bass-polarity test on Straight Drop, before and after native phase alignment against the kick. |
| [Kickstract](https://sonoradaw.com/download.html#kickstract) | The extracted kick and delta from two bars of “Yellow” by Morten Granau & Phaxe, using factory settings. |
| [Stutter](https://sonoradaw.com/download.html#stutter) | A solo vocal retriggered in eighths and sixteenths, with the dry phrase for comparison. |
| [Prism](https://sonoradaw.com/download.html#prism) | A wavetable arpeggio opening into unison. |
| [Curve LFO](https://sonoradaw.com/download.html#curve-lfo) | Rolling-bass ducking, a stereo auto-pan on the arp and a sixteenth-note trance gate on the pad. |
| [Hush](https://sonoradaw.com/download.html#hush) | Soft-mode resonance reduction on warm keys, compared at the same gain. |
| [Correlation](https://sonoradaw.com/download.html#correlation) | A wide lead folding down to mono over a centred kick. |
| [Sweep](https://sonoradaw.com/download.html#sweep) | A two-bar riser switching between white noise and supersaw. |
| [Phrase](https://sonoradaw.com/download.html#phrase) | Phrase-generated MIDI driving an atmospheric Prism pluck. |
| [Seraph](https://sonoradaw.com/download.html#seraph) | A solo voice becoming a choir and pulsing through a trance gate. |

## From the first note to the master

| [Prism](https://sonoradaw.com/features.html#instruments) · Shape the answering pluck | [Resynth](https://sonoradaw.com/features.html#instruments) · Turn audio into an instrument |
| --- | --- |
| ![Prism wavetable and modulation](site/assets/img/prism.webp) | ![Resynth harmonic analysis of eight notes](site/assets/img/resynth.webp) |
| **[Mix Check](https://sonoradaw.com/features.html#mixing)** · Inspect 61 channels | **[Sonora Master](https://sonoradaw.com/features.html#mixing)** · Set the final ceiling |
| ![Mix Check on Borrowed Lights](site/assets/img/mix-check.webp) | ![Sonora Master output and gain reduction](site/assets/img/master-view.webp) |

<details>
<summary>See Share and Sonora AI</summary>

| [Share a session](https://sonoradaw.com/features.html#collab) | [Ask Sonora AI](https://sonoradaw.com/features.html#agent) |
| --- | --- |
| <img src="site/assets/img/collab-panel.webp" alt="Collaborate with editors and listeners" width="430"> | <img src="site/assets/img/assistant.webp" alt="Sonora AI project assistant and audio attachments" width="230"> |

</details>

## Inside the studio

- Export the mix, one track or separate stems as WAV, AIFF, FLAC, MP3 or Ogg Vorbis.
- Record and edit audio and MIDI, warp clips to the project tempo, draw automation and mix through racks, groups and returns.
- Open and save Ableton Live 12 sets. See which devices and plug-in formats transfer in the [compatibility guide](https://sonoradaw.com/compatibility.html).
- Play built-in instruments including Prism and Resynth, host VST3, VST2 and macOS Audio Units, and map a MIDI controller.
- Share a transport and edit a project together over a local network or an internet relay.
- Connect the optional assistant or an MCP client to edit tracks, notes, devices and automation.

[User guide](docs/UI_GUIDE.md) · [Feature list](https://sonoradaw.com/features.html) · [Roadmap](docs/ROADMAP.md)

## Support

Sonora is free and stays free. Hosting, collaboration servers, AI tools and a lot of evenings go into it; if it helps
you make music, you can [buy me a coffee on Ko-fi](https://ko-fi.com/lordillusions). Monthly supporters can have their
name in Sonora's About window and on [sonoradaw.com](https://sonoradaw.com/about.html#supporters).

## Build from source

macOS 13 or later on Apple silicon, Xcode command-line tools, CMake and Ninja.

```bash
scripts/bootstrap.sh                                   # fetches JUCE and Skia
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/tests/sonora_tests
open build/src/Sonora_artefacts/Debug/Sonora.app
```

The Sonora Prism VST3 plug-in: `cmake --build build --target SonoraPrism_VST3`. Linux and Windows builds:
[docs/PLATFORMS.md](docs/PLATFORMS.md). Installers: [docs/INSTALLERS.md](docs/INSTALLERS.md). How the code is
organised: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Contributing

Bug reports, feature requests and pull requests are welcome through GitHub Issues and Discussions. Please include
your operating system and Sonora version, what you did, and a small set that shows the problem when you can.

## License and trademarks

Sonora is licensed under the GNU Affero General Public License v3.0 or later (see [LICENSE](LICENSE)); it is built
with JUCE under its AGPL option. VST2 hosting uses FST (git.iem.at/zmoelnig/FST, GPL-3.0-or-later), interface headers
written without Steinberg's SDK. VST is a trademark of Steinberg Media Technologies GmbH. Updates use Sparkle (macOS)
and WinSparkle (Windows), both MIT-licensed, and Monocypher (CC0 / BSD-2-Clause) to check signatures on Linux.
MP3 export uses [LAME](https://lame.sourceforge.io/) 3.100 (LGPL). CMake builds the encoder from pinned source.
The app includes its license in Resources/LAME-COPYING.txt.

The optional Seraph Voices sample pack (downloaded only when you ask, from the Browser's Packs) holds a selection of
recordings from "VocalSet: A Singing Voice Dataset" by Julia Wilkins, Prem Seetharaman, Alison Wahl and Bryan Pardo
(https://doi.org/10.5281/zenodo.1193957), licensed under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/),
selected, trimmed and levelled. Music made with these voices needs the same credit where credits go; Seraph shows the
line, ready to copy, whenever a pack voice sings.

Ableton and Live are trademarks of Ableton AG. Sonora is an independent project, not affiliated with or endorsed
by Ableton. Sonora contains no Ableton code or content; it reads and writes
sets through their file format.
