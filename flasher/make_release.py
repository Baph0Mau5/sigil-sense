#!/usr/bin/env python3
"""Package built sigil-sense firmware for the Sigil flasher.

    flasher/make_release.py [--build DIR] [--boards FILE] --out DIR [--version V]

Reads every board in boards.conf, takes its build from <build>/<board>/ (flash_args tells the
offsets), and writes <out>/<board>/{bootloader,partition-table,app}.bin plus <out>/manifest.json:

  {"version": "...", "built": "...", "boards": [
     {"id": "marauder-mini-v3", "name": "...", "chip": "esp32c5", "console": "uart",
      "untested": false, "screen": true, "sd": true, "gps": true, "band": "2g4", "role": "off",
      "flash": {"mode": "dio", "freq": "80m", "size": "4MB"},
      "files": [{"address": 8192, "path": "marauder-mini-v3/bootloader.bin", "size": ..., "sha256": "..."}, ...]}]}

Boards that were not built are left out (and listed on stderr).
"""
import argparse, hashlib, json, os, re, shutil, subprocess, sys
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.join(HERE, "..", "firmware", "sigil-sense")
# ota_data_initial.bin (blank OTA data) makes a board that last updated over the air boot the app
# written here (ota_0) instead of its old ota_1 slot.
NAMES = {"bootloader": "bootloader.bin", "partition": "partition-table.bin", "otadata": "ota_data_initial.bin"}
# What testers see in the flasher. A board missing here falls back to its boards.conf notes.
DISPLAY = {
    "awok-dual-c5-touch": "AWOK Dual C5 Touch: white port (screen chip)",
    "awok-dual-c5-touch-f0": "AWOK Dual C5 Touch: orange port (second chip)",
    "awok-dual-c5-mini": "AWOK Dual C5 Mini: chip A (2.4 GHz)",
    "awok-dual-c5-mini-b": "AWOK Dual C5 Mini: chip B (5 GHz)",
    "jcmk-c5-wardriver": "JCMK C5 Wardriver",
    "marauder-v8": "JCMK Marauder v8 (C5)",
    "marauder-mini-v3": "JCMK Marauder Mini v3 (C5)",
    "marauder-v6": "JCMK Marauder v6 / v6.1",
    "marauder-v4": "JCMK Marauder v4 OG",
    "lilygo-t-dongle-c5": "LilyGo T-Dongle C5",
    "biscuit-crumb": "Biscuit Crumb",
    "waveshare-c5-touch-35": "Waveshare ESP32-C5 Touch LCD 3.5\"",
    "lilygo-t-deck-plus": "LilyGo T-Deck Plus",
    "xiao-c5-node": "Seeed XIAO ESP32-C5 (node)",
    "esp32c5-devkit": "Generic ESP32-C5 devkit (native USB)",
    "esp32-generic": "Generic ESP32 (WROOM)",
}


def board_rows(path):
    for line in open(path):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        c = line.rstrip("\n").split("|")
        if len(c) < 15:
            continue
        yield {"id": c[0], "chip": c[1], "console": c[2], "gps": c[3] not in ("-1", "-", ""),
               "display": c[7], "sd": c[8] not in ("-", ""), "band": c[12] or "2g4",
               "role": c[13] or "off", "notes": "|".join(c[14:])}


def display_name(notes):
    n = notes.replace("UNTESTED", "").strip()
    n = re.split(r":\s", n, maxsplit=1)[0]          # "AWOK Dual C5 Touch, WHITE port (screen ...)"
    return n.strip(" ,") or "Unnamed board"


def version():
    try:
        sha = subprocess.check_output(["git", "-C", HERE, "rev-parse", "--short", "HEAD"], text=True).strip()
    except Exception:
        sha = "local"
    return datetime.now(timezone.utc).strftime("%Y%m%d-%H%M") + "-" + sha


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=os.path.join(FW, "build"))
    ap.add_argument("--boards", default=os.path.join(FW, "boards.conf"))
    ap.add_argument("--out", required=True)
    ap.add_argument("--version", default=None, help="default: firmware/sigil-sense/VERSION")
    a = ap.parse_args()

    if os.path.exists(a.out):
        shutil.rmtree(a.out)
    os.makedirs(a.out)
    out_boards, missing = [], []
    for b in board_rows(a.boards):
        bd = os.path.join(a.build, b["id"])
        fa = os.path.join(bd, "flash_args")
        if not os.path.exists(fa):
            missing.append(b["id"])
            continue
        words = open(fa).read().split()
        flash = {"mode": words[words.index("--flash_mode") + 1], "freq": words[words.index("--flash_freq") + 1],
                 "size": words[words.index("--flash_size") + 1]}
        files = []
        os.makedirs(os.path.join(a.out, b["id"]))
        pairs = [w for w in words if not w.startswith("--")][3:]        # skip the three option values
        for addr, rel in zip(pairs[0::2], pairs[1::2]):
            src = os.path.join(bd, rel)
            kind = "bootloader" if "bootloader" in rel else "partition" if "partition" in rel else "otadata" if "ota_data" in rel else "app"
            name = NAMES.get(kind, "app.bin")
            data = open(src, "rb").read()
            open(os.path.join(a.out, b["id"], name), "wb").write(data)
            files.append({"address": int(addr, 16), "path": f"{b['id']}/{name}", "kind": kind,
                          "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
        files.sort(key=lambda f: f["address"])
        out_boards.append({"id": b["id"], "name": DISPLAY.get(b["id"]) or display_name(b["notes"]), "chip": b["chip"],
                           "console": b["console"], "untested": "UNTESTED" in b["notes"],
                           "screen": b["display"] not in ("-", ""), "sd": b["sd"], "gps": b["gps"],
                           "band": b["band"], "role": b["role"], "notes": b["notes"].replace("UNTESTED", "").strip(),
                           "flash": flash, "files": files})
    vf = os.path.join(FW, "VERSION")
    man = {"version": a.version or (open(vf).read().strip() if os.path.exists(vf) else version()), "built": datetime.now(timezone.utc).isoformat(timespec="seconds"),
           "boards": out_boards}
    json.dump(man, open(os.path.join(a.out, "manifest.json"), "w"), indent=1)
    print(f"{len(out_boards)} boards packaged into {a.out} (version {man['version']})")
    if missing:
        print("not built, left out: " + ", ".join(missing), file=sys.stderr)


if __name__ == "__main__":
    main()
