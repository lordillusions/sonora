// Home has the full player. Keep its audio element in the document for same-tab navigation.
(() => {
    const gallery = document.querySelector("#plugin-list");
    const controls = document.querySelector(".gallery-nav");
    if (gallery && controls) {
        const [prev, next] = controls.querySelectorAll("button");
        const chooser = controls.querySelector("select");
        const step = () => gallery.children[1].offsetLeft - gallery.children[0].offsetLeft;
        function edges() {
            prev.disabled = gallery.scrollLeft <= 1;
            next.disabled = gallery.scrollLeft + gallery.clientWidth >= gallery.scrollWidth - 1;
        }
        prev.onclick = () => gallery.scrollBy({ left: -step() });
        next.onclick = () => gallery.scrollBy({ left: step() });
        chooser.onchange = () => {
            if (!chooser.value) return;
            const card = document.getElementById(chooser.value);
            gallery.scrollTo({ left: card.offsetLeft - gallery.children[0].offsetLeft });
            card.querySelector("h3").tabIndex = -1;
            card.querySelector("h3").focus({ preventScroll: true });
            chooser.value = "";
        };
        controls.hidden = false;
        gallery.addEventListener("scroll", edges);
        window.addEventListener("resize", edges);
        document.addEventListener("sonora-page", edges);
        edges();
    }

    const audio = document.querySelector("#full-song");
    if (!audio.hidden || !window.IntersectionObserver || location.protocol === "file:") return;
    const record = document.querySelector("#borrowed-lights");
    const mini = document.createElement("aside");
    mini.className = "now-playing";
    mini.hidden = true;
    mini.setAttribute("aria-label", "Now playing");
    mini.innerHTML = `<div class="wrap">
        <a href="index.html#borrowed-lights"><img src="assets/img/borrowed-lights-cover.svg" alt="" width="42" height="42">
        <span>Borrowed Lights<small>Shaviz</small></span></a>
        <time></time><input type="range" min="0" step="0.1" aria-label="Seek in Borrowed Lights">
        <time></time><button type="button" aria-label="Close player">×</button></div>`;
    const play = record.querySelector(".song-play").cloneNode(true);
    const [clock, length] = mini.querySelectorAll("time");
    const seek = mini.querySelector("input");
    clock.before(play);
    document.body.append(mini);

    let active = false, inView = true;
    function show() {
        mini.hidden = !active || (inView && record.isConnected);
        document.body.classList.toggle("listening", !mini.hidden);
    }
    new IntersectionObserver(([entry]) => {
        inView = entry.isIntersecting;
        show();
    }).observe(record);
    function sync() {
        clock.textContent = record.querySelector("#bl-clock").textContent;
        length.textContent = record.querySelector("#bl-duration").textContent;
        seek.max = record.querySelector("#bl-seek").max;
        seek.value = audio.currentTime;
        seek.setAttribute("aria-valuetext", clock.textContent + " of " + length.textContent);
        play.classList.toggle("playing", !audio.paused);
        play.setAttribute("aria-label", (audio.paused ? "Play" : "Pause") + " Borrowed Lights");
    }
    function dismiss() {
        audio.pause();
        active = false;
        show();
    }
    play.onclick = () => record.querySelector(".song-play").click();
    mini.querySelector("button:last-child").onclick = dismiss;
    seek.oninput = () => { audio.currentTime = Number(seek.value); };
    audio.addEventListener("play", () => { active = true; show(); });
    for (const name of ["loadedmetadata", "timeupdate", "play", "pause", "seeked"])
        audio.addEventListener(name, sync);
    audio.addEventListener("ended", dismiss);
    audio.addEventListener("error", dismiss);

    // Only enhance the static pages of this site after playback starts. A regular
    // visit, download, modified click or external link keeps browser behaviour.
    const blocks = [".skip", ".site-header", "main#main", ".site-footer"];
    function readPage(doc) {
        const parts = blocks.map(sel => doc.querySelector(sel));
        if (!parts.every(Boolean)) throw new Error("Unexpected page layout");
        return { parts, title: doc.title, lang: doc.documentElement.lang,
            metadata: [...doc.head.querySelectorAll('link[rel=canonical],link[rel=alternate],meta[name=description],meta[property^="og:"],script[type="application/ld+json"]')] };
    }
    const home = readPage(document);
    const key = url => url.pathname === "/index.html" ? "/" : url.pathname;
    const homeKey = key(location);
    let current = home;
    let currentKey = homeKey;
    let request;

    async function visit(url, back) {
        request?.abort();
        if (key(url) === currentKey) {
            if (!back) location.href = url.href;
            return;
        }
        const job = request = new AbortController();
        try {
            let page = home;
            if (key(url) !== homeKey) {
                const response = await fetch(url, { signal: job.signal });
                if (!response.ok || new URL(response.url).origin !== location.origin) throw new Error("Page unavailable");
                page = readPage(new DOMParser().parseFromString(await response.text(), "text/html"));
            }
            if (job.signal.aborted) return;
            if (!back) {
                history.replaceState({ y: scrollY }, "", location.href);
                history.pushState({}, "", url);
            }
            document.querySelectorAll("video").forEach(video => video.pause());
            current.parts.forEach((part, i) => part.replaceWith(page.parts[i]));
            current.metadata.forEach(node => node.remove());
            document.head.append(...page.metadata);
            document.title = page.title;
            document.documentElement.lang = page.lang;
            current = page;
            currentKey = key(url);
            document.dispatchEvent(new Event("sonora-page"));
            show();
            const target = document.getElementById(decodeURIComponent(url.hash.slice(1)));
            const focus = target || document.getElementById("main");
            if (!focus.hasAttribute("tabindex")) focus.tabIndex = -1;
            focus.focus({ preventScroll: true });
            if (target) target.scrollIntoView({ behavior: "instant" });
            else window.scrollTo({ top: back ? history.state?.y || 0 : 0, behavior: "instant" });
            window.goatcounter?.count?.({ path: url.pathname, title: page.title });
        } catch (error) {
            if (!job.signal.aborted) location.assign(url.href);
        }
    }
    document.addEventListener("click", event => {
        if ((!active && current === home) || event.defaultPrevented || event.button ||
            event.ctrlKey || event.metaKey || event.shiftKey || event.altKey) return;
        const link = event.target.closest("a[href]");
        if (!link || link.hasAttribute("download") || (link.target && link.target !== "_self")) return;
        const url = new URL(link.href);
        if (url.origin !== location.origin || !/^\/(?:[\w-]+\.html)?$/.test(url.pathname)) return;
        if (key(url) === currentKey) {
            request?.abort();
            // Home is served at both / and /index.html. Keep hash jumps in this document.
            if (current === home && (url.pathname !== location.pathname || url.search !== location.search)) {
                event.preventDefault();
                if (url.hash) location.hash = url.hash;
                else {
                    history.pushState({}, "", url);
                    window.scrollTo(0, 0);
                }
            }
            return;
        }
        event.preventDefault();
        visit(url, false);
    });
    window.addEventListener("popstate", () => visit(new URL(location.href), true));
})();
