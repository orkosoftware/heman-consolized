#!/bin/sh
# Builds the release icon from the game's own art (He-Man raising the sword, from the player's
# copy of the game data). Game art: the result goes into release builds only, never into the repository.
# Usage: make_icon.sh <game data folder> <out.ico> [preview.png]
set -e
DATA="$1"; OUT="$2"; PREVIEW="$3"
SRC="$DATA/screen-xlarge/textures/mu_cutscene/HemanTop.png"
TMP="$(dirname "$OUT")/_icon_tmp"; mkdir -p "$TMP"
# rounded square with an Eternia dusk sky, He-Man in front
magick -size 512x512 gradient:"#6a3fb5"-"#f39a3c" "$TMP/sky.png"
magick -size 512x512 xc:none -fill white -draw "roundrectangle 8,8 503,503 96,96" "$TMP/mask.png"
magick "$SRC" -crop 284x470+0+0 +repage -resize x640 "$TMP/hero.png"
magick "$TMP/hero.png" -alpha extract -blur 0x10 -background black -alpha shape \
       -channel A -evaluate multiply 0.6 +channel "$TMP/glow.png"
magick "$TMP/sky.png" \( "$TMP/glow.png" -fill "#fff4c0" -colorize 100 \) -gravity south -geometry +30+4 -composite \
       "$TMP/hero.png" -gravity south -geometry +30+0 -composite \
       "$TMP/mask.png" -compose DstIn -composite \
       \( +clone -alpha extract -morphology EdgeIn Disk:6 -background "#2a1440" -alpha shape \) -compose over -composite \
       "$TMP/icon512.png"
magick "$TMP/icon512.png" -define icon:auto-resize=256,128,64,48,32,24,16 "$OUT"
[ -n "$PREVIEW" ] && cp "$TMP/icon512.png" "$PREVIEW"
rm -rf "$TMP"
echo "wrote $OUT"
