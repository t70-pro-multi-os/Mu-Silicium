#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Print Windows event log records as one line each: time, provider, event id, data.

Usage: evtx2txt.py FILE.evtx [--since YYYY-MM-DDTHH:MM] [--provider NAME ...]
Times are the record's SystemTime as written (UTC by Windows' clock).
"""
import argparse
import re
import sys
import xml.etree.ElementTree as ET

import Evtx.Evtx as evtx

NS = {"e": "http://schemas.microsoft.com/win/2004/08/events/event"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--since", default="")
    ap.add_argument("--provider", nargs="*", default=[])
    a = ap.parse_args()
    skipped = 0
    with evtx.Evtx(a.file) as log:
        for rec in log.records():
            # python-evtx raises on some substitution types (e.g. KeyError 132
            # on a 26100 System.evtx). Skip that record, not the rest of the log.
            try:
                root = ET.fromstring(rec.xml())
            except Exception:
                skipped += 1
                continue
            sysn = root.find("e:System", NS)
            prov = sysn.find("e:Provider", NS).get("Name", "")
            eid = sysn.find("e:EventID", NS).text or ""
            t = sysn.find("e:TimeCreated", NS).get("SystemTime", "")[:19]
            if a.since and t.replace("T", " ") < a.since.replace("T", " "):
                continue
            if a.provider and not any(p.lower() in prov.lower() for p in a.provider):
                continue
            parts = []
            ed = root.find("e:EventData", NS)
            if ed is not None:
                for d in ed:
                    v = re.sub(r"\s+", " ", (d.text or "").strip())
                    n = d.get("Name")
                    parts.append(f"{n}={v}" if n else v)
            ud = root.find("e:UserData", NS)
            if ud is not None:
                parts.append(re.sub(r"\s+", " ", ET.tostring(ud, encoding="unicode"))[:300])
            print(t, prov, eid, " | ".join(parts)[:400])
    if skipped:
        print(f"evtx2txt: skipped {skipped} record(s) python-evtx could not render", file=sys.stderr)


if __name__ == "__main__":
    sys.exit(main())

