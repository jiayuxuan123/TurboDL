#!/usr/bin/env python3
"""Static site generator for TurboDL."""

from __future__ import annotations

import json
import hashlib
import re
import shutil
import sys
from datetime import datetime, timezone
from pathlib import Path
from html.parser import HTMLParser

from sitekit import (
    asset,
    asset_fingerprint,
    breadcrumb,
    buttons,
    esc,
    icon,
    rel,
    set_asset_fingerprints,
    write,
)

MANIFEST = ".site-manifest.json"


def load_content(repo_root: Path) -> dict:
    web = str(repo_root / "website")
    if web not in sys.path:
        sys.path.insert(0, web)
    import content  # type: ignore

    return content.SITE


class SearchHeadings(HTMLParser):
    def __init__(self):
        super().__init__();self.items=[];self.current=None;self.scope=[];self.seen=set()
    def handle_starttag(self,tag,attrs):
        a=dict(attrs);ident=a.get('id')
        if tag in ('section','article'):self.scope.append((tag,ident))
        if self.current is None and tag in ('h2','h3','h4'):
            anchor=ident or next((i for _,i in reversed(self.scope) if i),None)
            if anchor and anchor not in self.seen:self.current=[tag,anchor,[]]
    def handle_data(self,data):
        if self.current:self.current[2].append(data)
    def handle_endtag(self,tag):
        if self.current and tag==self.current[0]:
            _,anchor,parts=self.current;title=''.join(parts).strip().strip('#¶').strip()
            if title and anchor not in self.seen:self.items.append((anchor,title));self.seen.add(anchor)
            self.current=None
        if tag in ('section','article') and self.scope:
            for i in range(len(self.scope)-1,-1,-1):
                if self.scope[i][0]==tag:self.scope=self.scope[:i];break


