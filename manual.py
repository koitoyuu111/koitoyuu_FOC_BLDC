"""用标准库将随包中文手册转成可离线打开、检索和打印的 HTML。"""
import html
import re
from pathlib import Path


def inline(text):
    text = html.escape(text)
    text = re.sub(r'\*\*(.+?)\*\*', r'<strong>\1</strong>', text)
    return re.sub(r'\x60([^\x60]+)\x60', r'<code>\1</code>', text)


def render(source, title):
    parts, nav = [], []
    table = listing = False
    for raw in source.splitlines() + [""]:
        line = raw.strip()
        row = line.startswith("|") and line.endswith("|")
        item = line.startswith("- ")
        if table and not row:
            parts.append("</table></div>")
            table = False
        if listing and not item:
            parts.append("</ul>")
            listing = False
        if not line:
            continue
        if row:
            cells = [x.strip() for x in line[1:-1].split("|")]
            if all(re.fullmatch(r":?-{2,}:?", x) for x in cells):
                continue
            tag = "td" if table else "th"
            if not table:
                parts.append('<div class="scroll"><table>')
                table = True
            parts.append("<tr>" + "".join(f"<{tag}>{inline(c)}</{tag}>" for c in cells) + "</tr>")
        elif item:
            if not listing:
                parts.append("<ul>")
                listing = True
            parts.append("<li>" + inline(line[2:]) + "</li>")
        elif line.startswith("## "):
            key = f"section{len(nav)}"
            label = inline(line[3:])
            nav.append(f'<a href="#{key}">{label}</a>')
            parts.append(f'<h2 id="{key}">{label}</h2>')
        elif line.startswith("### "):
            parts.append("<h3>" + inline(line[4:]) + "</h3>")
        elif line.startswith("# "):
            parts.append("<h1>" + inline(line[2:]) + "</h1>")
        else:
            parts.append("<p>" + inline(line) + "</p>")
    if not nav:
        raise ValueError(f"{title} 缺少章节")
    css = """
*{box-sizing:border-box}body{margin:0;background:#f7f6ef;color:#21312b;font:15px/1.82 'Segoe UI','Microsoft YaHei',sans-serif}
main{max-width:1220px;margin:auto;display:grid;grid-template-columns:245px minmax(0,1fr);gap:44px;padding:40px 4% 80px}
nav{align-self:start;position:sticky;top:26px;max-height:91vh;overflow:auto;font-size:13px}
nav a{display:block;padding:7px 0;border-bottom:1px solid #dbded3;color:#216051;text-decoration:none}
nav a:hover{color:#b45e18}b{font:700 14px monospace;letter-spacing:1px}h1{font-size:28px;line-height:1.4;margin:0 0 24px}
h2{font-size:20px;line-height:1.45;margin:36px 0 14px;border-left:4px solid #e9a239;padding-left:11px;scroll-margin:15px}
h3{font-size:16px}p,li{overflow-wrap:anywhere}p{margin:9px 0}li{margin:7px 0}ul{padding-left:22px}
.scroll{overflow-x:auto}table{width:100%;border-collapse:collapse;font-size:14px;text-align:left}
td,th{padding:8px 10px;vertical-align:top;border-bottom:1px solid #d8dace}th{background:#e9eadf}
td:first-child{color:#126554;font-weight:600;min-width:86px}code{font: .94em Consolas,monospace;color:#13634d;overflow-wrap:anywhere}
@media(max-width:820px){main{display:block;padding:18px}nav{position:static;max-height:none;margin-bottom:32px}}
@media print{body{background:white;font-size:11pt}nav{display:none}main{display:block;padding:0}.scroll{overflow:visible}tr{break-inside:avoid}h2,h3{break-after:avoid}}
"""
    return ('<!doctype html><html lang="zh-CN"><meta charset="utf-8">'
            '<meta name="viewport" content="width=device-width,initial-scale=1">'
            f'<title>{html.escape(title)}</title><style>{css}</style>'
            '<main><nav><b>koitoyuu / 4310</b>' + "".join(nav) +
            '</nav><article>' + "\n".join(parts) + '</article></main></html>')


def publish_docs(root: Path, stage: Path, version: str, files: dict):
    result = []
    for title, path in files.items():
        text = (root / path).read_text(encoding="utf8")
        if version not in text.splitlines()[0]:
            raise ValueError(f"请先更新 {path} 的内容与首行版本 {version}")
        name = title + ".html"
        (stage / name).write_text(render(text, title), encoding="utf8")
        result.append(name)
    return result
