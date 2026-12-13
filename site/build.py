#!/usr/bin/env python3
"""Build the documentation site into _site/ from README.md and docs/*.md.

    pip install markdown-it-py mdit-py-plugins
    python3 site/build.py            # writes _site/
    python3 -m http.server -d _site  # preview at http://localhost:8000
"""
import html
import re
import shutil
import sys
from pathlib import Path

from markdown_it import MarkdownIt
from mdit_py_plugins.anchors import anchors_plugin

ROOT = Path(__file__).resolve().parent.parent
SITE = ROOT / "site"
OUT = ROOT / "_site"
REPO = "https://github.com/arkits/rpi-xnu-tvos"

NAV = [
    ("index.html", "Overview"),
    ("getting-started.html", "Get started"),
    ("bring-up.html", "Bring-up notebook"),
    ("plan.html", "Plan"),
]

# Markdown file -> page, for rewriting links between documents.
DOC_PAGES = {
    "docs/TVOS-BRINGUP.md": "bring-up.html",
    "docs/PLAN.md": "plan.html",
    "README.md": "getting-started.html",
}


def slugify(value, separator="-"):
    """GitHub's heading anchors, so links written for GitHub keep working."""
    value = re.sub(r"<[^>]+>", "", value).strip().lower()
    value = re.sub(r"[^\w\- ]", "", value)
    return value.replace(" ", separator)


def rewrite_url(url, src_dir):
    """Map a link found in a Markdown file under src_dir to its place on the site."""
    if re.match(r"^[a-z]+:|^#|^//", url):
        return url
    path, _, frag = url.partition("#")
    full = (src_dir / path).resolve()
    try:
        rel = full.relative_to(ROOT).as_posix()
    except ValueError:
        return url
    if rel in DOC_PAGES:
        return DOC_PAGES[rel] + (f"#{frag}" if frag else "")
    if rel.startswith("docs/") and rel.endswith((".png", ".jpg", ".gif")):
        return "img/" + Path(rel).name
    kind = "tree" if full.is_dir() else "blob"
    return f"{REPO}/{kind}/main/{rel}" + (f"#{frag}" if frag else "")


def render(md_text, src_dir):
    """CommonMark + tables, GitHub-style heading ids. Returns (html, [(level, id, title_html)])."""
    md = (
        MarkdownIt("commonmark", {"html": True})
        .enable(["table", "strikethrough"])
        .use(anchors_plugin, min_level=1, max_level=4, slug_func=slugify)
    )
    tokens = md.parse(md_text)
    toc = []
    for i, t in enumerate(tokens):
        if t.type == "heading_open" and t.tag in ("h2", "h3"):
            toc.append((int(t.tag[1]), t.attrs["id"], md.renderer.render(tokens[i + 1].children, md.options, {})))
    body = md.renderer.render(tokens, md.options, {})
    body = re.sub(
        r'(href|src)="([^"]+)"',
        lambda m: f'{m.group(1)}="{html.escape(rewrite_url(html.unescape(m.group(2)), src_dir))}"',
        body,
    )
    # External links open in a new tab.
    body = re.sub(r'<a href="(https?://[^"]+)"', r'<a href="\1" target="_blank" rel="noopener"', body)
    # A screenshot on its own line becomes a figure, captioned with its alt text.
    body = re.sub(
        r'<p><img src="([^"]+)" alt="([^"]*)" ?/?></p>',
        r'<figure class="shot"><img src="\1" alt="\2" loading="lazy"><figcaption>\2</figcaption></figure>',
        body,
    )
    body = re.sub(r'<img src="([^"]+)" alt="([^"]*)" ?/?>', r'<img src="\1" alt="\2" loading="lazy">', body)
    body = body.replace("<table>", '<div class="table-wrap"><table>').replace("</table>", "</table></div>")
    return body, toc


def split_title(md_text):
    """Pull the H1 and the paragraph(s) before the first H2 off a document."""
    m = re.match(r"\s*# (.+?)\n(.*?)(?=^## )", md_text, re.S | re.M)
    if not m:
        return None, "", md_text
    return m.group(1).strip(), m.group(2).strip(), md_text[m.end():]


def toc_html(toc):
    return "".join(f'<li class="toc-h{level}"><a href="#{hid}">{title}</a></li>' for level, hid, title in toc)


def page(name, title, description, content, body_class=""):
    nav = "".join(
        f'<a href="{href}"{" aria-current=page" if href == name else ""}>{label}</a>' for href, label in NAV
    )
    return f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(title)}</title>