class Site:
    """Render one complete site build."""

    def __init__(self, cfg: dict, repo_root: Path):
        self.cfg = cfg
        self.root = repo_root
        self.out = repo_root / cfg.get("out_dir", "docs")
        self.pages: list[dict] = cfg["pages"]
        self.assets_dir: Path = repo_root / cfg["assets_dir"]
        for page in self.pages:
            page.setdefault("lang", cfg["default_lang"])
            page["dir"] = str(Path(page["path"]).parent).replace("\\", "/")
            if page["dir"] == ".":
                page["dir"] = ""
        self.index: dict[str, dict[str, str]] = {}
        for page in self.pages:
            self.index.setdefault(page["key"], {})[page["lang"]] = page["path"]

    def ui(self, lang: str, key: str) -> str:
        table = self.cfg.get("ui", {})
        return (
            table.get(lang, {}).get(key)
            or table.get(self.cfg["default_lang"], {}).get(key, key)
        )

    def label(self, entry: tuple, lang: str) -> str:
        key, labels = entry
        return labels.get(lang) or labels.get(self.cfg["default_lang"], key)

    def href(self, from_page: dict, key: str, target_lang: str | None = None) -> str:
        lang = target_lang or from_page.get("lang", self.cfg["default_lang"])
        targets = self.index.get(key)
        if not targets:
            raise KeyError(f"Unknown page key={key!r}")
        target = targets.get(lang) or next(iter(targets.values()))
        return rel(from_page["dir"], target)

    def _absolute(self, path: str) -> str:
        return f"{self.cfg['base_url'].rstrip('/')}/{path.lstrip('/')}"

    def _page_url(self, path: str) -> str:
        clean = path.replace("\\", "/").lstrip("/")
        if clean == "index.html":
            clean = ""
        elif clean.endswith("/index.html"):
            clean = clean[: -len("index.html")]
        return f"{self.cfg['base_url'].rstrip('/')}/{clean}"

    def head(self, page: dict) -> str:
        cfg = self.cfg
        lang = page["lang"]
        title = page["title"]
        full_title = title if page.get("title_is_full") else f"{title} · {cfg['name']}"
        desc = page.get("desc", cfg["tagline"])
        canonical = self._page_url(page["path"])
        og_image = self._absolute(cfg.get("og_image", "assets/og.png"))

        alternate_rows: list[str] = []
        locale_name = {"en": "en_US", "zh": "zh_CN"}
        hreflang_name = {"en": "en", "zh": "zh-CN"}
        for code, _labels in cfg.get("langs", []):
            target = self.index.get(page["key"], {}).get(code)
            if target:
                alternate_rows.append(
                    f'<link rel="alternate" hreflang="{hreflang_name.get(code, code)}" '
                    f'href="{esc(self._page_url(target))}">'
                )
        en_target = self.index.get(page["key"], {}).get("en")
        if en_target:
            alternate_rows.append(
                f'<link rel="alternate" hreflang="x-default" '
                f'href="{esc(self._page_url(en_target))}">'
            )
        other_locales = "".join(
            f'<meta property="og:locale:alternate" content="{locale_name[code]}">'
            for code, _labels in cfg.get("langs", [])
            if code != lang and code in locale_name
        )
        return f"""<!DOCTYPE html>
<html lang="{'zh-CN' if lang=='zh' else esc(lang)}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{esc(full_title)}</title>
<meta name="description" content="{esc(desc)}">
{'<meta name="robots" content="noindex">' if page.get("noindex") else ""}
<meta name="color-scheme" content="light dark">
<meta name="theme-color" content="#FFFFFF" media="(prefers-color-scheme: light)">
<meta name="theme-color" content="#121212" media="(prefers-color-scheme: dark)">
<link rel="canonical" href="{esc(canonical)}">
{''.join(alternate_rows)}
<meta property="og:type" content="website">
<meta property="og:site_name" content="{esc(cfg['name'])}">
<meta property="og:title" content="{esc(full_title)}">
<meta property="og:description" content="{esc(desc)}">
<meta property="og:url" content="{esc(canonical)}">
<meta property="og:image" content="{esc(og_image)}">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta property="og:image:alt" content="{esc(cfg['tagline'])}">
<meta property="og:locale" content="{locale_name.get(lang, 'en_US')}">
{other_locales}
<meta name="twitter:card" content="summary_large_image">
<meta name="twitter:title" content="{esc(full_title)}">
<meta name="twitter:description" content="{esc(desc)}">
<meta name="twitter:image" content="{esc(og_image)}">
<link rel="icon" href="{rel(page["dir"], "assets/favicon.svg")}" type="image/svg+xml">
<link rel="icon" href="{rel(page["dir"], "assets/favicon-32.png")}" sizes="32x32">
<link rel="apple-touch-icon" href="{rel(page["dir"], "assets/apple-touch-icon.png")}">
<script>document.documentElement.classList.add("js");try{{var t=localStorage.getItem("theme");if(t==="light"||t==="dark")document.documentElement.setAttribute("data-theme",t)}}catch(e){{}}</script>
<link rel="stylesheet" href="{asset(page["dir"], "site.css")}">
{f'<link rel="stylesheet" href="{asset(page["dir"], "engine-lab.css")}">' if page["key"]=="home" else ""}
</head>
<body class="{esc(cfg.get('body_class', ''))} page-{esc(page['key'])}" data-page="{esc(page['key'])}">
<a class="skip" href="#main">{esc(self.ui(lang, "skip"))}</a>
"""

    def _nav_items(self, page: dict) -> str:
        items = []
        for key, labels in self.cfg["nav"]:
            active = (
                page["key"] == key
                or (key == "docs" and page["key"].startswith("doc-"))
                or (key == "plugins" and page["key"].startswith("plugin-"))
            )
            current = ' aria-current="page"' if active else ""
            label = esc(self.label((key, labels), page["lang"]))
            items.append(
                f'<a class="nav-link{" is-current" if active else ""}" '
                f'href="{self.href(page, key)}"{current}>{label}</a>'
            )
        return "".join(items)

    def search_dialog(self,page):
        lang=page['lang'];en=lang=='en';rows=[]
        for p in self.pages:
            if p['lang']!=lang:continue
            target=rel(page['dir'],p['path'])
            featured='yes' if p['key'] in ('download','docs','plugins','home') else 'no'
            rows.append(f'<li data-search-entry data-featured="{featured}"><a href="{esc(target)}"><strong>{esc(p["title"])}</strong><span>{esc(p.get("desc",""))}</span></a></li>')
        source=rel(page['dir'],f'assets/site-topics-{lang}.json');base=rel(page['dir'],'index.html')
        return (f'<dialog id="site-quick-find" class="site-finder sheet-dialog" data-site-finder data-source="{esc(source)}" data-base="{esc(base)}" aria-labelledby="site-finder-title">'
          f'<div class="sheet-head"><h2 id="site-finder-title">{"Search TurboDL" if en else "查找 TurboDL"}</h2><button class="icon-button" type="button" data-site-find-close aria-label="{"Close search" if en else "关闭搜索"}">{icon("close")}</button></div>'
          f'<label for="site-finder-input">{"Search pages and sections" if en else "搜索页面与章节"}</label><input id="site-finder-input" data-site-find-input type="search" autocomplete="off" spellcheck="false" placeholder="{"e.g. CLI, manifest, plugins" if en else "例如：清单、CLI、插件"}">'
          '<p data-site-find-status role="status" aria-live="polite"></p><ul data-site-find-list>'+''.join(rows)+'</ul></dialog>')

    def header(self, page: dict) -> str:
        cfg = self.cfg
        lang = page["lang"]
        en = lang == "en"
        home = rel(page["dir"], self.index["home"].get(lang) or self.index["home"][cfg["default_lang"]])
        logo_src = rel(page["dir"], "assets/logo-mark.svg")
        menu_label = "Open menu" if en else "打开菜单"
        close_label = "Close menu" if en else "关闭菜单"
        nav_label = "Primary" if en else "主导航"
        language_label = "Language" if en else "语言"
        theme_label = "Toggle dark or light theme" if en else "切换深色 / 浅色主题"

        language_links = []
        for code, labels in cfg.get("langs", []):
            target = self.index.get(page["key"], {}).get(code) or self.index["home"].get(code)
            if not target:
                continue
            name = "EN" if code == "en" else "中文"
            if code == lang:
                language_links.append(
                    f'<span class="lang-option is-current" aria-current="true">{esc(name)}</span>'
                )
            else:
                language_links.append(
                    f'<a class="lang-option" data-site-language="{code}" href="{rel(page["dir"], target)}">{esc(name)}</a>'
                )

        nav_html = self._nav_items(page)
        langs_html = "".join(language_links)
        other_lang = "zh" if en else "en"
        other_target = self.index.get(page["key"], {}).get(other_lang) or self.index["home"][other_lang]
        mobile_language = (
            f'<a class="mobile-language" data-site-language="{other_lang}" '
            f'href="{rel(page["dir"], other_target)}" lang="{other_lang}" '
            f'aria-label="{"Switch to Chinese" if en else "Switch to English"}">'
            f'{"中文" if en else "EN"}</a>'
        )

        return f"""<header class="site-header" data-site-header>
  <div class="header-main wrap">
    <a class="brand" href="{home}" aria-label="{esc(cfg['name'])}">
      <img class="brand-logo" src="{logo_src}" width="28" height="28" loading="eager" alt="">
      <span class="brand-name">{esc(cfg['name'])}</span>
      <span class="brand-ver mono">{esc(cfg.get("release_tag", ""))}</span>
    </a>
    <nav class="primary-nav" id="site-nav" aria-label="{nav_label}">
      {nav_html}
    </nav>
    <div class="header-tools">
      {mobile_language}
      <div class="langs" aria-label="{language_label}">{langs_html}</div>
      <a class="icon-link" href="{esc(cfg.get('repo', ''))}" rel="noopener" aria-label="GitHub">
        <svg viewBox="0 0 24 24" width="18" height="18" fill="currentColor" aria-hidden="true"><path d="M12 2C6.48 2 2 6.58 2 12.26c0 4.53 2.87 8.37 6.84 9.73.5.1.68-.22.68-.49 0-.24-.01-.88-.01-1.73-2.78.62-3.37-1.37-3.37-1.37-.45-1.18-1.11-1.49-1.11-1.49-.91-.64.07-.63.07-.63 1 .07 1.53 1.06 1.53 1.06.89 1.56 2.34 1.11 2.91.85.09-.66.35-1.11.63-1.37-2.22-.26-4.55-1.14-4.55-5.08 0-1.12.39-2.04 1.03-2.76-.1-.26-.45-1.3.1-2.71 0 0 .84-.28 2.75 1.05a9.3 9.3 0 0 1 5 0c1.91-1.33 2.75-1.05 2.75-1.05.55 1.41.2 2.45.1 2.71.64.72 1.03 1.64 1.03 2.76 0 3.95-2.34 4.82-4.57 5.07.36.32.68.94.68 1.9 0 1.37-.01 2.48-.01 2.82 0 .27.18.6.69.49A10.27 10.27 0 0 0 22 12.26C22 6.58 17.52 2 12 2Z"/></svg>
      </a>
      <button class="site-find-open" type="button" data-site-find-open aria-controls="site-quick-find" aria-label="{'Search site' if en else '站内查找'}" hidden><svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="1.8" aria-hidden="true"><circle cx="10.5" cy="10.5" r="6.5"/><path d="M16 16l5 5"/></svg><span>{'Search' if en else '查找'}</span><kbd aria-hidden="true">Ctrl K</kbd></button>
      <button class="theme-toggle" type="button" data-theme-toggle aria-label="{theme_label}" aria-pressed="false">
        {icon("sun", "theme-sun")}{icon("moon", "theme-moon")}
      </button>
      <button class="menu-toggle" type="button" aria-label="{menu_label}"
        aria-expanded="false" aria-controls="mobile-menu" data-menu-open>
        {icon("menu")}<span>{"Menu" if en else "菜单"}</span>
      </button>
    </div>
  </div>
</header>
<dialog class="sheet-dialog mobile-menu" id="mobile-menu" aria-labelledby="mobile-menu-title" closedby="any">
  <div class="sheet-head">
    <p class="sheet-title" id="mobile-menu-title">{"Navigation" if en else "站点导航"}</p>
    <button class="icon-button" type="button" aria-label="{close_label}" data-menu-close>
      {icon("close")}
    </button>
  </div>
  <nav class="mobile-nav" aria-label="{nav_label}">{nav_html}</nav>
  <div class="sheet-section">
    <p class="sheet-label">{"Language" if en else "语言"}</p>
    <div class="langs sheet-langs">{langs_html}</div>
  </div>
  <a class="sheet-repo" href="{esc(cfg.get("repo", ""))}" rel="noopener">
    <span>{esc(cfg.get("repo", "").split("//")[-1])}</span>{icon("external")}
  </a>
</dialog>
"""

    def footer(self, page: dict) -> str:
        cfg = self.cfg
        lang = page["lang"]
        en = lang == "en"
        home = rel(page["dir"], self.index["home"].get(lang) or self.index["home"][cfg["default_lang"]])
        logo_src = rel(page["dir"], "assets/logo-mark.svg")
        cols_cfg = cfg["footer"][lang] if lang in cfg["footer"] else cfg["footer"][cfg["default_lang"]]
        columns = []
        for title, links in cols_cfg["columns"]:
            items = "".join(
                f'<li><a href="{self.href(page, h[1:]) if h.startswith("@") else h}">{esc(t)}</a></li>'
                for t, h in links
            )
            columns.append(f'<details class="footer-column"><summary><h2>{esc(title)}</h2></summary><ul>{items}</ul></details>')
        paras = "".join(f"<p>{p}</p>" for p in cols_cfg["paragraphs"])
        repo_url = cfg.get("repo", "")
        tagline = cfg["tagline"] if en else "面向 JVM 的高性能多线程下载引擎"
        return f"""</div>
</main>
{self.search_dialog(page) if page["key"]!="404" else ""}
<footer class="site-footer">
  <div class="wrap footer-main">
    <div class="footer-brand">
      <a class="brand" href="{home}">
        <img class="brand-logo" src="{logo_src}" width="26" height="26" loading="lazy" alt="">
        <span class="brand-name">{esc(cfg['name'])}</span>
      </a>
      <p>{esc(tagline)}</p>
      <a class="footer-repo" href="{esc(repo_url)}" rel="noopener">{esc(repo_url.split("//")[-1])}</a>
    </div>
    <div class="footer-columns">{''.join(columns)}</div>
  </div>
  <div class="wrap footer-base">
    <div class="footer-notes">{paras}</div>
    <p class="footer-stamp mono">TurboDL {esc(cfg.get("release_tag", ""))} · JVM 17+ · MIT</p>
  </div>
</footer>
<script src="{asset(page["dir"], "site.js")}" defer></script>
{f'<script src="{asset(page["dir"], "engine-lab.js")}" defer></script>' if page["key"]=="home" else ""}
</body>
</html>
"""

    def asset_file(self, page: dict, relative_path: str) -> str:
        candidate = (self.assets_dir / relative_path).resolve()
        root = self.assets_dir.resolve()
        if root not in candidate.parents or not candidate.is_file():
            raise FileNotFoundError(
                f"assets/ 里没有 {relative_path}，但内容里引用了 {{ASSET:{relative_path}}}"
            )
        return rel(page["dir"], "assets/" + relative_path.replace("\\", "/"))

    def render(self, page: dict) -> str:
        body = page["body"]
        if callable(body):
            body = body(page["lang"], lambda key, target_lang=None: self.href(page, key, target_lang))
        body = re.sub(
            r"\{LINK:([a-zA-Z0-9_-]+)\}",
            lambda m: self.href(page, m.group(1)),
            body,
        )
        body = re.sub(
            r"\{ASSET:([a-zA-Z0-9_./-]+)\}",
            lambda m: self.asset_file(page, m.group(1)),
            body,
        )
        crumbs = page.get("breadcrumb")
        crumb_html = (
            breadcrumb([(t, self.href(page, k) if k else "") for t, k in crumbs])
            if crumbs
            else ""
        )
        return (
            self.head(page)
            + self.header(page)
            + '<main id="main" class="page">'
            + '<div class="page-content wrap">'
            + crumb_html
            + body
            + self.footer(page)
        )

    def sitemap(self) -> str:
        urls = []
        for page in self.pages:
            if page.get("noindex"):
                continue
            urls.append(
                f"  <url><loc>{esc(self._page_url(page['path']))}</loc>"
                f"<priority>{page.get('priority', '0.6')}</priority></url>"
            )
        return (
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
            + "\n".join(urls)
            + "\n</urlset>\n"
        )

    def robots(self) -> str:
        return (
            "User-agent: *\nAllow: /\n\n"
            f"Sitemap: {self._absolute('sitemap.xml')}\n"
        )

    def not_found(self) -> str:
        return """<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><meta name="robots" content="noindex"><title>Page not found · TurboDL</title><style>:root{color-scheme:light dark}body{background:Canvas;color:CanvasText;font:16px/1.6 system-ui;margin:0;padding:clamp(1.5rem,7vw,6rem)}main{max-width:640px;margin:auto}h1{font-size:clamp(2rem,7vw,3.5rem);letter-spacing:-.04em;line-height:1.1}a{display:inline-flex;min-height:44px;align-items:center;color:LinkText;margin-right:1rem}a:focus-visible{outline:2px solid Highlight;outline-offset:3px}</style></head><body><main id="main"><small>TurboDL · 404</small><h1>Page not found.<br>未找到页面。</h1><p>The requested page may have moved. Use the official site below.<br>页面可能已移动，请返回官网。</p><nav id="mobile-menu" aria-labelledby="mobile-menu-title"><h2 id="mobile-menu-title">Official entrances / 官方入口</h2><a href="https://jiayuxuan123.github.io/TurboDL/">Home / English</a><a href="https://jiayuxuan123.github.io/TurboDL/zh/">中文首页</a><a href="https://github.com/jiayuxuan123/TurboDL">GitHub</a></nav></main></body></html>"""

    def build(self) -> int:
        manifest_path = self.out / MANIFEST
        previous: set[str] = set()
        if manifest_path.exists():
            try:
                previous = set(json.loads(manifest_path.read_text(encoding="utf-8")))
            except (ValueError, OSError):
                previous = set()
        written: set[str] = set()

        def emit(path: str, text: str) -> None:
            write(self.out / path, text)
            written.add(path)

        set_asset_fingerprints(self.assets_dir)
        self.out.mkdir(parents=True, exist_ok=True)
        emit(".nojekyll", "")
        topics={lang:[] for lang,_ in self.cfg['langs']}
        rendered_pages=[]
        for page in self.pages:
            rendered=self.render(page);rendered_pages.append((page,rendered))
            if page["key"]!="404":
                parser=SearchHeadings();parser.feed(rendered)
                topics[page['lang']].extend({'title':title,'desc':page['title'],'path':page['path']+'#'+anchor} for anchor,title in parser.items if anchor not in ('doc-toc-title','site-finder-title'))
        topic_paths={}
        for lang,rows in topics.items():
            data=json.dumps(rows,ensure_ascii=False,separators=(',',':'))
            digest=hashlib.sha256(data.encode('utf-8')).hexdigest()[:8]
            topic_paths[lang]=f'assets/site-topics-{lang}.{digest}.json'
            emit(topic_paths[lang],data)
            emit(f'assets/site-topics-{lang}.json',data)
        for page,rendered in rendered_pages:
            lang=page['lang']
            original=rel(page['dir'],f'assets/site-topics-{lang}.json')
            hashed=rel(page['dir'],topic_paths[lang])
            rendered=rendered.replace(f'data-source="{esc(original)}"',f'data-source="{esc(hashed)}"')
            emit(page['path'],rendered)

        emit("sitemap.xml", self.sitemap())
        emit("robots.txt", self.robots())
        emit("404.html", self.not_found())

        if self.assets_dir.exists():
            for src in sorted(self.assets_dir.rglob("*")):
                parts=src.relative_to(self.assets_dir).parts
                if not src.is_file() or src.is_symlink() or any(x.startswith(".") for x in parts) or any(p.is_symlink() for p in src.parents if self.assets_dir in p.parents):continue
                rel_path="assets/"+"/".join(parts);dst=self.out/rel_path
                dst.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(src,dst);written.add(rel_path)
                fingerprinted=asset_fingerprint(src.name)
                if len(parts)==1 and fingerprinted and fingerprinted!=src.name:
                    fingerprint_path="assets/"+fingerprinted
                    shutil.copy2(src,self.out/fingerprint_path);written.add(fingerprint_path)
        pattern=re.compile(r"assets/[A-Za-z0-9_.-]+\.([0-9a-f]{8})\.(?:css|js|json)")
        history_path=self.out/".site-asset-history.json"
        current=sorted(name for name in written if pattern.fullmatch(name))
        try:
            history=json.loads(history_path.read_text(encoding="utf-8"))
            if not isinstance(history,list) or any(not isinstance(group,list) for group in history): history=[]
        except (OSError,ValueError): history=[]
        if not history: history=[sorted(name for name in previous if isinstance(name,str) and pattern.fullmatch(name))]
        generations=[current]+[g for g in history if g!=current][:2]
        for group in generations[1:]:
            for name in group:
                if not isinstance(name,str):continue
                match=pattern.fullmatch(name);target=self.out/name
                if match and target.is_file() and not target.is_symlink() and not target.parent.is_symlink() and hashlib.sha256(target.read_bytes()).hexdigest()[:8]==match.group(1):written.add(name)
        emit(".site-asset-history.json",json.dumps(generations,indent=1)+"\n")
        root=self.out.resolve();emptied=set()
        for stale in sorted(previous-written):
            if not isinstance(stale,str):continue
            parts=stale.split("/")
            if any(x in ("",".","..") for x in parts) or any(x in stale for x in ("\\",":","\x00")):continue
            if not(parts[0]=="assets" or stale in (".nojekyll","robots.txt","sitemap.xml","404.html") or (stale.endswith(".html") and parts[-1]=="index.html")):continue
            target=self.out.joinpath(*parts)
            if any(p.is_symlink() for p in target.parents if self.out in p.parents) or not target.parent.resolve().is_relative_to(root):continue
            if target.is_file() or target.is_symlink():
                target.unlink();emptied.update(p for p in target.parents if self.out in p.parents)
        for d in sorted(emptied,key=lambda p:len(p.parts),reverse=True):
            if d.is_dir() and not d.is_symlink() and not any(d.iterdir()):d.rmdir()
        write(
            manifest_path,
            json.dumps(sorted(written), ensure_ascii=False, indent=1) + "\n",
        )
        return len(self.pages)


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    cfg = load_content(repo_root)
    site = Site(cfg, repo_root)
    count = site.build()
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M:%SZ")
    print(f"[build] {cfg['name']}: {count} pages -> {site.out} ({stamp})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
