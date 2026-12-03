#!/usr/bin/env bash
# Maakt de release-bestanden voor de TECH L-8 bridge: compileert, berekent de md5 en schrijft manifest.json.
# Gebruik:  ./release.sh "wat is er nieuw"          -> alleen bouwen, bestanden in ./dist/
#           ./release.sh --publish "wat is er nieuw" -> daarna ook GitHub Release aanmaken (gh)
# Vooraf: GITHUB_REPO invullen (of als omgevingsvariabele meegeven), versie ophogen in tech-l8-bridge.yaml.
set -euo pipefail

GITHUB_REPO="${GITHUB_REPO:-ScriptICT/tech-l8-bridge}"
PUBLISH=0
if [[ "${1:-}" == "--publish" ]]; then PUBLISH=1; shift; fi
SUMMARY="${1:-Nieuwe versie}"

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/.." && pwd)"          # map met tech-l8-bridge.yaml
YAML="$SRC/tech-l8-bridge.yaml"
DIST="$HERE/dist"

if [[ "$GITHUB_REPO" == CHANGEME/* ]]; then echo "Zet GITHUB_REPO (gebruiker/repo)." >&2; exit 1; fi
if ! grep -q "github.com/$GITHUB_REPO/" "$YAML"; then
  echo "De update-URL in $YAML wijst niet naar $GITHUB_REPO. Pas die eerst aan." >&2; exit 1
fi

VERSION="$(sed -n '/^  project:/,/^  [a-z]/s/^ *version: *"\(.*\)"/\1/p' "$YAML" | head -1)"
[[ -n "$VERSION" ]] || { echo "Versie niet gevonden in $YAML" >&2; exit 1; }
echo "Versie: $VERSION"

LOG="$(mktemp)"
(cd "$SRC" && esphome compile tech-l8-bridge.yaml) 2>&1 | tee "$LOG"
# De buildmap kan buiten $SRC liggen (symlink/mount): haal hem uit de uitvoer van esphome.
OTA_PATH="$(sed -n 's/.*Created: \(.*firmware\.ota\.bin\).*/\1/p' "$LOG" | tail -1)"
rm -f "$LOG"
[[ -f "$OTA_PATH" ]] || { echo "firmware.ota.bin niet gevonden na compileren" >&2; exit 1; }
BUILD="$(dirname "$OTA_PATH")"

rm -rf "$DIST"; mkdir -p "$DIST"
cp "$BUILD/firmware.ota.bin"     "$DIST/tech-l8-bridge.ota.bin"
cp "$BUILD/firmware.factory.bin" "$DIST/tech-l8-bridge.factory.bin"
MD5="$(md5sum "$DIST/tech-l8-bridge.ota.bin" | cut -d' ' -f1)"

cat > "$DIST/manifest.json" <<JSON
{
  "name": "TECH L-8 Bridge",
  "version": "$VERSION",
  "home_assistant_domain": "esphome",
  "builds": [
    {
      "chipFamily": "ESP32-C3",
      "ota": {
        "path": "tech-l8-bridge.ota.bin",
        "md5": "$MD5",
        "release_url": "https://github.com/$GITHUB_REPO/releases/tag/v$VERSION",
        "summary": "$SUMMARY"
      }
    }
  ]
}
JSON

python3 -m json.tool "$DIST/manifest.json" >/dev/null && echo "manifest.json geldig"
ls -l "$DIST"

if [[ $PUBLISH -eq 1 ]]; then
  command -v gh >/dev/null || { echo "gh (GitHub CLI) niet geïnstalleerd: upload de 3 bestanden uit dist/ handmatig bij Releases op github.com/$GITHUB_REPO (tag v$VERSION)." >&2; exit 1; }
  gh release create "v$VERSION" --repo "$GITHUB_REPO" --title "v$VERSION" --notes "$SUMMARY" \
    "$DIST/manifest.json" "$DIST/tech-l8-bridge.ota.bin" "$DIST/tech-l8-bridge.factory.bin"
  echo "Release v$VERSION gepubliceerd."
else
  echo "Niet gepubliceerd. Controleer ./dist/ en draai opnieuw met --publish."
fi
