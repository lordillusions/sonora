#!/usr/bin/env python3
"""Keep the home gallery and Download cards identical, including demo tracks."""
from pathlib import Path
import re

site = Path(__file__).resolve().parents[2] / "site"
download = (site / "download.html").read_text()
start = download.index('<section id="plugins">')
section = download[start:download.index('</section>', start) + len('</section>')]
cards = re.findall(r'<div class="card dl-card" id="([\w-]+)">.*?<h3>Sonora (.*?)</h3>', section, re.S)
if not cards:
    raise ValueError("No plugin cards in download.html")
options = '\n'.join(f'          <option value="{key}">{name}</option>' for key, name in cards)
toolbar = f'''    <div class="gallery-nav" hidden>
      <label>Jump to
        <select aria-controls="plugin-list">
          <option value="">Choose a plug-in</option>
{options}
        </select>
      </label>
      <button type="button" aria-label="Previous plug-ins" aria-controls="plugin-list">←</button>
      <button type="button" aria-label="Next plug-ins" aria-controls="plugin-list">→</button>
    </div>
    <div class="grid grid-3" id="plugin-list">'''
section = section.replace('    <div class="grid grid-3">', toolbar, 1)
section = section.replace('href="#first-launch"', 'href="download.html#first-launch"')
section = section.replace('href="index.html#borrowed-lights"', 'href="#borrowed-lights"')
home = site / "index.html"
html = home.read_text()
a = html.index('<section id="plugins">')
b = html.index('</section>', a) + len('</section>')
home.write_text(html[:a] + section + html[b:])
