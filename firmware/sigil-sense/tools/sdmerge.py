#!/usr/bin/env python3
"""Combine and clean Sigil SD-card logs from one or more boards.

    tools/sdmerge.py --src CARD1/sigil --src CARD2/sigil --out STAGING --start 27 [--own MAC ...]

Rows from every sigil_NNNN.csv under each --src are merged in time order, split into drives
(a gap of over 30 minutes starts a new one), and run through the firmware's own repeat filter
(main/logdedup.c, loaded with ctypes): per drive, a Wi-Fi BSSID at most twice (the second
time only 20 m or more from the first row), a BLE address once, the --own addresses never.
Each drive becomes one STAGING/sigil_NNNN.csv, numbered from --start in time order.

Receipts: a source file's upload receipts come from its marker files (sigil_N.csv.wigle,
.wdg, .wardrift) or the folder's uploads.json. A new file gets a service's receipt only when
every row in it came from files that service already has; STAGING/uploads.json holds them.
STAGING/report.json lists what came from where. Nothing outside STAGING is written.

Upload status is tracked per row and per service. A source folder may itself be a master
log: for a file there without all three receipts, its pending-upload/ copies
(sigil_N.csv, sigil_N_2.csv, ...) hold the rows some service still lacks, with
pending-upload/uploads.json saying which services each copy already reached; every other
row of that file reached all three (receipts are per file, so a merged file mixes them).

--unified writes the result as one master log (user, 2026-11-22): one
STAGING/master.csv holding every row that all three services have (no split by service or
by drive), and --pending DIR holding only the rows some service still lacks. A folder with a
master.csv is read back the same way: master.csv as uploaded, pending-upload/ files as
uploaded only to the services pending-upload/uploads.json lists. So once a
held file is uploaded and recorded there, the next merge moves its rows into master.csv.

--pending DIR also writes, for each new file without all three receipts, upload-only copies
of just the rows some service lacks: a service is skipped for a row it already has, or for
a device it already got in that drive. Rows needing the same services share a file, and
DIR/uploads.json marks the services each file must not be sent to again.
"""
import argparse, ctypes, glob, heapq, json, os, re, subprocess, sys, tempfile
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
MAIN = os.path.join(HERE, "..", "main")
SVCS = ("wigle", "wdg", "wardrift")
GAP_S = 30 * 60


class Ent(ctypes.Structure):
    _fields_ = [("mac", ctypes.c_uint8 * 6), ("gen", ctypes.c_uint8), ("state", ctypes.c_uint8),
                ("lat", ctypes.c_int32), ("lon", ctypes.c_int32)]


class Dedup(ctypes.Structure):
    _fields_ = [("t", ctypes.POINTER(Ent)), ("cap", ctypes.c_uint32), ("used", ctypes.c_uint32),
                ("gen", ctypes.c_uint8), ("own", (ctypes.c_uint8 * 6) * 6), ("own_n", ctypes.c_int),
                ("resets_full", ctypes.c_uint32)]


def load_filter(tmp):
    so = os.path.join(tmp, "liblogdedup.so")
    subprocess.check_call(["cc", "-O2", "-shared", "-fPIC", "-I", MAIN, os.path.join(MAIN, "logdedup.c"),
                           "-lm", "-o", so])
    lib = ctypes.CDLL(so)
    lib.logdedup_admit.restype = ctypes.c_bool
    lib.logdedup_admit.argtypes = [ctypes.POINTER(Dedup), ctypes.c_bool, ctypes.c_char_p, ctypes.c_double, ctypes.c_double]
    return lib


def mac_bytes(s):
    p = s.split(":")
    if len(p) != 6 or not all(re.fullmatch(r"[0-9A-Fa-f]{2}", x) for x in p):
        return None
    return bytes(int(x, 16) for x in p)


def receipts(folder, name):
    if name.lower() == "master.csv":                # the unified master log holds uploaded rows only
        return set(SVCS)
    have = set()
    db = os.path.join(folder, "uploads.json")
    if os.path.exists(db):
        entry = json.load(open(db)).get("files", {}).get(name.lower(), {})
        have |= {s for s in SVCS if "uploaded" in entry.get(s, {})}
    for s in SVCS:
        if os.path.exists(os.path.join(folder, name + "." + s)):
            have.add(s)
    return have


