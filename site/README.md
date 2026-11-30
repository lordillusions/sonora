# Sonora DAW website

The site presents the studio, plays the current sound demos and links to the official DAW and plug-in installers. Visit [sonoradaw.com](https://sonoradaw.com/) or [download Sonora DAW](https://sonoradaw.com/download.html).

## Preview locally

Run these commands from the directory containing this README, then open <http://localhost:8794/>.

```bash
python3 check_links.py
python3 -m http.server 8794
```

## Content and publishing

- `index.html#studio-demo` plays the 20-second **Sonora DAW Demo Prog Psytrance** session at 138 BPM. The ten product cards under `download.html#plugins` each have English and Brazilian Portuguese video edits with matching captions, an interface image and an installer link.
- `assets/demos/` contains H.264/AAC MP4s and matching WebVTT files. English files live at the top level and Portuguese files in the pt subdirectory. Each player has language links that also work without JavaScript. Posters, studio screenshots and the social preview are in `assets/img/`. Update the clip, captions, poster and descriptive copy together.
- The pages are static HTML with shared CSS and JavaScript. The download page selects the current platform where it can. GoatCounter records visits and installer clicks. The FAQ describes website and app privacy separately.
- Update versioned download links to match the files attached to [Sonora Releases](https://github.com/lordillusions/sonora/releases). Keep updater feeds and pack catalogue signatures paired with their release artifacts.
- The [Sonora source repository](https://github.com/lordillusions/sonora) includes the website in `site/`. The [website repository](https://github.com/lordillusions/sonora-site) serves the published files from its root via GitHub Pages and the custom domain.
- Maintain the language links between the English, Portuguese and Spanish comparison pages. Add new pages to `sitemap.xml` and check their canonical URLs and Open Graph metadata.

© 2026 Wellington Chaves (Lordillusions). Ableton and Live are trademarks of Ableton AG. Sonora is an independent project.
