#!/usr/bin/env bash
# Packs this machine's working toolchain into one zip for CIDE Dev Setup:
#   haxe/      Haxe (from HAXEPATH), without its global lib folder
#   neko/      Neko (next to Haxe)
#   .haxelib/  this project's .haxelib, without git history, build leftovers or unused libs
#   sdk.json   what's inside
# Run from Git Bash after a CIDEditor build that works:
#   bash bundle/make-bundle.sh
# The source folder is ../../CIDEditor-Source next to CIDEditor_Development, or CIDE_SOURCE.
set -euo pipefail

HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT="$HERE/out"
cd "$(cygpath -u "${CIDE_SOURCE:-$HERE/../../CIDEditor-Source}")"
[ -f project.xml ] || { echo "no CIDEditor source in $PWD - set CIDE_SOURCE"; exit 1; }
NAME=cide-sdk-windows
HAXEDIR=$(cygpath -u "${HAXEPATH:-C:/HaxeToolkit/haxe}")
NEKODIR=$(cygpath -u "${NEKOPATH:-$(dirname "$HAXEDIR")/neko}")
TAR=/c/Windows/System32/tar.exe   # bsdtar: writes real zips

[ -f "$HAXEDIR/haxe.exe" ] || { echo "no haxe.exe in $HAXEDIR"; exit 1; }
[ -f "$NEKODIR/neko.exe" ] || { echo "no neko.exe in $NEKODIR"; exit 1; }
[ -f .haxelib/lime/git/ndll/Windows64/lime.ndll ] || { echo "lime.ndll isn't built - build CIDEditor first"; exit 1; }

mkdir -p "$OUT"
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

HAXEVER=$("$HAXEDIR/haxe.exe" -version 2>&1)
NEKOVER=$("$NEKODIR/neko.exe" -version 2>&1 | tr -d '\r')
LIBSUM=$(sha256sum building/libs.xml | cut -d' ' -f1)
{
	echo "{"
	echo "  \"name\": \"$NAME\","
	echo "  \"made\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
	echo "  \"haxe\": \"$HAXEVER\","
	echo "  \"neko\": \"$NEKOVER\","
	echo "  \"libsXmlSha256\": \"$LIBSUM\","
	echo "  \"libs\": {"
	first=1
	for d in .haxelib/*/; do
		lib=$(basename "$d")
		case $lib in haxeui-core|haxeui-openfl) continue;; esac
		cur=$(cat "$d/.current" 2>/dev/null || echo "?")
		if [ "$cur" = git ] && [ -d "$d/git/.git" ]; then cur="git $(git -C "$d/git" rev-parse HEAD)"; fi
		[ $first = 1 ] || echo ","
		printf '    "%s": "%s"' "$lib" "$cur"
		first=0
	done
	echo
	echo "  }"
	echo "}"
} > "$STAGE/sdk.json"
cp "$STAGE/sdk.json" "$OUT/sdk.json"

echo "packing (a few minutes)..."
rm -f "$OUT/$NAME.zip"
"$TAR" -a -c -f "$(cygpath -w "$OUT/$NAME.zip")" \
	--exclude '.git' --exclude '.git/*' \
	--exclude '.haxelib/haxeui-core' --exclude '.haxelib/haxeui-openfl' \
	--exclude '.haxelib/lime/git/project/lib' --exclude '.haxelib/lime/git/project/obj' \
	--exclude 'haxe/lib' --exclude 'haxe/lime' --exclude 'haxe/cide.bat' --exclude 'haxe/lime.exe' \
	-C "$(cygpath -w "$STAGE")" sdk.json \
	-C "$(cygpath -w "$PWD")" .haxelib \
	-C "$(cygpath -w "$(dirname "$HAXEDIR")")" "$(basename "$HAXEDIR")" \
	-C "$(cygpath -w "$(dirname "$NEKODIR")")" "$(basename "$NEKODIR")"

sha256sum "$OUT/$NAME.zip" | cut -d' ' -f1 > "$OUT/$NAME.zip.sha256"
ls -la "$OUT/$NAME.zip"
echo "sha256 $(cat "$OUT/$NAME.zip.sha256")"
