#!/usr/bin/env python3
"""Replace the full mix, refresh its waveform and re-score the existing 32 s tour."""
import argparse
import array
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

SITE = Path(__file__).resolve().parents[2] / "site"
MEDIA = SITE / "assets" / "borrowed-lights"
SECONDS = 32

def peaks(source):
    # Decode a small mono proxy locally. Only the peaks are needed on page load.
    data = subprocess.check_output([
        "ffmpeg", "-v", "error", "-xerror", "-i", str(source), "-map", "0:a:0",
        "-ac", "1", "-ar", "8000", "-f", "s16le", "-"
    ])
    samples = array.array("h", data)
    if sys.byteorder != "little":
        samples.byteswap()
    count = 960
    values = []
    for i in range(count):
        part = samples[i * len(samples) // count:(i + 1) * len(samples) // count]
        rms = math.sqrt(sum(v*v for v in part) / len(part))
        values.append(.65 * rms + .35 * max(map(abs, part)))
    maximum = max(values)
    if not maximum:
        raise ValueError("The mix is silent")
    return [round(100 * (v / maximum) ** .83) for v in values]

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mix", type=Path)
    parser.add_argument("--video", type=Path, default=MEDIA / "tour.mp4", help="Existing silent or scored tour")
    parser.add_argument("--start", type=float, default=544 * 60 / 138, help="Tour excerpt start in seconds")
    args = parser.parse_args()
    info = json.loads(subprocess.check_output([
        "ffprobe", "-v", "error", "-show_entries","format=duration:stream=codec_name",
        "-select_streams", "a:0", "-of", "json", str(args.mix)
    ]))
    if not info["streams"] or info["streams"][0]["codec_name"] != "mp3":
        parser.error("Supply an MP3 file.")
    seconds = float(info["format"]["duration"])
    if not 0 <= args.start <= seconds - SECONDS:
        parser.error("The tour excerpt is outside this mix. Choose --start SECONDS.")
    MEDIA.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=MEDIA) as folder:
        tmp = Path(folder)
        shutil.copyfile(args.mix, tmp / "full.mp3")
        waveform = peaks(tmp / "full.mp3")
        subprocess.run([
            "ffmpeg","-v","error","-xerror","-i",str(args.video),"-ss",str(args.start),"-i",str(tmp / "full.mp3"),
            "-map","0:v:0","-map","1:a:0","-map_metadata","-1","-c:v","copy","-t",str(SECONDS),
            "-af","afade=t=in:d=0.10,afade=t=out:st=30.9:d=1.1","-c:a","aac","-b:a","224k",
            "-movflags","+faststart",str(tmp / "tour.mp4")
        ],check=True)
        digest = hashlib.sha256()
        for file in ("full.mp3","tour.mp4"):
            digest.update((tmp / file).read_bytes())
        rev = digest.hexdigest()[:12]
        index = SITE / "index.html"
        html = index.read_text()
        html,n = re.subn(r'(assets/borrowed-lights/(?:full\.mp3|tour\.mp4))\?v=[a-z0-9]+',r'\g<1>?v='+rev,html)
        if n < 2:
            raise ValueError("Missing media links")
        html,n = re.subn(r'data-peaks="[^"]*"', 'data-peaks="'+','.join(map(str,waveform))+'"',html)
        if n != 1:
            raise ValueError("Missing waveform")
        mm,ss = divmod(round(seconds),60)
        html,n = re.subn(r'(<time id="bl-duration">)[^<]*',rf'\g<1>{mm}:{ss:02}',html)
        if n != 1:
            raise ValueError("Missing duration")
        for file in ("full.mp3","tour.mp4"):
            (tmp / file).replace(MEDIA / file)
        index.write_text(html)
        print(f"Borrowed Lights  {mm}:{ss:02}  revision {rev}")

if __name__ == "__main__":
    main()
