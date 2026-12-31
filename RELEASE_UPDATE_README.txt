Wii-Home Release Csomag (Core asset + WebUI GitHub source archive)
==================================================================

HOVA CSOMAGOLD KI?
------------------
Közvetlenül a projekt gyökerébe: /workspaces/wii-home/
(A release.json felülírja a régit, a tools/ mappába pedig bekerül két segédszkript.)

TARTALOM:
---------
1. release.json
   - Core v0.5.3 -> GitHub release bináris asset (wii-home-x86_64) + SHA-256 ellenőrzés
   - WebUI v0.5.2 -> GitHub automatikus tag source archívum (webui-v0.5.2.tar.gz), SHA-256 nélkül

2. tools/prepare_and_verify_release.py
   - --sync-local    : bemásolja a build-host/wii-home binárist a /tmp/wii-release/wii-home-x86_64 helyre,
                       és szinkronizálja a SHA-256-ot a release.json-ben.
   - --verify-online : leellenőrzi a GitHubon lévő release.json-t és a két letöltési URL-t (200 OK).

3. tools/patch_updater_clean_webui.py (OPCIONÁLIS, a mostani teszthez nem kötelező!)
   - Biztonságos "tiszta csere" patch a src/updater.cpp-hez (régi árva fájlok törlése web/ frissítéskor
     és rollbackkor, csak sikeres updates/web.bak mentés után).

AJÁNLOTT LÉPÉSEK:
-----------------
1. Kicsomagolás:
   unzip -o wii-home-release-fix.zip -d /workspaces/wii-home

2. release.json feltolása GitHubra:
   cd /workspaces/wii-home
   git add release.json tools/
   git commit -m "chore(release): split WebUI source archive and Core binary asset"
   git push

3. Core bináris csatolása GitHubon (EZ AZ EGYETLEN KÉZI FELTÖLTÉS):
   GitHub -> Releases -> Wii-Home Core v0.5.3 -> Edit release ->
   csatold fel: /tmp/wii-release/wii-home-x86_64 -> Update release

4. Online ellenőrzés:
   python3 tools/prepare_and_verify_release.py --verify-online

5. Éles teszt a helyi szerveren (http://localhost:8080):
   Beállítások -> Alapbeállítások -> Frissítések keresése ->
   előbb WebUI frissítése (v0.5.2), majd Core frissítése (v0.5.3).