def rows(path, src_id):
    """(epoch, src_id, path, raw_line, mac, ble, lat, lon) for each data row of one file."""
    with open(path, "rb") as f:
        for raw in f:
            if raw.startswith(b"WigleWifi") or raw.startswith(b"MAC,"):
                continue
            c = raw.split(b",")
            if len(c) < 10:
                continue
            try:
                t = datetime.strptime(c[3].decode(), "%Y-%m-%d %H:%M:%S").replace(tzinfo=timezone.utc).timestamp()
                lat, lon = float(c[7]), float(c[8])
            except ValueError:
                continue
            m = mac_bytes(c[0].decode("latin-1"))
            if m is None:
                continue
            yield (t, src_id, path, raw, m, c[2] == b"[BLE]", lat, lon)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", action="append", required=True, help="a card's sigil folder (repeatable)")
    ap.add_argument("--out", required=True, help="empty staging folder for the results")
    ap.add_argument("--start", type=int, required=True, help="number of the first new file")
    ap.add_argument("--own", action="append", default=[], help="a board's own MAC, never logged (repeatable)")
    ap.add_argument("--header-from", help="file whose first line becomes the header (default: first source file)")
    ap.add_argument("--pending", help="folder for upload-only files of rows never uploaded")
    ap.add_argument("--unified", action="store_true", help="write one master.csv of uploaded rows (needs --pending)")
    ap.add_argument("--pending-header-from", help="header for the upload-only files (default: that of the board the rows came from)")
    a = ap.parse_args()

    os.makedirs(a.out, exist_ok=True)
    if os.listdir(a.out):
        sys.exit(f"{a.out} is not empty")
    sources = []                                    # per source folder: its files, oldest first
    if a.unified and not a.pending:
        sys.exit("--unified needs --pending")
    for i, folder in enumerate(a.src):
        if os.path.exists(os.path.join(folder, "master.csv")):     # a unified master log
            pdir = os.path.join(folder, "pending-upload")
            files = [os.path.join(folder, "master.csv")] + [
                p for p in glob.glob(os.path.join(pdir, "*")) if re.fullmatch(r"sigil_\d+(_\d+)?\.csv", os.path.basename(p), re.I)]
        else:
            files = [p for p in glob.glob(os.path.join(folder, "*")) if re.fullmatch(r"sigil_\d+\.csv", os.path.basename(p), re.I)]
        firsts = []
        for p in files:
            t = next(rows(p, i), None)
            if t:
                firsts.append((t[0], p))
        sources.append([p for _, p in sorted(firsts)])
        print(f"source {i}: {folder}: {len(firsts)} log files with rows")
    rec = {p: receipts(os.path.dirname(p), os.path.basename(p)) for s in sources for p in s}
    ALL = frozenset(SVCS)
    pend_of = {}                                   # master file -> {row: services that have it}
    pend_hdr = {}                                  # master file -> header of its pending copies
    for s in sources:
        for p in s:
            if rec[p] >= ALL:
                continue
            pdir = os.path.join(os.path.dirname(p), "pending-upload")
            stem = os.path.basename(p)[:-4]
            copies = [q for q in glob.glob(os.path.join(pdir, stem + "*.csv"))
                      if re.fullmatch(re.escape(stem) + r"(_\d+)?\.csv", os.path.basename(q), re.I)]
            if copies:
                pend_of[p] = {}
                pend_hdr[p] = open(sorted(copies)[0], "rb").readlines()[:2]
                for q in copies:
                    have_q = frozenset(receipts(pdir, os.path.basename(q)))
                    for r in rows(q, -1):
                        pend_of[p][r[3]] = have_q

    def have_row(path, raw):                       # the services that already have this row
        if rec[path] >= ALL:
            return ALL
        if path in pend_of:
            return pend_of[path].get(raw, ALL)
        return frozenset(rec[path])
    header = open(a.header_from or sources[0][0], "rb").readlines()[:2]

    with tempfile.TemporaryDirectory() as tmp:
        lib = load_filter(tmp)
        cap = 1 << 17
        table = (Ent * cap)()
        d = Dedup()
        lib.logdedup_init(ctypes.byref(d), table, cap)
        own = {mac_bytes(m) for m in a.own}        # skipped here: the firmware's table holds only 6

        # Every file is its own time-ordered stream (held files of one drive overlap in time);
        # ties go to the earlier source, then the earlier file.
        fidx = {p: k for s in sources for k, p in enumerate(s)}
        stream = heapq.merge(*(rows(p, i) for i, s in enumerate(sources) for p in s),
                             key=lambda r: (r[0], r[1], fidx[r[2]]))
        drives, cur, last = [], None, None
        for t, src, path, raw, m, ble, lat, lon in stream:
            if last is None or t - last > GAP_S:
                lib.logdedup_reset(ctypes.byref(d))
                cur = {"first": t, "rows_in": 0, "rows": [], "from": set(), "devices": set(), "in_files": set(),
                       "uploaded_dev": {sv: set() for sv in SVCS}}
                drives.append(cur)
            last = t
            cur["last"] = t
            cur["rows_in"] += 1
            cur["in_files"].add(path)
            if m not in own:
                cur["devices"].add((m, ble))
            hv = have_row(path, raw)
            for sv in hv:
                cur["uploaded_dev"][sv].add((m, ble))
            if m not in own and lib.logdedup_admit(ctypes.byref(d), ble, m, lat, lon):
                cur["rows"].append((raw, m, ble, path, hv))
                cur["from"].add(path)
        if d.resets_full:
            print(f"warning: the repeat table filled {d.resets_full} times; raise cap", file=sys.stderr)

    db, report, ok = {"version": 1, "files": {}}, [], True
    master_rows, held_total = [], 0
    pdb, pnote = {"version": 1, "files": {}}, []
    for k, dr in enumerate(drives):
        no = a.start + k
        name = f"sigil_{no:04d}.csv"
        if not a.unified:
            with open(os.path.join(a.out, name), "wb") as f:
                f.writelines(header)
                f.writelines(r[0] for r in dr["rows"])
        have = set(SVCS)
        for r in dr["rows"]:
            have &= r[4]
        stamp = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M:%S")
        if have and not a.unified:
            db["files"][name] = {s: {"uploaded": stamp} for s in SVCS if s in have}
        got = {(r[1], r[2]) for r in dr["rows"]}
        lost = dr["devices"] - got
        counts = {}
        for r in dr["rows"]:
            counts[(r[1], r[2])] = counts.get((r[1], r[2]), 0) + 1
        over = [k2 for k2, v in counts.items() if v > (1 if k2[1] else 2)]
        owns = sum(1 for r in dr["rows"] if r[1] in own)
        ok &= not lost and not over and not owns
        pend = 0
        if a.pending and have != set(SVCS):
            groups, src_of = {}, {}                    # services still needed -> rows, first row's file
            for r in dr["rows"]:
                need = frozenset(sv for sv in ALL - r[4] if (r[1], r[2]) not in dr["uploaded_dev"][sv])
                if need:
                    groups.setdefault(need, []).append(r[0])
                    src_of.setdefault(need, r[3])
                else:
                    master_rows.append(r[0])
            order = sorted(groups, key=lambda g: (-len(groups[g]), sorted(g)))
            for gi, need in enumerate(order):
                sp = src_of[need]
                ph = (open(a.pending_header_from, "rb").readlines()[:2] if a.pending_header_from
                      else pend_hdr.get(sp) or open(sp, "rb").readlines()[:2])
                pname = name if gi == 0 else f"sigil_{no:04d}_{gi + 1}.csv"
                os.makedirs(a.pending, exist_ok=True)
                with open(os.path.join(a.pending, pname), "wb") as f:
                    f.writelines(ph + groups[need])
                if ALL - need:
                    pdb["files"][pname] = {sv: {"uploaded": "before " + stamp} for sv in SVCS if sv not in need}
                pend += len(groups[need])
                held_total += len(groups[need])
                pnote.append(f"{pname}: {len(groups[need])} rows for {'+'.join(sorted(need))}")
        if a.unified and have == set(SVCS):
            master_rows.extend(r[0] for r in dr["rows"])
        fmt = lambda t: datetime.fromtimestamp(t, timezone.utc).strftime("%Y-%m-%d %H:%M:%S")
        report.append({"file": name, "utc": [fmt(dr["first"]), fmt(dr["last"])], "rows_in": dr["rows_in"],
                       "rows_out": len(dr["rows"]), "devices": len(dr["devices"]), "lost": len(lost),
                       "over_cap": len(over), "own_rows": owns, "receipts": sorted(have), "pending_rows": pend,
                       "sources": sorted(os.path.relpath(p, os.path.commonpath(a.src)) for p in dr["in_files"])})
        print(f"{name}  {fmt(dr['first'])} .. {fmt(dr['last'])} UTC  rows {dr['rows_in']} -> {len(dr['rows'])}  "
              f"devices {len(dr['devices'])} lost {len(lost)} over-cap {len(over)}  receipts {sorted(have) or '-'}"
              + (f"  to upload {pend}" if a.pending and have != set(SVCS) else ""))
    if a.unified:
        with open(os.path.join(a.out, "master.csv"), "wb") as f:
            f.writelines([b"WigleWifi-1.6,appRelease=sigil-master,model=sigil-master-log,release=sigil-master,"
                          b"device=sigil-master,display=,board=many,brand=Sigil,star=Sol,body=3,subBody=0\n", header[1]])
            f.writelines(master_rows)
        admitted = sum(len(dr["rows"]) for dr in drives)
        print(f"master.csv: {len(master_rows)} rows uploaded everywhere; held: {held_total}; "
              f"together {len(master_rows) + held_total} of {admitted} rows")
        ok &= len(master_rows) + held_total == admitted
    else:
        json.dump(db, open(os.path.join(a.out, "uploads.json"), "w"), indent=0)
    if a.pending and pnote:
        json.dump(pdb, open(os.path.join(a.pending, "uploads.json"), "w"), indent=0)
        print("held for upload: " + "; ".join(pnote))
    json.dump(report, open(os.path.join(a.out, "report.json"), "w"), indent=1)
    print("CHECKS PASSED" if ok else "CHECKS FAILED")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
