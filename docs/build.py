#!/usr/bin/env python3
"""The manual as a PDF: pandoc makes HTML from en/*.md, Chrome prints it without a window. Two turns: page numbers are known after the first."""
import datetime, glob, html, os, re, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
months = "January February March April May June July August September October November December".split()
d = datetime.date.today()
body = subprocess.run(["pandoc", *sorted(glob.glob(here + "/en/*.md")), "-f", "markdown-implicit_figures-implicit_header_references", "-t", "html5", "--section-divs", "--number-sections",
                       "--columns=30", "--wrap=none", "--syntax-highlighting=none"], check=True, capture_output=True, text=True).stdout.replace("\\|", "|")
heads = re.findall(r'<section id="([^"]+)"[^>]*>\s*<h[12][^>]*>\s*<span\s+class="header-section-number">([\d.]+)</span>\s*(.*?)</h[12]>', body, re.S)
heads = [(2 if "." in n else 1, i, n, re.sub(r"\s+", " ", t)) for i, n, t in heads]
plain = lambda t: html.unescape(re.sub("<[^>]+>", "", t))
css = open(here + "/style.css").read()
for k, i, n, t in heads:  # the title of the chapter at the top of the page
    if k == 1:
        css += f'\n@page r{n} {{ @top-left {{ content: "{plain(t)}"; font: 8.5pt "IBM Plex Sans"; color: #6b6660; }} }}'
        body = body.replace(f'<section id="{i}" class="level1"', f'<section id="{i}" style="page: r{n}" class="level1"', 1)
cover = f'''<div id="cover"><div class="t">ALEMBIQUE<br>and Aludel</div><div class="p">User manual</div>
<div class="o">A package manager, and a system described by one file</div><img src="file://{here}/woodcut.png"><div class="w">Edition of {d.day} {months[d.month - 1]} {d.year}, for alembique 0.3</div></div>'''
with tempfile.TemporaryDirectory() as t:
    pages = {}
    for turn in range(3):
        toc = '<div id="contents"><h1>Contents</h1>' + "".join(
            f'<a class="a {"r" if k == 1 else "s"}" href="#{i}"><span>{n}&ensp;{x}</span><span class="k"></span><span>{pages.get(n, 0)}</span></a>' for k, i, n, x in heads) + "</div>"
        open(t + "/p.html", "w").write(f'<!DOCTYPE html><html lang="en-GB"><head><meta charset="utf-8"><title>ALEMBIQUE and Aludel. User manual</title><style>{css}</style></head><body>{cover}{toc}{body}</body></html>')
        subprocess.run(["google-chrome-stable", "--headless", "--disable-gpu", "--no-first-run", "--disable-background-networking", "--allow-file-access-from-files", f"--user-data-dir={t}/profile", "--generate-pdf-document-outline",
                        "--no-pdf-header-footer", f"--print-to-pdf={t}/p.pdf", f"file://{t}/p.html"], check=True, capture_output=True, timeout=100)
        texts = subprocess.run(["pdftotext", "-layout", t + "/p.pdf", "-"], check=True, capture_output=True, text=True).stdout.split("\f")
        flat, new, at = [re.sub(r"\s+", "", x) for x in texts], {}, 0
        start = re.sub(r"\s+", "", plain(re.search(r"<p>(.*?)</p>", body, re.S)[1]))[:30]  # the first paragraph: here the contents end
        at = next((p for p, x in enumerate(flat) if start in x), 0)
        for k, i, n, x in heads:
            want = re.sub(r"\s+", "", n + plain(x))
            p = next((p for p in range(at, len(flat)) if want in flat[p]), None)
            if p is None: sys.exit(f"on no page: {n} {plain(x)}")
            new[n] = p + 1; at = p
        if new == pages: break
        pages = new
    os.replace(t + "/p.pdf", here + "/manual.pdf") if os.stat(t).st_dev == os.stat(here).st_dev else open(here + "/manual.pdf", "wb").write(open(t + "/p.pdf", "rb").read())
print(len(flat) - 1, "pages,", len(heads), "titles, turns:", turn + 1)
