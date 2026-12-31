#!/usr/bin/env python3
"""
Opcionális, biztonságos patch a src/updater.cpp-hez:
- WebUI frissítéskor csak sikeres web.bak mentés után üríti ki a web/ tartalmát,
  így nem maradnak bent régi/árva fájlok (sikertelen másolásnál visszatölti a mentést).
- WebUI rollbackkor ugyanígy tisztán állítja vissza a web/ mappát a web.bak-ból.

Használat (/workspaces/wii-home mappából):
  python3 tools/patch_updater_clean_webui.py --dry-run
  python3 tools/patch_updater_clean_webui.py
"""

import argparse
import shutil
import sys
from pathlib import Path

OLD_APPLY = """    // Jelenlegi web/ mentese -> updates/web.bak
    if (fs::exists("web", ec)) {
        fs::remove_all("updates/web.bak", ec);
        fs::create_directories("updates/web.bak", ec);
        fs::copy("web", "updates/web.bak",
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    }

    // Uj WebUI fajlok masolasa a web/ mappaba (0 leallas!)
    fs::create_directories("web", ec);
    fs::copy(web_root, "web",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        err_out = "Hiba a web/ fájlok másolásakor: " + ec.message();
        return false;
    }"""

NEW_APPLY = """    // Jelenlegi web/ mentese -> updates/web.bak
    bool backup_ok = false;
    if (fs::exists("web", ec)) {
        fs::remove_all("updates/web.bak", ec);
        ec.clear();
        fs::create_directories("updates/web.bak", ec);
        if (!ec) {
            fs::copy("web", "updates/web.bak",
                     fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            backup_ok = (!ec && fs::exists("updates/web.bak/index.html", ec));
        }
        if (!backup_ok) {
            err_out = "Nem sikerült biztonsági mentést készíteni a web/ mappáról: " + ec.message();
            return false;
        }
        // Regi/arva fajlok torlese a web/ belsejebol csak sikeres backup utan
        for (const auto& entry : fs::directory_iterator("web", ec)) {
            std::error_code dec;
            fs::remove_all(entry.path(), dec);
        }
        ec.clear();
    }

    // Uj WebUI fajlok masolasa a web/ mappaba (0 leallas!)
    fs::create_directories("web", ec);
    ec.clear();
    fs::copy(web_root, "web",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::string copy_err = ec.message();
        if (backup_ok) {
            std::error_code rec;
            fs::create_directories("web", rec);
            fs::copy("updates/web.bak", "web",
                     fs::copy_options::recursive | fs::copy_options::overwrite_existing, rec);
        }
        err_out = "Hiba a web/ fájlok másolásakor: " + copy_err;
        return false;
    }"""

OLD_ROLLBACK = """    std::error_code ec;
    if (!has_webui_backup()) {
        err_out = "Nem található mentett előző WebUI verzió (updates/web.bak).";
        return false;
    }
    fs::copy("updates/web.bak", "web",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);"""

NEW_ROLLBACK = """    std::error_code ec;
    if (!has_webui_backup()) {
        err_out = "Nem található mentett előző WebUI verzió (updates/web.bak).";
        return false;
    }
    if (fs::exists("web", ec)) {
        for (const auto& entry : fs::directory_iterator("web", ec)) {
            std::error_code dec;
            fs::remove_all(entry.path(), dec);
        }
        ec.clear();
    }
    fs::create_directories("web", ec);
    ec.clear();
    fs::copy("updates/web.bak", "web",
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);"""


def main() -> int:
    parser = argparse.ArgumentParser(description="Clean WebUI swap patch a src/updater.cpp-hez")
    parser.add_argument("--file", default="src/updater.cpp", help="A módosítandó C++ fájl útvonala")
    parser.add_argument("--dry-run", action="store_true", help="Csak ellenőriz, nem írja felül a fájlt")
    args = parser.parse_args()

    target = Path(args.file)
    if not target.exists():
        print(f"[HIBA] Nem található a fájl: {target}", file=sys.stderr)
        return 1

    text = target.read_text(encoding="utf-8")

    if "Regi/arva fajlok torlese a web/ belsejebol" in text:
        print("[OK] A patch már korábban alkalmazva lett a src/updater.cpp fájlra.")
        return 0

    missing = []
    if OLD_APPLY not in text:
        missing.append("apply_webui_file blokk")
    if OLD_ROLLBACK not in text:
        missing.append("rollback_webui blokk")

    if missing:
        print(f"[HIBA] Nem egyezik pontosan a forrás: {', '.join(missing)}.", file=sys.stderr)
        print("A fájlt nem módosítottam.", file=sys.stderr)
        return 2

    patched = text.replace(OLD_APPLY, NEW_APPLY, 1).replace(OLD_ROLLBACK, NEW_ROLLBACK, 1)

    if args.dry_run:
        print("[DRY-RUN OK] Mindkét blokk pontosan megtalálva, a patch tisztán alkalmazható.")
        return 0

    backup = target.with_suffix(".cpp.bak")
    shutil.copy2(target, backup)
    target.write_text(patched, encoding="utf-8")
    print(f"[OK] Patch alkalmazva: {target} (mentés: {backup})")
    print("Ha ezt bele akarod fordítani a Core-ba, utána futtasd:")
    print("  cmake --build build-host -j$(nproc)")
    print("  python3 tools/prepare_and_verify_release.py --sync-local")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
