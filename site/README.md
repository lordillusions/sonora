# Sonora DAW website

The site presents the studio, plays the current sound demos and links to the official DAW and plug-in installers. Visit [sonoradaw.com](https://sonoradaw.com/) or [download Sonora DAW](https://sonoradaw.com/download.html).

## Preview locally

Run these commands from the directory containing this README, then open <http://localhost:8794/>.

```bash
python3 check_links.py
python3 -m http.server 8794
```

## Content and publishing

- Edit the plug-in cards in `site/download.html`, then run `python3 scripts/site/sync_plugins.py` from the repository root. It refreshes the static gallery in `site/index.html` including captions, poster images and installers.
- After playback starts, `assets/listening.js` keeps the original MP3 connected across internal links and history navigation. All pages share the header, main and footer structure. Verify playback on desktop and mobile through Features, Download, Back, and the mini player’s link to the full track. Playing a video pauses the song.

- `index.html#studio-demo` shows the 32-second tour of **Borrowed Lights** by Shaviz. The original eight-track film is at `#groove-demo`. The full song is at `#borrowed-lights`. The recording and tour are demo media, separate from the software license.
- For the full song, use the MP3 as exported. Run `python3 scripts/site/update_borrowed_lights.py "/path/to/mix.mp3"` from the Sonora development repository with FFmpeg and ffprobe installed. This refreshes the waveform, duration, cache keys and tour soundtrack without encoding the video again. The excerpt starts at bar 137 at 138 BPM. Use `--start SECONDS` to adjust the excerpt and check picture sync if the arrangement changed. Preview, then publish `index.html`, `assets/borrowed-lights/full.mp3` and `assets/borrowed-lights/tour.mp4` together. The song URL stays the same.
- `assets/demos/` contains H.264/AAC MP4s and matching WebVTT files. English files live at the top level and Portuguese files in the pt subdirectory. Narrated videos have language links that also work without JavaScript. Posters, studio screenshots and the social preview are in `assets/img/`. Update the clip, captions, poster and descriptive copy together.
- The pages are static HTML with shared CSS and JavaScript. The download page selects the current platform where it can. GoatCounter records visits and installer clicks. The FAQ describes website and app privacy separately.
- Update versioned download links to match the files attached to [Sonora Releases](https://github.com/lordillusions/sonora/releases). Keep updater feeds and pack catalogue signatures paired with their release artifacts.
- The [Sonora source repository](https://github.com/lordillusions/sonora) includes the website in `site/`. The [website repository](https://github.com/lordillusions/sonora-site) serves the published files from its root via GitHub Pages and the custom domain.
- Maintain the language links between the English, Portuguese and Spanish comparison pages. Add new pages to `sitemap.xml` and check their canonical URLs and Open Graph metadata.

© 2026 Wellington Chaves (Lordillusions). Ableton and Live are trademarks of Ableton AG. Sonora is an independent project.
