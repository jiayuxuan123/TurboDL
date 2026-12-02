/* TurboDL site behaviour: light/dark theme toggle, scrolled header state,
   tabbed syntax-highlighted IDE window, modal navigation, copy controls,
   runtime switches, doc spy, and language prompt. */

(function () {
  "use strict";

  var root = document.documentElement;
  var systemDark = window.matchMedia
    ? window.matchMedia("(prefers-color-scheme: dark)")
    : { matches: false };
  var reducedMotion = window.matchMedia
    ? window.matchMedia("(prefers-reduced-motion: reduce)")
    : { matches: false };
  var lastTrigger = null;

  function all(scope, selector) {
    return Array.prototype.slice.call((scope || document).querySelectorAll(selector));
  }

  function effectiveDark() {
    var chosen = root.getAttribute("data-theme");
    if (chosen === "dark") return true;
    if (chosen === "light") return false;
    return systemDark.matches;
  }

  function syncTheme() {
    var dark = effectiveDark();
    var zh = root.lang && root.lang.indexOf("zh") === 0;
    all(document, "[data-theme-toggle]").forEach(function (button) {
      button.setAttribute("aria-pressed", dark ? "true" : "false");
      button.setAttribute(
        "aria-label",
        dark
          ? (zh ? "切换到浅色主题" : "Switch to light theme")
          : (zh ? "切换到深色主题" : "Switch to dark theme")
      );
    });
    var color = dark ? "#121212" : "#FFFFFF";
    all(document, 'meta[name="theme-color"]').forEach(function (meta) {
      meta.setAttribute("content", color);
    });
  }

  function initTheme() {
    all(document, "[data-theme-toggle]").forEach(function (button) {
      button.addEventListener("click", function () {
        var next = effectiveDark() ? "light" : "dark";
        root.classList.add("theme-switching");
        root.setAttribute("data-theme", next);
        try {
          localStorage.setItem("theme", next);
        } catch (_) {}
        syncTheme();
        void root.offsetHeight;
        window.requestAnimationFrame(function () {
          root.classList.remove("theme-switching");
        });
      });
    });
    if (systemDark.addEventListener) {
      systemDark.addEventListener("change", function () {
        var chosen = root.getAttribute("data-theme");
        if (chosen !== "light" && chosen !== "dark") syncTheme();
      });
    }
    syncTheme();
  }

  function initHeaderScroll() {
    var header = document.querySelector("[data-site-header]");
    if (!header) return;
    function sync() {
      header.toggleAttribute("data-scrolled", window.scrollY > 10);
    }
    window.addEventListener("scroll", sync, { passive: true });
    sync();
  }

  function initCodeTabs() {
    all(document, "[data-code-tabs]").forEach(function (box) {
      var tabs = all(box, "[data-code-tab]");
      var panels = all(box, "[data-code-panel]");
      function activate(target, moveFocus) {
        var id = target.getAttribute("data-code-tab");
        tabs.forEach(function (t) {
          var on = t.getAttribute("data-code-tab") === id;
          t.setAttribute("aria-selected", on ? "true" : "false");
          t.setAttribute("tabindex", on ? "0" : "-1");
        });
        panels.forEach(function (p) {
          p.hidden = p.getAttribute("data-code-panel") !== id;
        });
        if (moveFocus) target.focus();
      }
      tabs.forEach(function (tab, i) {
        tab.setAttribute("tabindex", tab.getAttribute("aria-selected") === "true" ? "0" : "-1");
        tab.addEventListener("click", function () { activate(tab, false); });
        tab.addEventListener("keydown", function (event) {
          var next = -1;
          if (event.key === "ArrowRight") next = (i + 1) % tabs.length;
          else if (event.key === "ArrowLeft") next = (i - 1 + tabs.length) % tabs.length;
          else if (event.key === "Home") next = 0;
          else if (event.key === "End") next = tabs.length - 1;
          if (next >= 0) {
            event.preventDefault();
            activate(tabs[next], true);
          }
        });
      });
    });
  }

  function openDialog(dialog, trigger) {
    if (!dialog || dialog.open) return;
    lastTrigger = trigger || document.activeElement;
    if (typeof dialog.showModal === "function") dialog.showModal();
    else dialog.setAttribute("open", "");
    document.body.classList.add("dialog-open");
    var first = dialog.querySelector("[autofocus], button, a[href]");
    if (first) first.focus({ preventScroll: true });
  }

  function closeDialog(dialog) {
    if (!dialog || !dialog.open) return;
    if (typeof dialog.close === "function") dialog.close();
    else dialog.removeAttribute("open");
    document.body.classList.remove("dialog-open");
    if (lastTrigger && lastTrigger.focus) lastTrigger.focus({ preventScroll: true });
  }

  function initDialog(dialog, openSelector, closeSelector) {
    if (!dialog) return;
    all(document, openSelector).forEach(function (button) {
      button.addEventListener("click", function () { openDialog(dialog, button); });
    });
    all(dialog, closeSelector).forEach(function (button) {
      button.addEventListener("click", function () { closeDialog(dialog); });
    });
    dialog.addEventListener("click", function (event) {
      if (event.target === dialog) closeDialog(dialog);
    });
    dialog.addEventListener("cancel", function (event) {
      event.preventDefault();
      closeDialog(dialog);
    });
    dialog.addEventListener("close", function () {
      document.body.classList.remove("dialog-open");
    });
  }

  function initMenus() {
    var menu = document.getElementById("mobile-menu");
    var menuButton = document.querySelector("[data-menu-open]");
    initDialog(menu, "[data-menu-open]", "[data-menu-close]");
    if (menu && menuButton) {
      menu.addEventListener("close", function () { menuButton.setAttribute("aria-expanded", "false"); });
      menuButton.addEventListener("click", function () { menuButton.setAttribute("aria-expanded", "true"); });
    }
    initDialog(document.getElementById("doc-toc-dialog"), "[data-doc-toc-open]", "[data-doc-toc-close]");
  }

  function writeClipboard(text) {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      return navigator.clipboard.writeText(text);
    }
    return new Promise(function (resolve, reject) {
      var area = document.createElement("textarea");
      area.value = text;
      area.setAttribute("readonly", "");
      area.style.position = "fixed";
      area.style.opacity = "0";
      document.body.appendChild(area);
      area.select();
      try {
        document.execCommand("copy");
        resolve();
      } catch (error) {
        reject(error);
      } finally {
        area.remove();
      }
    });
  }

  function copyLabel(button) {
    return button.querySelector(".copy-label") || button.querySelector("span") || button;
  }

  function flashCopied(button) {
    var label = copyLabel(button);
    var original = label.textContent;
    label.textContent = document.documentElement.lang === "zh" ? "已复制" : "Copied";
    window.setTimeout(function () { label.textContent = original; }, 1400);
  }

  function labelForLanguage(button) {
    var zh = document.documentElement.lang === "zh";
    var label = copyLabel(button);
    if (label && label.classList.contains("copy-label")) {
      label.textContent = zh ? "复制" : "Copy";
    } else if (button.hasAttribute("data-copy")) {
      label.textContent = zh ? "复制" : "Copy";
      button.setAttribute("aria-label", zh ? "复制" : "Copy");
    }
  }

  function initCopyControls() {
    all(document, "[data-copy-code]").forEach(function (button) {
      var block = button.closest("[data-code-block]");
      var code = block && block.querySelector("code");
      if (!code) return;
      labelForLanguage(button);
      button.addEventListener("click", function () {
        var raw = code.getAttribute("data-raw");
        var text = raw !== null ? raw : code.textContent;
        writeClipboard(text).then(function () { flashCopied(button); });
      });
    });

    all(document, "[data-copy]").forEach(function (button) {
      labelForLanguage(button);
      button.addEventListener("click", function () {
        var source = document.querySelector(button.getAttribute("data-copy"));
        if (!source) return;
        writeClipboard((source.value || source.textContent || "").trim()).then(function () {
          flashCopied(button);
        });
      });
    });
  }

  function initSwitches() {
    all(document, '[role="switch"]').forEach(function (control) {
      function render() {
        var on = control.getAttribute("aria-checked") === "true";
        var label = control.querySelector(".switch-label");
        if (label) label.textContent = control.getAttribute(on ? "data-on-label" : "data-off-label") || "";
      }
      render();
      control.addEventListener("click", function () {
        control.setAttribute("aria-checked", control.getAttribute("aria-checked") === "true" ? "false" : "true");
        render();
      });
    });
  }

  function initDocSpy() {
    var body = document.querySelector(".doc-body");
    if (!body || !("IntersectionObserver" in window)) return;
    var links = all(document, '.toc a[href^="#"]');
    if (!links.length) return;
    var byId = {};
    links.forEach(function (link) {
      var id = link.getAttribute("href").slice(1);
      if (!byId[id]) byId[id] = [];
      byId[id].push(link);
    });
    var observer = new IntersectionObserver(
      function (entries) {
        var active = null;
        entries.forEach(function (entry) { if (entry.isIntersecting) active = entry.target; });
        if (!active) return;
        links.forEach(function (link) { link.classList.remove("active"); link.removeAttribute("aria-current"); });
        (byId[active.id] || []).forEach(function (link) {
          link.classList.add("active");
          link.setAttribute("aria-current", "location");
        });
      },
      { rootMargin: "-18% 0px -68% 0px", threshold: 0.01 }
    );
    all(body, "h2[id], h3[id]").forEach(function (heading) {
      if (byId[heading.id]) observer.observe(heading);
    });
  }

  function initManualNav() {
    var nav = document.querySelector(".manual-nav");
    if (!nav || !window.matchMedia) return;
    var mobile = window.matchMedia("(max-width: 980px)");
    var sync = function () {
      if (mobile.matches) nav.removeAttribute("open");
      else nav.setAttribute("open", "");
    };
    sync();
    if (mobile.addEventListener) mobile.addEventListener("change", sync);
  }

  function initLanguageSuggestion() {
    var key = "turbodl.language";
    var current = document.documentElement.lang.split("-")[0];
    function remember(value) { try { localStorage.setItem(key, value); } catch (_) {} }
    all(document, "[data-site-language]").forEach(function (link) {
      link.addEventListener("click", function () { remember(link.dataset.siteLanguage); });
    });
    try { if (localStorage.getItem(key)) return; } catch (_) {}
    var languages = navigator.languages || [navigator.language || ""];
    var preferred = Array.prototype.map.call(languages, function (v) {
      return v.toLowerCase().split("-")[0];
    }).find(function (v) { return v === "en" || v === "zh"; });
    if (!preferred || preferred === current) return;
    var alternate = document.querySelector('link[rel="alternate"][hreflang="' + (preferred === "zh" ? "zh-CN" : "en") + '"]');
    var localLink = document.querySelector('[data-site-language="' + preferred + '"]');
    if (!alternate || !localLink) return;
    var target = new URL(localLink.href);
    if (target.origin !== location.origin) return;
    target.search = location.search;
    target.hash = location.hash;
    var chinese = preferred === "zh";
    var prompt = document.createElement("section");
    prompt.className = "language-prompt";
    prompt.setAttribute("role", "region");
    prompt.setAttribute("aria-labelledby", "language-prompt-title");
    prompt.lang = preferred;
    var title = document.createElement("h2");
    title.id = "language-prompt-title";
    title.textContent = chinese ? "切换到中文？" : "Switch to English?";
    var desc = document.createElement("p");
    desc.textContent = chinese ? "浏览器首选语言为中文，是否切换？" : "Your browser prefers English. Switch language?";
    var actions = document.createElement("div");
    actions.className = "language-prompt-actions";
    var accept = document.createElement("a");
    accept.href = target.href;
    accept.textContent = chinese ? "切换中文" : "Switch to English";
    accept.addEventListener("click", function () { remember(preferred); });
    var decline = document.createElement("button");
    decline.type = "button";
    decline.textContent = chinese ? "保持英文" : "Keep Chinese";
    decline.addEventListener("click", function () { remember(current); prompt.remove(); });
    actions.append(accept, decline);
    prompt.append(title, desc, actions);
    document.body.append(prompt);
  }

  function init() {
    root.classList.add("js");
    initTheme();
    initHeaderScroll();
    initCodeTabs();
    initMenus();
    initLanguageSuggestion();
    initCopyControls();
    initSwitches();
    initDocSpy();
    initManualNav();
    if (reducedMotion.matches) root.classList.add("reduce-motion");
  }

  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init);
  else init();
})();
