"""check_crawl's robots.txt rule: the pages must be crawlable and the sitemap named; keeping
crawlers out of /api/ is allowed (and is what the site does).

    python3 -m pytest mcp/test_check_crawl.py
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))

import check_crawl

BASE = "https://kelvin.openconverters.com"
SITE_ROBOTS = Path(__file__).parent.parent / "web" / "public" / "robots.txt"


def test_the_sites_robots_txt_passes_and_keeps_crawlers_off_the_api():
    from urllib.robotparser import RobotFileParser
    robots = SITE_ROBOTS.read_text()
    assert check_crawl.robots_problems(200, robots, BASE) == []
    parser = RobotFileParser()
    parser.parse(robots.splitlines())
    assert not parser.can_fetch("*", BASE + "/api/v1/crossref/capacitor/X")


def test_blocking_pages_or_dropping_the_sitemap_fails():
    sitemap = f"Sitemap: {BASE}/sitemap.xml\n"
    assert check_crawl.robots_problems(200, "User-agent: *\nDisallow: /\n" + sitemap, BASE)
    assert check_crawl.robots_problems(200, "User-agent: *\nDisallow: /part/\n" + sitemap, BASE)
    assert check_crawl.robots_problems(200, "User-agent: *\nDisallow: /api/\n", BASE)
    assert check_crawl.robots_problems(404, "", BASE)
