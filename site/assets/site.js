// Sonora website: mobile menu, screenshot lightbox, the download for the visitor's system and download counting.
// The system is read from the browser and only picks which link is shown first. Visits and download clicks are counted
// by GoatCounter (count.js, loaded by each page): no cookies, no personal data, only page, referrer, country and the
// file name. When count.js is blocked, the counting below does nothing.
(function ()
{
    document.addEventListener("click", function (event) {
        var toggle = event.target.closest(".nav-toggle");
        var nav = document.getElementById("nav");
        if (!nav || (!toggle && !event.target.closest("#nav a"))) return;
        var show = !!toggle && !nav.classList.contains("open");
        nav.classList.toggle("open", show);
        document.querySelector(".nav-toggle").setAttribute("aria-expanded", String(show));
    });
    document.addEventListener("keydown", function (event) {
        if (event.key === "Escape" && document.querySelector("#nav.open")) {
            var toggle = document.querySelector(".nav-toggle");
            toggle.click();
            toggle.focus();
        }
    });

    var box = document.createElement("div");
    box.className = "lightbox";
    box.setAttribute("role", "dialog");
    box.setAttribute("aria-modal", "true");
    box.setAttribute("aria-label", "Screenshot, enlarged. Press Escape to close.");
    box.tabIndex = -1;
    var big = document.createElement("img");
    big.alt = "";
    box.appendChild(big);
    document.body.appendChild(box);

    var opener = null;
    function close()
    {
        if (!box.classList.contains("open")) return;
        box.classList.remove("open");
        big.removeAttribute("src");
        if (opener) opener.focus();
    }
    function open(img)
    {
        if (window.innerWidth < 640) return; // phones already show the image full width
        opener = img;
        big.src = img.currentSrc || img.src;
        big.alt = img.alt;
        box.classList.add("open");
        box.focus();
    }
    box.addEventListener("click", close);
    document.addEventListener("keydown", function (e) { if (e.key === "Escape") close(); });

    function setupPage()
    {
        close();
        opener = null;
        var main = document.getElementById("main");
        if (main.dataset.initialized) return;
        main.dataset.initialized = "true";
        document.querySelectorAll(".shot img").forEach(function (img)
        {
            // Screenshots can be enlarged with the mouse or the keyboard.
            img.tabIndex = 0;
            img.setAttribute("role", "button");
            img.setAttribute("aria-label", "Enlarge screenshot: " + img.alt);
            img.addEventListener("click", function () { open(img); });
            img.addEventListener("keydown", function (e)
            {
                if (e.key === "Enter" || e.key === " ") { e.preventDefault(); open(img); }
            });
        });

        var year = document.getElementById("year");
        if (year) year.textContent = String(new Date().getFullYear());

        // Download for this computer: "mac", "windows", "linux", or null (phones, tablets, unknown).
        function detectSystem()
        {
            var ua = navigator.userAgent || "";
            var platform = (navigator.userAgentData && navigator.userAgentData.platform) || navigator.platform || "";
            if (/iPhone|iPad|iPod|Android/i.test(ua) || (/Mac/i.test(platform) && navigator.maxTouchPoints > 1)) return null;
            if (/Mac/i.test(platform) || /Mac OS X/.test(ua)) return "mac";
            if (/Win/i.test(platform) || /Windows/.test(ua)) return "windows";
            if (/Linux|X11/i.test(platform) || /Linux/.test(ua)) return "linux";
            return null;
        }
        var systems = {
            mac: { name: "Mac", note: "Sonora for Mac needs macOS 13 or later on an Apple silicon Mac (M1 or newer)." },
            windows: { name: "Windows", note: "Installer for 64-bit Windows 10 and 11." },
            linux: { name: "Linux", note: "Debian package for 64-bit Linux. An AppImage is also available below." }
        };
        var system = detectSystem();
        document.querySelectorAll("[data-os-label]").forEach(function (link)
        {
            if (system) link.textContent = link.getAttribute("data-os-label") + " " + systems[system].name;
        });
        var card = system && document.querySelector('.dl-card[data-os="' + system + '"]');
        var primary = document.getElementById("dl-primary");
        if (card)
        {
            card.classList.add("main");
            var tag = document.createElement("span");
            tag.className = "badge badge-soft dl-yours";
            tag.textContent = "Your system";
            card.insertBefore(tag, card.firstChild);
            var first = card.querySelector("a.btn");
            first.classList.remove("btn-ghost");
            first.classList.add("btn-primary");
            card.parentNode.insertBefore(card, card.parentNode.firstChild); // shown first
            if (primary)
            {
                primary.href = first.href;
                primary.textContent = "Download for " + systems[system].name;
                document.getElementById("dl-note").textContent = systems[system].note + " Not your system? See all downloads below.";
            }
        }


        // Every demo has two picture edits, both with matching captions and the same soundtrack.
        var selectors = document.querySelectorAll(".film-language");
        if (selectors.length) {
            var preference = new URLSearchParams(location.search).get("lang");
            if (preference !== "en" && preference !== "pt") {
                try { preference = sessionStorage.getItem("demo-language"); } catch (_) {}
            }
            if (preference !== "en" && preference !== "pt") preference = /^pt/i.test(navigator.language) ? "pt" : "en";

            function chooseLanguage(menu, language) {
                var video = document.getElementById(menu.dataset.film);
                var link = menu.querySelector('[data-lang="' + language + '"]');
                var source = video.querySelector("source");
                if (source.getAttribute("src") === link.getAttribute("href")) return;
                var pending = video._languageResume;
                var resume = pending || { time: video.currentTime, playing: !video.paused && !video.ended,
                    captions: video.textTracks.length && video.textTracks[0].mode === "showing" };
                var url = link.getAttribute("href");
                var oldTrack = video.querySelector("track");
                var track = document.createElement("track");
                track.kind = "captions";
                track.srclang = language === "pt" ? "pt-BR" : "en";
                track.label = link.textContent;
                track.src = url.replace(/\.mp4$/, ".vtt");
                track.default = !!resume.captions;
                video.replaceChild(track, oldTrack);
                video.poster = "assets/img/" + (language === "pt" ? "pt/" : "") + "demo-" + menu.dataset.film.slice(5) + ".webp";
                source.setAttribute("src", url);
                video.querySelector("a").setAttribute("href", url);
                menu.querySelectorAll("[data-lang]").forEach(function (item) {
                    if (item === link) item.setAttribute("aria-current", "true");
                    else item.removeAttribute("aria-current");
                });
                video._languageResume = resume;
                video.onloadedmetadata = function () {
                    video.onloadedmetadata = null;
                    video._languageResume = null;
                    if (resume.time > 0 && isFinite(video.duration)) video.currentTime = Math.min(resume.time, video.duration);
                    if (resume.playing) video.play().catch(function () {});
                };
                video.load();
            }
            selectors.forEach(function (menu) {
                chooseLanguage(menu, preference);
                menu.addEventListener("click", function (event) {
                    var link = event.target.closest("[data-lang]");
                    if (!link || event.ctrlKey || event.metaKey || event.shiftKey || event.altKey) return;
                    event.preventDefault();
                    var lang = link.dataset.lang;
                    try { sessionStorage.setItem("demo-language", lang); } catch (_) {}
                    selectors.forEach(function (other) { chooseLanguage(other, lang); });
                });
            });
        }

    }
    setupPage();
    document.addEventListener("sonora-page", setupPage);

    // A click on a release file counts as a "download/<file name>" event in GoatCounter (version included).
    document.addEventListener("click", function (e)
    {
        var link = e.target.closest && e.target.closest('a[href*="/releases/download/"]');
        if (!link || !window.goatcounter || !window.goatcounter.count) return;
        var file = link.href.split("/").pop();
        window.goatcounter.count({ path: "download/" + file, title: "Download " + file, event: true });
    });
})();
