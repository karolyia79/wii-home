#!/usr/bin/env bash
set -euo pipefail

# Wii-Home release csomagolo (Dev Containerbol futtatva: bash tools/build_release.sh)
# Automatikusan leforditja a host (x86_64) es ha elerheto, a Wii (ppc) binarist,
# becsomagolja a web/ mappat (wii-home-webui.tar.gz), kiszamolja az SHA-256-okat,
# es frissiti a gyokerben levo release.json fajlt.

REPO_OWNER="${REPO_OWNER:-karolyia79}"
REPO_NAME="${REPO_NAME:-wii-home}"
CORE_NOTES="${CORE_NOTES:-Wii-Home Core release}"
WEBUI_NOTES="${WEBUI_NOTES:-Wii-Home WebUI release}"

CORE_VER=$(sed -n 's/.*CORE_VERSION *= *"\([^"]*\)".*/\1/p' src/updater.hpp | head -n1)
WEBUI_VER=$(tr -d '\r\n ' < web/version.txt)

if [[ -z "$CORE_VER" || -z "$WEBUI_VER" ]]; then
  echo "[HIBA] Nem sikerult kiolvasni a Core ($CORE_VER) vagy WebUI ($WEBUI_VER) verziot!"
  exit 1
fi

echo "==> Core verzio:  v${CORE_VER}"
echo "==> WebUI verzio: v${WEBUI_VER}"

mkdir -p dist

# 1. Host (x86_64) build
echo "==> [1/4] Host (x86_64) forditas..."
cmake --preset host
cmake --build build-host
cp build-host/wii-home dist/wii-home-x86_64
strip dist/wii-home-x86_64 || true
SHA_X64=$(sha256sum dist/wii-home-x86_64 | awk '{print $1}')
echo "    dist/wii-home-x86_64  SHA256=${SHA_X64}"

# 2. Wii (PowerPC32 Static) build (ha a preset letezik)
SHA_PPC=""
if grep -q '"wii"' CMakePresets.json 2>/dev/null; then
  echo "==> [2/4] Wii (PowerPC32 Static) cross-compile..."
  if cmake --preset wii && cmake --build build-wii; then
    cp build-wii/wii-home dist/wii-home-ppc
    powerpc-linux-gnu-strip dist/wii-home-ppc 2>/dev/null || true
    SHA_PPC=$(sha256sum dist/wii-home-ppc | awk '{print $1}')
    echo "    dist/wii-home-ppc     SHA256=${SHA_PPC}"
  else
    echo "[FIGYELEM] A Wii PPC32 build nem futott le, sha256_ppc uresen marad."
  fi
else
  echo "==> [2/4] 'wii' preset nem talalhato, kihagyva."
fi

# 3. WebUI csomag (wii-home-webui.tar.gz)
echo "==> [3/4] WebUI csomagolasa (dist/wii-home-webui.tar.gz)..."
tar -czf dist/wii-home-webui.tar.gz -C web .
SHA_WEB=$(sha256sum dist/wii-home-webui.tar.gz | awk '{print $1}')
echo "    dist/wii-home-webui.tar.gz  SHA256=${SHA_WEB}"

# 4. release.json generalasa
echo "==> [4/4] release.json frissitese..."
cat > release.json <<EOF
{
  "core": {
    "version": "${CORE_VER}",
    "notes": "${CORE_NOTES}",
    "url_ppc": "https://github.com/${REPO_OWNER}/${REPO_NAME}/releases/download/core-v${CORE_VER}/wii-home-ppc",
    "sha256_ppc": "${SHA_PPC}",
    "url_x86_64": "https://github.com/${REPO_OWNER}/${REPO_NAME}/releases/download/core-v${CORE_VER}/wii-home-x86_64",
    "sha256_x86_64": "${SHA_X64}"
  },
  "webui": {
    "version": "${WEBUI_VER}",
    "notes": "${WEBUI_NOTES}",
    "url": "https://github.com/${REPO_OWNER}/${REPO_NAME}/releases/download/webui-v${WEBUI_VER}/wii-home-webui.tar.gz",
    "sha256": "${SHA_WEB}"
  }
}
EOF

echo ""
echo "Kesz! A feltoltendo GitHub Release fajlok a dist/ mappaban vannak:"
ls -lh dist/
echo ""
echo "Release tagek:"
echo "  Core:  core-v${CORE_VER}  -> toltsd fel: dist/wii-home-x86_64 (es dist/wii-home-ppc)"
echo "  WebUI: webui-v${WEBUI_VER} -> toltsd fel: dist/wii-home-webui.tar.gz"
