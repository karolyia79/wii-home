# Wii-Home

Pehelysúlyú, natív C++17 + Lua 5.4 okosotthon-szerver **Nintendo Wii** (`wii-linux-ngx`, 88 MB RAM) és Linux hoszt környezetre, beépített MQTT 3.1.1 brókerrel, kétnyelvű (HU/EN) WebUI-val és külön frissíthető Core + WebUI + Plugin architektúrával.

## Főbb funkciók
- **Minimális erőforrásigény:** GCC `-Os`, lemezről streamelt WebUI (`web/`) és szótárfájlok (`web/lang/*.json`), kötelező 5%-os RAM-tartalék védelem.
- **Beépített MQTT 3.1.1 bróker:** hitelesítés, retained üzenetek, élő forgalomfigyelő és tesztküldő.
- **Helyiségek és Dummy entitások:** szobánkénti Dashboard nézet, egyedi láthatóság, virtuális kapcsolók/szenzorok.
- **Többlépcsős automatizmus-motor:** `HA / KÜLÖNBEN HA` hiszterézis, `ÉS / VAGY` 2. feltétel, `óra:perc` és éjfélen átnyúló idősávok, vizuális és JSON szerkesztő.
- **Többattribútumos entitások:** teljes `weather.*`, `climate.*`, `light.*`, `cover.*`, `select.*` kártyák és vezérlés.
- **Önálló frissítés (6 óránként + kézi):** külön Core (SHA-256 + `.bak` rollback + `execv` újraindítás), külön WebUI (`web.bak` + 0 leállás), külön [wii-home-plugins](https://github.com/karolyia79/wii-home-plugins) repó.

## Fordítás (Dev Container)
```bash
# PC hoszt (x86_64)
cmake --preset host && cmake --build build-host
./build-host/wii-home

# Nintendo Wii (PowerPC32 Static)
cmake --preset wii && cmake --build build-wii
```

## Kiadás készítése (`release.json` + `dist/`)
```bash
bash tools/build_release.sh
```

## Licenc / Felhasználás
Közösségi és személyes használatra ingyenesen felhasználható forrásmegjelöléssel; jogosulatlan kereskedelmi értékesítése nem engedélyezett.
