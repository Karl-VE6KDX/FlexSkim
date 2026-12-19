#!/usr/bin/env python3
"""Builds web/help.html from tools/help/help.src.html: inlines the screenshots in docs/help-img/ as JPEG data URIs
and fills in the version, so OctoSkim can serve the guide with no extra files. Needs Pillow (pip install pillow).
Run from the project folder: python3 tools/help/make_help.py"""
import base64, io, os, re, sys
from PIL import Image
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
src = open(os.path.join(root, "tools/help/help.src.html"), encoding="utf-8").read()
ver = re.search(r"project\(octoskim VERSION ([0-9.]+)", open(os.path.join(root, "CMakeLists.txt")).read()).group(1)

def img(m):
    name, cap = m.group(1), m.group(2)
    im = Image.open(os.path.join(root, "docs/help-img", name + ".png")).convert("RGB")
    if im.width > 1100:
        im = im.resize((1100, round(im.height * 1100 / im.width)), Image.LANCZOS)
    b = io.BytesIO(); im.save(b, "JPEG", quality=80, optimize=True)
    uri = "data:image/jpeg;base64," + base64.b64encode(b.getvalue()).decode()
    w = " style=\"width:390px;max-width:100%\"" if name == "iphone" else ""
    return f'<figure><img src="{uri}" alt="{cap}"{w}><figcaption>{cap}</figcaption></figure>'

out = re.sub(r"\{\{IMG:([a-z_]+)\|([^}]*)\}\}", img, src).replace("{{VERSION}}", ver)
open(os.path.join(root, "web/help.html"), "w", encoding="utf-8").write(out)
print(f"web/help.html: {len(out) // 1024} KB, version {ver}")
