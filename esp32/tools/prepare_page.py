#!/usr/bin/env python3
"""Gzip the EQ page (../zero/web/eq.html) into main/www/eq.html.gz for embedding in the firmware.

Adds window.EQ8_SELF=true so the page talks to the board that served it (port 80, not the Pis' 8888)."""
import gzip, sys
from pathlib import Path

ESP = Path(__file__).resolve().parent.parent
PAGE = ESP.parent / "zero" / "web" / "eq.html"
OUT = ESP / "main" / "www" / "eq.html.gz"

html = PAGE.read_text(encoding="utf-8")
if "<head>" not in html:
    sys.exit("eq.html has no <head> tag")
html = html.replace("<head>", "<head><script>window.EQ8_SELF=true;</script>", 1)
gz = gzip.compress(html.encode("utf-8"), compresslevel=9, mtime=0)
OUT.parent.mkdir(parents=True, exist_ok=True)
if not OUT.exists() or OUT.read_bytes() != gz:
    OUT.write_bytes(gz)
print(f"prepare_page: eq.html {len(html)} bytes -> {len(gz)} gzipped")
