"""Open tokstress report pages in Chromium, Firefox and WebKit and fail on any problem.

Used by .github/workflows/report-browser.yml (docs/design.md 10.12), and by hand:

    pip install -r requirements-ci.txt && playwright install chromium firefox webkit
    python tools/check_report_pages.py --screenshots shots results/run/report.html ...

Each page is opened from disk twice per browser: light mode at desktop width and dark mode at
phone width. A page fails on any console error or warning, uncaught exception or request (the
page must make none: its CSP blocks them, which would also show as a console error), if its script
does not set data-rendered="ok" on <body>, if a chart's "Show as table" gives an empty table, or if
a relative link points to a file that does not exist; what happens while the screenshot is taken
does not count (see check_page). Screenshots of the light pages, full length,
go to --screenshots.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from playwright.sync_api import Page, sync_playwright

BROWSERS = ("chromium", "firefox", "webkit")
VIEWS = (("light", 1200), ("dark", 390))  # (colour scheme, viewport width)


def check_page(page: Page, path: Path) -> list[str]:
    """Open one page and return its problems."""
    url = path.as_uri()
    problems: list[str] = []
    page.on(
        "console",
        lambda m: problems.append(f"console {m.type}: {m.text}")
        if m.type in ("error", "warning")
        else None,
    )
    page.on("pageerror", lambda e: problems.append(f"exception: {e}"))
    page.on(
        "request",
        lambda r: problems.append(f"request: {r.url}") if r.url != url else None,
    )
    page.goto(url)
    page.wait_for_selector("body[data-rendered]", timeout=15_000)
    if page.get_attribute("body", "data-rendered") != "ok":
        problems.append("the page script did not finish (data-rendered is not ok)")
    figures = page.locator("figure.chart")
    for i in range(figures.count()):
        figure = figures.nth(i)
        if figure.locator(".plot svg").count() == 0:
            continue  # a "no data" note instead of a chart
        title = figure.locator("h3").inner_text()
        figure.get_by_role("button", name="Show as table").click()
        if figure.locator("table tbody tr").count() == 0:
            problems.append(f"{title}: Show as table gives an empty table")
        box = figure.locator(".plot svg").bounding_box()
        if box:  # the tooltip code runs; an exception in it is caught by "pageerror"
            page.mouse.move(box["x"] + box["width"] / 2, box["y"] + box["height"] / 2)
    for link in page.locator("a[href]").all():
        href = link.get_attribute("href") or ""
        if href.startswith(("https://", "#")):
            continue
        if not (path.parent / href).resolve().exists():
            problems.append(f"broken link: {href}")
    # A copy: anything after this is not the page's. Playwright's screenshots inject a stylesheet,
    # which the page's CSP blocks, and WebKit reports that as a console error.
    return list(problems)


def label(path: Path) -> str:
    """A short name for a page: its directory, with the sweep's directory for a level."""
    if path.parent.name.startswith("step-"):
        return f"{path.parent.parent.name}_{path.parent.name}"
    return path.parent.name if path.name == "report.html" else path.stem


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("pages", nargs="+", type=Path, help="report.html files")
    parser.add_argument(
        "--screenshots", type=Path, help="directory for the screenshots"
    )
    args = parser.parse_args()
    pages = [p.resolve() for p in args.pages]
    missing = [str(p) for p in pages if not p.is_file()]
    if missing:
        print("no such page: " + ", ".join(missing), file=sys.stderr)
        return 1
    if args.screenshots:
        args.screenshots.mkdir(parents=True, exist_ok=True)

    failed = 0
    with sync_playwright() as playwright:
        for name in BROWSERS:
            browser = getattr(playwright, name).launch()
            for path in pages:
                for scheme, width in VIEWS:
                    context = browser.new_context(
                        color_scheme=scheme, viewport={"width": width, "height": 900}
                    )
                    page = context.new_page()
                    problems = check_page(page, path)
                    if args.screenshots and scheme == "light":
                        shot = args.screenshots / f"{name}-{label(path)}.png"
                        page.screenshot(path=str(shot), full_page=True)
                    context.close()
                    status = "ok" if not problems else "FAILED"
                    print(f"{name:8} {scheme:5} {label(path):28} {status}")
                    for problem in problems:
                        print(f"    {problem}")
                    failed += bool(problems)
            browser.close()
    print(f"{failed} page view(s) failed" if failed else "all pages ok")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
