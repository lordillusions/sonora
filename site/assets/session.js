(() => {
    const song = document.querySelector("#full-song");
    const video = document.querySelector("#tour");
    const watch = document.querySelector(".tour-start");
    const player = document.querySelector(".wave-player");
    const button = player.querySelector(".song-play");
    const seek = player.querySelector("input");
    const hint = player.querySelector("output");
    const canvas = player.querySelector("canvas");
    const context = canvas.getContext("2d");
    const elapsed = document.querySelector("#bl-clock");
    const total = document.querySelector("#bl-duration");
    const peaks = canvas.dataset.peaks.split(",").map(Number);
    const [minutes, seconds] = total.textContent.split(":").map(Number);
    let duration = minutes * 60 + seconds;
    let pending = null;
    let hover = null;
    let bars = [];

    // One soundtrack at a time, including the earlier studio demo below.
    document.addEventListener("play", event => {
        if (!(event.target instanceof HTMLMediaElement)) return;
        document.querySelectorAll("video, audio").forEach(other => {
            if (other !== event.target && !other.paused) other.pause();
        });
    }, true);

    // Keep native controls if the enhancement cannot load.
    watch.hidden = false;
    video.controls = false;
    function startTour() {
        watch.hidden = true;
        video.controls = true;
        video.play().catch(() => { video.controls = true; });
    }
    watch.addEventListener("click", startTour);
    video.addEventListener("click", () => { if (!watch.hidden) startTour(); });
    video.addEventListener("play", () => { watch.hidden = true; video.controls = true; });
    video.addEventListener("ended", () => {
        watch.hidden = false;
        video.controls = false;
        video.currentTime = 0;
    });
    if (!context || !window.ResizeObserver || peaks.length < 2) return;

    function time(value) {
        const whole = Math.floor(value);
        return Math.floor(whole / 60) + ":" + String(whole % 60).padStart(2, "0");
    }

    function paint() {
        const width = canvas.clientWidth, height = canvas.clientHeight;
        const fraction = Number(seek.value) / duration;
        context.clearRect(0, 0, width, height);
        const step = width / bars.length;
        bars.forEach((level, i) => {
            const x = i * step, h = Math.max(3, height * level * .98);
            context.fillStyle = i / bars.length < fraction ? "#b7f36b" :
                hover !== null && i / bars.length <= hover ? "#9ae9db" : "#75888d";
            context.fillRect(x, (height - h) * .5, Math.max(1, step - 1.35), h);
        });
        if (hover !== null) {
            context.fillStyle = "#fff";
            context.fillRect(Math.min(width - 1, hover * width), 0, 1, height);
        }
    }

    new ResizeObserver(() => {
        const w = canvas.clientWidth, h = canvas.clientHeight;
        const scale = window.devicePixelRatio || 1;
        canvas.width = Math.round(w * scale);
        canvas.height = Math.round(h * scale);
        context.setTransform(scale, 0, 0, scale, 0, 0);
        const count = Math.max(1, Math.min(peaks.length, Math.floor(w / 4)));
        bars = Array.from({ length: count }, (_, i) => {
            const section = peaks.slice(Math.floor(i * peaks.length / count), Math.floor((i + 1) * peaks.length / count));
            return (Math.max(...section) + section.reduce((a,b) => a + b, 0) / section.length) / 200;
        });
        paint();
    }).observe(canvas);

    function sync() {
        const pos = pending ?? (song.ended ? duration : song.currentTime);
        seek.value = pos;
        elapsed.textContent = time(pos);
        seek.setAttribute("aria-valuetext", elapsed.textContent + " of " + total.textContent);
        paint();
    }
    function toggle() {
        const playing = !song.paused && !song.ended;
        button.classList.toggle("playing", playing);
        button.setAttribute("aria-label", (playing ? "Pause" : "Play") + " Borrowed Lights");
    }
    function fallback() {
        player.before(song);
        player.hidden = true;
        song.hidden = false;
        song.controls = true;
    }
    button.addEventListener("click", () => {
        if (!song.paused) song.pause();
        else song.play().catch(error => { if (error.name !== "AbortError") fallback(); });
    });
    song.addEventListener("error", fallback);
    song.addEventListener("loadedmetadata", () => {
        if (!(song.duration > 0 && Number.isFinite(song.duration))) return;
        duration = song.duration;
        seek.max = duration;
        total.textContent = time(Math.round(duration));
        if (pending !== null) {
            song.currentTime = Math.min(pending, duration);
            pending = null;
        }
        sync();
    });
    function jump(to) {
        const position = Math.max(0, Math.min(duration, to));
        if (song.readyState === 0) {
            pending = position;
            if (song.networkState !== song.NETWORK_LOADING) song.load();
        } else {
            song.currentTime = position;
        }
        sync();
    }
    seek.max = duration;
    seek.addEventListener("input", () => jump(Number(seek.value)));
    seek.addEventListener("keydown", event => {
        if (event.key !== "ArrowLeft" && event.key !== "ArrowRight") return;
        event.preventDefault();
        jump(Number(seek.value) + (event.key === "ArrowRight" ? 5 : -5));
    });
    seek.addEventListener("pointermove", event => {
        const box = seek.getBoundingClientRect();
        hover = Math.max(0, Math.min(1, (event.clientX - box.left) / box.width));
        hint.textContent = time(duration * hover);
        hint.style.left = Math.max(20, Math.min(box.width - 20, hover * box.width)) + "px";
        hint.hidden = false;
        paint();
    });
    function clearHint() { hover = null; hint.hidden = true; paint(); }
    seek.addEventListener("pointerleave", clearHint);
    seek.addEventListener("pointercancel", clearHint);
    ["play", "pause", "ended"].forEach(name => song.addEventListener(name, toggle));
    ["timeupdate", "seeked", "ended"].forEach(name => song.addEventListener(name, sync));
    // The recording must stay connected when the page content changes.
    song.hidden = true;
    document.body.append(song);
    player.hidden = false;
    sync();
})();
