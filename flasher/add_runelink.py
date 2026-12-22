#!/usr/bin/env python3
"""Add Rune Link to a packaged flasher firmware folder.

    flasher/add_runelink.py <rune-link-firmware.zip> <firmware dir>

The zip comes with every Rune release (Baph0Mau5/rune, built by its scripts/build-runelink.sh):
rune-link/<id>/*.bin plus rune-link-manifest.json. This unpacks it into <firmware dir>/rune-link/
and adds its boards to <firmware dir>/manifest.json (entries with "firmware": "rune-link"; the
flasher offers them as a second firmware for the same chips). Rune Link boards already in the
manifest are replaced. Each file's checksum is checked against the zip's manifest first.
"""
import hashlib, json, os, shutil, sys, zipfile


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    zpath, fw = sys.argv[1], sys.argv[2]
    man_path = os.path.join(fw, "manifest.json")
    man = json.load(open(man_path))
    with zipfile.ZipFile(zpath) as z:
        rl = json.loads(z.read("rune-link-manifest.json"))
        boards = rl.get("boards") or []
        for b in boards:
            if b.get("firmware") != "rune-link" or not b.get("files"):
                sys.exit(f"{b.get('id')}: not a Rune Link entry")
            for f in b["files"]:
                p = f["path"]
                if not p.startswith("rune-link/") or ".." in p.split("/"):
                    sys.exit(f"{b['id']}: unexpected file path {p}")
                if hashlib.sha256(z.read(p)).hexdigest() != f["sha256"]:
                    sys.exit(f"{p}: checksum does not match the Rune Link manifest")
        top = os.path.join(fw, "rune-link")
        if os.path.exists(top):
            shutil.rmtree(top)
        for name in z.namelist():
            if name.startswith("rune-link/") and not name.endswith("/"):
                z.extract(name, fw)
    man["boards"] = [b for b in man["boards"] if b.get("firmware") != "rune-link"] + boards
    man["runeLink"] = rl.get("version")
    json.dump(man, open(man_path, "w"), indent=1)
    print(f"Rune Link {rl.get('version')}: {len(boards)} boards added to {man_path}")


if __name__ == "__main__":
    main()
