#!/bin/sh
# Headless side-by-side: the original game under Wine (inside an invisible gamescope display) vs the recompiled build (SDL offscreen).
# Nothing opens on the desktop; Wine audio is disabled; the game runs from a scratch copy (Config/logs copied, Data symlinked),
# so the real Config/options.cfg and logs are untouched. Results: shots/wine, shots/recomp, shots/cmp (+ a summary on stdout).
# Usage: tools/wine_compare.sh [workdir]      (default workdir: /tmp/viper-wine-cmp; the Wine prefix there is reused)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd); GAME="$ROOT/Viper Racing"; WK=${1:-/tmp/viper-wine-cmp}
X="$ROOT/build/xtool"; SW="$ROOT/shots/wine"; SR="$ROOT/shots/recomp"; SC="$ROOT/shots/cmp"
mkdir -p "$WK" "$SW" "$SR" "$SC"; rm -f "$SW"/* "$SR"/* "$SC"/*
[ -x "$X" ] || gcc -O2 -o "$X" "$ROOT/tools/xtool.c" -lX11 /usr/lib64/libXtst.so.6
export WINEPREFIX="$WK/wpfx" WINEDLLOVERRIDES="mscoree,mshtml=" WINEDEBUG=-all
rm -rf "$WK/game"; mkdir -p "$WK/game"
for f in "$GAME"/*; do b=$(basename "$f"); case "$b" in Config|log.log|except.log) cp -r "$f" "$WK/game/";; *) ln -s "$f" "$WK/game/$b";; esac; done
GS="gamescope --backend headless -w 1024 -h 768 -W 1024 -H 768 --"
if [ ! -d "$WINEPREFIX" ]; then
  cat > "$WK/setup.sh" <<S
#!/bin/sh
wineboot -i; wine reg add 'HKCU\\Software\\Wine\\Drivers' /v Audio /t REG_SZ /d "" /f; wine regedit "$WK/game/viper.reg"; wineserver -w
S
  chmod +x "$WK/setup.sh"; $GS "$WK/setup.sh" > "$WK/setup.log" 2>&1
fi
ln -sfn "$WK/game" "$WINEPREFIX/drive_c/Viper"
cat > "$WK/run.sh" <<S
#!/bin/sh
cd "$WINEPREFIX/drive_c/Viper"; wine 'C:\\Viper\\Viper Racing.exe' > "$WK/wine_game.log" 2>&1 &
sleep 20; $X shot $SW/menu.ppm
$X click 560 160 sleep 7000 shot $SW/quickrace.ppm
$X click 552 440 sleep 8000 shot $SW/grid.ppm
$X click 552 440 sleep 3000 click 552 440 sleep 17000 shot $SW/race_start.ppm
$X keydown Up sleep 6000 shot $SW/race_6s.ppm sleep 4000 shot $SW/race_10s.ppm keyup Up
wineserver -k
S
chmod +x "$WK/run.sh"; timeout 200 $GS "$WK/run.sh" > "$WK/run.log" 2>&1 || true
for f in "$SW"/*.ppm; do magick "$f" "${f%.ppm}.png" && rm "$f"; done
# the recompiled build, same steps by frame number (~62 fps)
VIPER_NOSOUND=1 SDL_VIDEO_DRIVER=offscreen VIPER_SCRIPT="300:shot:$SR/menu.png;320:click:560,160;560:shot:$SR/quickrace.png;580:click:552,440;890:shot:$SR/grid.png;900:click:552,440;1830:shot:$SR/race_start.png;1840:dik:C8=1;2210:shot:$SR/race_6s.png;2460:shot:$SR/race_10s.png" \
  VIPER_EXIT_AFTER=2470 timeout 300 "$ROOT/build/viper" "$WK/game" > "$WK/recomp.log" 2>&1 || true
for n in menu quickrace grid race_start race_6s race_10s; do
  [ -f "$SW/$n.png" ] && [ -f "$SR/$n.png" ] || { echo "$n: missing shot"; continue; }
  sz=$(magick identify -format "%wx%h" "$SR/$n.png"); magick "$SW/$n.png" -crop "${sz}+0+0" +repage "$SC/w_$n.png"
  tot=$(magick identify -format "%[fx:w*h]" "$SR/$n.png")
  ae=$(magick compare -metric AE -fuzz 4% "$SC/w_$n.png" "$SR/$n.png" "$SC/diff_$n.png" 2>&1 >/dev/null | cut -d' ' -f1 || true)
  printf "%-11s %10s / %s px differ (fuzz 4%%)\n" "$n" "$ae" "$tot"
done
