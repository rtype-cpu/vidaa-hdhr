"""Turns README.md (or another page) into a web page that looks roughly as GitHub shows it, for reading
before publishing. Needs nothing but Python: it understands the Markdown these pages use (headings,
paragraphs, lists, tables, quotes, code, links, pictures, bold, italics, <sub>).

    python tools/readme_preview.py [page.md] [out.html]      (default README.md -> build/readme-preview.html)

Links and pictures keep working because the page is given the Markdown file's folder as its base.
Not for a release: a checking tool.
"""
import html
import os
import re
import sys

src = sys.argv[1] if len(sys.argv) > 1 else "README.md"
out = sys.argv[2] if len(sys.argv) > 2 else os.path.join("build", "readme-preview.html")
text = open(src, encoding="utf-8").read().replace("\r\n", "\n")


def inline(s):
    keep = []

    def hold(x):
        keep.append(x)
        return "\x00%d\x00" % (len(keep) - 1)

    s = re.sub(r"`([^`]+)`", lambda m: hold("<code>%s</code>" % html.escape(m.group(1))), s)
    s = re.sub(r"</?(sub|br|b|i|em|strong)\s*/?>", lambda m: hold(m.group(0)), s)
    s = html.escape(s, quote=False)
    s = re.sub(r"!\[([^\]]*)\]\(([^)\s]+)\)", lambda m: '<img alt="%s" src="%s">' % (m.group(1), m.group(2)), s)
    s = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", lambda m: '<a href="%s">%s</a>' % (m.group(2), m.group(1)), s)
    s = re.sub(r"(?<![\w*])\*\*(.+?)\*\*(?![\w*])", r"<strong>\1</strong>", s)
    s = re.sub(r"(?<![\w*])\*(.+?)\*(?![\w*])", r"<em>\1</em>", s)
    s = re.sub(r"(?<!\w)_(.+?)_(?!\w)", r"<em>\1</em>", s)
    return re.sub(r"\x00(\d+)\x00", lambda m: keep[int(m.group(1))], s)


def cells(line):
    return [c.strip() for c in re.sub(r"\\\|", "\x01", line.strip().strip("|")).split("|")]


lines = text.split("\n")
body = []
i = 0
while i < len(lines):
    l = lines[i]
    if l.startswith("```"):
        j = i + 1
        while j < len(lines) and not lines[j].startswith("```"):
            j += 1
        body.append("<pre><code>%s</code></pre>" % html.escape("\n".join(lines[i + 1:j])))
        i = j + 1
        continue
    m = re.match(r"(#{1,6})\s+(.*)", l)
    if m:
        n = len(m.group(1))
        anchor = re.sub(r"[^\w\- ]", "", m.group(2).lower()).replace(" ", "-")
        body.append('<h%d id="%s">%s</h%d>' % (n, anchor, inline(m.group(2)), n))
        i += 1
        continue
    if l.startswith("|") and i + 1 < len(lines) and re.match(r"^\|?[\s:|-]+\|?$", lines[i + 1]):
        head = cells(l)
        rows = []
        j = i + 2
        while j < len(lines) and lines[j].startswith("|"):
            rows.append(cells(lines[j]))
            j += 1
        t = "<table><thead><tr>%s</tr></thead><tbody>" % "".join("<th>%s</th>" % inline(c.replace("\x01", "|")) for c in head)
        t += "".join("<tr>%s</tr>" % "".join("<td>%s</td>" % inline(c.replace("\x01", "|")) for c in r) for r in rows)
        body.append(t + "</tbody></table>")
        i = j
        continue
    if l.startswith(">"):
        j = i
        quote = []
        while j < len(lines) and lines[j].startswith(">"):
            quote.append(lines[j][1:].lstrip())
            j += 1
        paras = "\n".join(quote).split("\n\n")
        body.append("<blockquote>%s</blockquote>" % "".join("<p>%s</p>" % inline(p.replace("\n", " ")) for p in paras if p.strip()))
        i = j
        continue
    m = re.match(r"^(\s*)([-*]|\d+\.)\s+(.*)", l)
    if m:
        ordered = m.group(2)[0].isdigit()
        items = []
        j = i
        while j < len(lines):
            m2 = re.match(r"^(\s*)([-*]|\d+\.)\s+(.*)", lines[j])
            if m2 and len(m2.group(1)) == len(m.group(1)):
                items.append(m2.group(3))
            elif lines[j].strip() and (lines[j].startswith("  ") or lines[j].startswith("\t")) and items:
                if lines[j].strip().startswith("```"):
                    k = j + 1
                    while k < len(lines) and not lines[k].strip().startswith("```"):
                        k += 1
                    items[-1] += "\x02" + "\n".join(x.strip() for x in lines[j + 1:k])
                    j = k
                else:
                    items[-1] += " " + lines[j].strip()
            elif not lines[j].strip() and j + 1 < len(lines) and re.match(r"^(\s*)([-*]|\d+\.)\s+|^\s{2,}\S", lines[j + 1]):
                pass
            else:
                break
            j += 1
        tag = "ol" if ordered else "ul"

        def item(x):
            if "\x02" in x:
                a, b = x.split("\x02", 1)
                return inline(a) + "<pre><code>%s</code></pre>" % html.escape(b)
            return inline(x)

        body.append("<%s>%s</%s>" % (tag, "".join("<li>%s</li>" % item(x) for x in items), tag))
        i = j
        continue
    if not l.strip():
        i += 1
        continue
    j = i
    para = []
    while j < len(lines) and lines[j].strip() and not re.match(r"^(#|\||>|```|\s*([-*]|\d+\.)\s)", lines[j]):
        para.append(lines[j].strip())
        j += 1
    if not para:
        para, j = [l.strip()], i + 1
    body.append("<p>%s</p>" % inline(" ".join(para)))
    i = j

base = os.path.relpath(os.path.dirname(os.path.abspath(src)), os.path.dirname(os.path.abspath(out))).replace("\\", "/") + "/"
page = """<!doctype html><html><head><meta charset="utf-8"><title>%s (preview)</title><base href="%s">
<style>
body { font: 16px/1.5 -apple-system, "Segoe UI", Helvetica, Arial, sans-serif; color: #1f2328; background: #fff;
       max-width: 900px; margin: 32px auto; padding: 0 32px; }
h1, h2 { border-bottom: 1px solid #d1d9e0; padding-bottom: .3em; } h1 { font-size: 2em; } h2 { font-size: 1.5em; margin-top: 1.6em; }
a { color: #0969da; text-decoration: none; } a:hover { text-decoration: underline; }
code { background: #eff1f3; padding: .2em .4em; border-radius: 6px; font: 85%% ui-monospace, Consolas, monospace; }
pre { background: #f6f8fa; padding: 16px; border-radius: 6px; overflow: auto; } pre code { background: none; padding: 0; }
table { border-collapse: collapse; display: block; overflow: auto; margin: 16px 0; }
th, td { border: 1px solid #d1d9e0; padding: 6px 13px; vertical-align: top; } th { font-weight: 600; background: #f6f8fa; }
tr:nth-child(2n) td { background: #f6f8fa; }
blockquote { margin: 0; padding: 0 1em; color: #59636e; border-left: .25em solid #d1d9e0; }
img { max-width: 100%%; } sub { font-size: 85%%; }
</style></head><body>
%s
</body></html>""" % (html.escape(os.path.basename(src)), base, "\n".join(body))
os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
open(out, "w", encoding="utf-8").write(page)
print("written", out)
