#!/usr/bin/env python3
"""A crawler's-eye check of the live part pages (ABT #1915) — what a search engine or an AI
fetcher that does not run JavaScript receives. Stands in for the Search Console indexing sample.

    python3 mcp/check_crawl.py [BASE_URL] [SAMPLE]

robots.txt must allow the pages and name the sitemap (it may keep crawlers out of /api/, and does:
an API call is a computation, not a page); the sitemap index and its children must be
well-formed; then SAMPLE pages spread over the children are fetched with no JS and must carry the
MPN in <title> and <h1>, a parseable schema.org Product (JSON-LD) naming the same MPN, a spec
table, a canonical JSON alternate, and the substitutes section (a link to the cross-reference,
not a list: pages run no cross-reference). Paced under 40 requests/minute.
"""

import json
import re
import sys
import time
import urllib.error
import urllib.request
from html import unescape
from urllib.robotparser import RobotFileParser
from xml.etree import ElementTree

BASE = "https://kelvin.openconverters.com"
SAMPLE = 40
NS = {"s": "http://www.sitemaps.org/schemas/sitemap/0.9"}


def get(url: str) -> tuple[int, str]:
    for _ in range(4):
        try:
            with urllib.request.urlopen(urllib.request.Request(
                    url, headers={"User-Agent": "kelvin-crawl-check"}), timeout=120) as r:
                code, body = r.status, r.read().decode()
        except urllib.error.HTTPError as e:
            code, body = e.code, ""
        if code != 429:
            time.sleep(1.6)
            return code, body
        time.sleep(8)
    return 429, ""


# What robots.txt must let a crawler fetch. /api/ may be disallowed; none of these may be.
CRAWLABLE = ("/", "/part/capacitor/GRM188R71H104KA93D", "/part/capacitor", "/sitemap.xml",
             "/sitemap-capacitor-1.xml", "/quality", "/llms.txt")


def robots_problems(code: int, robots: str, base: str) -> list[str]:
    """robots.txt must name the sitemap and allow every page; disallowing other paths
    (the API) is fine."""
    if code != 200:
        return [f"robots.txt: {code}"]
    problems = []
    if "Sitemap: " + base + "/sitemap.xml" not in robots.splitlines():
        problems.append(f"robots.txt does not name {base}/sitemap.xml")
    parser = RobotFileParser()
    parser.parse(robots.splitlines())
    for path in CRAWLABLE:
        if not parser.can_fetch("*", base + path):
            problems.append(f"robots.txt disallows {path}")
    return problems


def main() -> int:
    problems = []
    code, robots = get(BASE + "/robots.txt")
    problems += robots_problems(code, robots, BASE)
    code, index = get(BASE + "/sitemap.xml")
    children = [e.text for e in ElementTree.fromstring(index).iterfind(".//s:loc", NS)] if code == 200 else []
    if not children:
        problems.append(f"sitemap.xml: {code}, no children")
    per = max(1, SAMPLE // max(1, len(children)))
    urls = []
    for child in children:
        code, xml = get(child)
        locs = [e.text for e in ElementTree.fromstring(xml).iterfind(".//s:loc", NS)] if code == 200 else []
        if not locs:
            problems.append(f"{child}: {code}, no URLs")
        urls += locs[:: max(1, len(locs) // per)][:per]
    checked = 0
    for url in urls[:SAMPLE]:
        code, page = get(url)
        checked += 1
        if code != 200:
            problems.append(f"{url}: {code}")
            continue
        mpn = unescape(re.search(r"<h1>(.*?)</h1>", page, re.S).group(1)) if "<h1>" in page else ""
        ld = re.search(r'<script type="application/ld\+json">(.*?)</script>', page, re.S)
        checks = {
            "h1 holds the MPN": bool(mpn),
            "title holds the MPN": bool(mpn) and mpn in unescape(re.search(r"<title>(.*?)</title>", page, re.S).group(1)),
            "JSON-LD Product names the same MPN": bool(ld) and json.loads(ld.group(1)).get("mpn") == mpn,
            "spec table": "<table>" in page and "<th>" in page,
            "JSON alternate link": "rel=alternate type='application/json'" in page,
            "substitutes section": "<h2>Substitutes</h2>" in page,
        }
        for name, ok in checks.items():
            if not ok:
                problems.append(f"{url}: missing — {name}")
    print(f"robots.txt, {len(children)} sitemap files, {checked} pages fetched without JavaScript")
    for p in problems:
        print("PROBLEM", p)
    print(f"{len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    # Read here, not at import, so the robots rule can be imported by its test.
    BASE = (sys.argv[1] if len(sys.argv) > 1 else BASE).rstrip("/")
    SAMPLE = int(sys.argv[2]) if len(sys.argv) > 2 else SAMPLE
    sys.exit(main())