<meta name="description" content="{html.escape(description)}">
<meta property="og:title" content="{html.escape(title)}">
<meta property="og:description" content="{html.escape(description)}">
<meta property="og:image" content="img/tvos-home-apps.png">
<meta name="theme-color" content="#000000">
<link rel="icon" href="assets/icon.svg" type="image/svg+xml">
<link rel="stylesheet" href="assets/style.css">
<script>document.documentElement.classList.add("js")</script>
<script src="assets/site.js" defer></script>
</head>
<body class="{body_class}">
<header class="globalnav">
  <nav class="globalnav-inner" aria-label="Site">
    <a class="wordmark" href="index.html"><span class="wordmark-mark" aria-hidden="true"></span>rpi-xnu</a>
    <input type="checkbox" id="nav-toggle" class="nav-toggle" aria-label="Menu">
    <label for="nav-toggle" class="nav-burger" aria-hidden="true"><span></span><span></span></label>
    <div class="globalnav-links">{nav}<a class="nav-gh" href="{REPO}" target="_blank" rel="noopener">GitHub&nbsp;↗</a></div>
  </nav>
</header>
{content}
<footer class="footer">
  <div class="footer-inner">
    <p>rpi-xnu is an independent research project. It is not affiliated with, endorsed by, or sponsored by Apple Inc.
    Apple, tvOS, Apple TV and XNU are trademarks of Apple Inc. Apple's binaries (IPSW, KDK, shared cache) are not
    redistributed: you supply your own.</p>
    <p class="footer-links"><a href="{REPO}" target="_blank" rel="noopener">Source on GitHub</a>
    <a href="https://github.com/tansanrao/xnu-on-pi" target="_blank" rel="noopener">Built on tansanrao/xnu-on-pi</a>
    <a href="https://github.com/oosexgang/hakios-xnu-kernel" target="_blank" rel="noopener">Kernel stand-ins from HakiOS</a></p>
  </div>
</footer>
</body>
</html>
"""


def doc_page(name, eyebrow, md_text, src_dir, title=None, lede=None, description=""):
    h1, intro, rest = split_title(md_text)
    title = title or h1
    if lede is None:
        lede = intro
    lede_html = render(lede, src_dir)[0] if lede else ""
    body, toc = render(rest, src_dir)
    toc_items = toc_html(toc)
    content = f"""
<section class="doc-hero">
  <div class="doc-hero-inner reveal">
    <p class="eyebrow">{eyebrow}</p>
    <h1>{html.escape(title)}</h1>
    <div class="doc-lede">{lede_html}</div>
  </div>
</section>
<div class="doc-layout">
  <aside class="doc-toc" aria-label="On this page">
    <details open>
      <summary>On this page</summary>
      <ol>{toc_items}</ol>
    </details>
  </aside>
  <article class="doc-body">
{body}
    <p class="doc-source"><a href="{REPO}/blob/main/{src_name(name)}" target="_blank" rel="noopener">View this page's source on GitHub ↗</a></p>
  </article>
</div>
"""
    return page(name, f"{title} · rpi-xnu", description or re.sub(r"<[^>]+>", "", lede_html)[:200], content, "doc")


def src_name(page_name):
    for src, p in DOC_PAGES.items():
        if p == page_name:
            return src
    return "README.md"


def readme_sections():
    text = (ROOT / "README.md").read_text()
    parts = re.split(r"^## ", text, flags=re.M)
    return {p.split("\n", 1)[0].strip(): "## " + p for p in parts[1:]}


def main():
    if OUT.exists():
        shutil.rmtree(OUT)
    (OUT / "img").mkdir(parents=True)
    shutil.copytree(SITE / "assets", OUT / "assets")
    for img in (ROOT / "docs").glob("*.png"):
        shutil.copy2(img, OUT / "img" / img.name)
    (OUT / ".nojekyll").write_text("")

    index = (SITE / "index.html").read_text()
    (OUT / "index.html").write_text(
        page(
            "index.html",
            "rpi-xnu · tvOS on a Raspberry Pi 4",
            "A research port of Apple's XNU kernel and the tvOS 26.4 user space to the Raspberry Pi 4 and QEMU.",
            index,
            "home",
        )
    )

    sec = readme_sections()
    getting = "\n\n".join(sec[k] for k in ("Prerequisites", "Build and run", "Repositories", "Layout") if k in sec)
    (OUT / "getting-started.html").write_text(
        doc_page(
            "getting-started.html",
            "Get started",
            "# Get started\n\n" + getting,
            ROOT,
            title="Build it. Boot it.",
            lede="Everything you need to build the kernel, the loader and a tvOS SD image on a Mac, then boot it "
            "in QEMU or on a real Raspberry Pi 4.",
        )
    )
    (OUT / "bring-up.html").write_text(
        doc_page("bring-up.html", "Bring-up notebook", (ROOT / "docs/TVOS-BRINGUP.md").read_text(), ROOT / "docs")
    )
    (OUT / "plan.html").write_text(
        doc_page("plan.html", "Research &amp; plan", (ROOT / "docs/PLAN.md").read_text(), ROOT / "docs")
    )
    print(f"built {OUT.relative_to(ROOT)}/: " + ", ".join(sorted(p.name for p in OUT.glob("*.html"))))


if __name__ == "__main__":
    sys.exit(main())
