#!/usr/bin/env python3
"""
Wii-Home release szinkronizáló és online ellenőrző (curl nélkül, tiszta Python 3).

Használat (/workspaces/wii-home mappából):
  python3 tools/prepare_and_verify_release.py --sync-local
  python3 tools/prepare_and_verify_release.py --verify-online
"""

import argparse
import hashlib
import json
import shutil
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

RAW_RELEASE_URL = "https://raw.githubusercontent.com/karolyia79/wii-home/main/release.json"
RELEASES_API_URL = "https://api.github.com/repos/karolyia79/wii-home/releases?per_page=10"
LOCAL_BIN_SRC = Path("build-host/wii-home")
RELEASE_DIR = Path("/tmp/wii-release")
RELEASE_BIN = RELEASE_DIR / "wii-home-x86_64"
RELEASE_JSON = Path("release.json")


def sha256_of(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def sync_local() -> int:
    if not RELEASE_JSON.exists():
        print("[HIBA] Nem található a release.json az aktuális mappában!", file=sys.stderr)
        return 1

    if LOCAL_BIN_SRC.exists():
        RELEASE_DIR.mkdir(parents=True, exist_ok=True)
        shutil.copy2(LOCAL_BIN_SRC, RELEASE_BIN)
        print(f"[OK] Bináris kimásolva: {LOCAL_BIN_SRC} -> {RELEASE_BIN}")
    elif not RELEASE_BIN.exists():
        print(f"[HIBA] Sem {LOCAL_BIN_SRC}, sem {RELEASE_BIN} nem létezik!", file=sys.stderr)
        return 1

    digest = sha256_of(RELEASE_BIN)
    (RELEASE_DIR / "SHA256SUMS").write_text(f"{digest}  {RELEASE_BIN}\n", encoding="utf-8")

    rel = json.loads(RELEASE_JSON.read_text(encoding="utf-8"))
    old_digest = rel.get("core", {}).get("sha256_x86_64", "")
    rel["core"]["sha256_x86_64"] = digest
    rel["webui"]["sha256"] = ""
    RELEASE_JSON.write_text(json.dumps(rel, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    print(f"[OK] Core x86_64 SHA-256: {digest}")
    if old_digest != digest:
        print(f"[INFO] A release.json sha256_x86_64 frissült (régi: {old_digest[:12]}...)")
    else:
        print("[OK] A release.json sha256_x86_64 már egyezett a binárissal.")
    print(f"[TIPP] Ezt a fájlt töltsd fel a GitHub 'core-v{rel['core']['version']}' release alá:")
    print(f"       {RELEASE_BIN}")
    return 0


def check_url(label: str, url: str) -> bool:
    req = urllib.request.Request(url, method="HEAD", headers={"User-Agent": "Wii-Home-Release-Check"})
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            size = r.headers.get("Content-Length") or "chunked"
            print(f"[OK]   {label:<6} HTTP {r.status} (size={size}) -> {url}")
            return True
    except urllib.error.HTTPError as e:
        print(f"[HIBA] {label:<6} HTTP {e.code} -> {url}")
        return False
    except Exception as e:
        print(f"[HIBA] {label:<6} {e} -> {url}")
        return False


def verify_online() -> int:
    print("== 1. Élő release.json lekérése a GitHubról ==")
    url = f"{RAW_RELEASE_URL}?t={int(time.time())}"
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "Wii-Home-Release-Check"})
        rel = json.loads(urllib.request.urlopen(req, timeout=20).read().decode("utf-8"))
    except Exception as e:
        print(f"[HIBA] Nem sikerült letölteni a release.json-t: {e}", file=sys.stderr)
        return 1

    core = rel.get("core", {})
    webui = rel.get("webui", {})
    print(f"  Core  : v{core.get('version')} | sha256_x86_64={core.get('sha256_x86_64', '')[:16]}...")
    print(f"  WebUI : v{webui.get('version')} | sha256={webui.get('sha256') or '(üres - source archive)'}")

    if RELEASE_BIN.exists():
        local_sha = sha256_of(RELEASE_BIN)
        if local_sha == core.get("sha256_x86_64"):
            print("[OK]   Helyi /tmp/wii-release/wii-home-x86_64 hash egyezik a GitHub release.json-nel.")
        else:
            print("[FIGY] A helyi bináris hash eltér a GitHub release.json-től!")
            print(f"       Helyi : {local_sha}")
            print(f"       GitHub: {core.get('sha256_x86_64')}")

    print("\n== 2. Letöltési URL-ek ellenőrzése ==")
    ok_core = check_url("CORE", core.get("url_x86_64", ""))
    ok_webui = check_url("WEBUI", webui.get("url", ""))

    print("\n== 3. GitHub Release assetek listája ==")
    try:
        req = urllib.request.Request(
            RELEASES_API_URL,
            headers={"User-Agent": "Wii-Home-Release-Check", "Accept": "application/vnd.github+json"},
        )
        releases = json.loads(urllib.request.urlopen(req, timeout=20).read().decode("utf-8"))
        for r in releases[:6]:
            assets = [a["name"] for a in r.get("assets", [])]
            print(f"  {r.get('tag_name'):<14} draft={str(r.get('draft')):<5} assets={assets}")
    except Exception as e:
        print(f"[FIGY] GitHub API nem érhető el most: {e}")

    if ok_core and ok_webui:
        print("\n[KÉSZ] Mindkét URL 200 OK! Mehet az éles online frissítés tesztje a localhost:8080 felületen.")
        return 0

    print("\n[TEENDŐ] Ha a CORE még 404, csatold a /tmp/wii-release/wii-home-x86_64 fájlt a GitHub Core release-hez!")
    return 1


def main() -> int:
    parser = argparse.ArgumentParser(description="Wii-Home release segédeszköz")
    parser.add_argument("--sync-local", action="store_true", help="Helyi bináris másolása és SHA-256 frissítése")
    parser.add_argument("--verify-online", action="store_true", help="GitHub release.json és letöltési URL-ek ellenőrzése")
    args = parser.parse_args()

    if not args.sync_local and not args.verify_online:
        parser.print_help()
        return 0

    rc = 0
    if args.sync_local:
        rc |= sync_local()
    if args.verify_online:
        rc |= verify_online()
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
