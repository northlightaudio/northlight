"""Print the stacks in Northlight's newest macOS crash report.

macOS writes a report a few seconds after a program crashes, so this waits up to a
minute for one. CI runs it when the packaged app does not open (.github/workflows/ci.yml).
"""

import json
import pathlib
import sys
import time

FOLDER = pathlib.Path.home() / "Library/Logs/DiagnosticReports"


def newest():
    reports = sorted(FOLDER.glob("Northlight*.ips"), key=lambda p: p.stat().st_mtime)
    return reports[-1] if reports else None


def main():
    for _ in range(60):
        if newest() is not None:
            break
        time.sleep(1)
    report = newest()
    if report is None:
        print(f"No crash report in {FOLDER}")
        return 0
    time.sleep(2)  # it may still be writing
    # One line of JSON about the report, then the report itself as JSON.
    body = json.loads(report.read_text(encoding="utf-8").split("\n", 1)[1])
    print(report.name, body.get("exception"), body.get("termination"), body.get("asi"))
    images = body.get("usedImages", [])
    for index, thread in enumerate(body.get("threads", [])):
        crashed = " crashed" if thread.get("triggered") else ""
        print(f"\nThread {index}{crashed} {thread.get('name') or thread.get('queue') or ''}")
        for frame in thread.get("frames", [])[: 60 if crashed else 12]:
            image = images[frame["imageIndex"]].get("name", "?") if "imageIndex" in frame else "?"
            where = frame.get("symbol") or hex(frame.get("imageOffset", 0))
            print(f"  {image}  {where} + {frame.get('symbolLocation', 0)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
