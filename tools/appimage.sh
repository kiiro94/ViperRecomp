#!/bin/sh
# Build dist/ViperRecomp-x86_64.AppImage (run as `make appimage`, after `make gen`).
# The program is compiled inside an Ubuntu 22.04 container (podman or docker; image from tools/appimage/Containerfile,
# with SDL3 built from source), so the AppImage runs on glibc 2.35 and newer. Packing uses appimagetool, downloaded once
# into build/ai/. Options: OPT (default -O2), JOBS (default: all cores), ENGINE (podman or docker).
set -e
cd "$(dirname "$0")/.."
ENGINE=${ENGINE:-$(command -v podman || command -v docker || true)}
[ -n "$ENGINE" ] || { echo "appimage: needs podman or docker"; exit 1; }
ls build/v*/gen_tab.c >/dev/null 2>&1 || { echo "appimage: no translations in build/; run make gen first"; exit 1; }
OPT=${OPT:--O2}; JOBS=${JOBS:-$(nproc)}
IMG=viperrecomp-appimage

"$ENGINE" build -q -t $IMG tools/appimage >/dev/null
# same user id inside, so build/ai stays owned by you (podman: keep-id; docker: --user)
case "$(basename "$ENGINE")" in
    podman) U="--userns=keep-id" ;;
    *)      U="--user $(id -u):$(id -g)" ;;
esac
# make does not track OPT: start over when it changed
mkdir -p build/ai
[ "$(cat build/ai/opt.stamp 2>/dev/null)" = "$OPT" ] || { rm -rf build/ai/*.o build/ai/v1*; echo "$OPT" > build/ai/opt.stamp; }
"$ENGINE" run --rm $U -v "$PWD":/src:Z -w /src $IMG make -j"$JOBS" OPT="$OPT" VIPER_VERSION="$(make -s print-version)" ai-bin

AD=build/ai/AppDir
rm -rf $AD; mkdir -p $AD/usr/bin $AD/usr/lib
cp build/ai/viper $AD/usr/bin/
strip $AD/usr/bin/viper 2>/dev/null || true
"$ENGINE" run --rm -v "$PWD/$AD/usr/lib":/out:Z $IMG sh -c 'cp -L /opt/sdl3/lib/libSDL3.so.0 /out/'
cat > $AD/AppRun <<'R'
#!/bin/sh
HERE=$(dirname "$(readlink -f "$0")")
exec "$HERE/usr/bin/viper" "$@"
R
chmod +x $AD/AppRun
cat > $AD/viperrecomp.desktop <<'R'
[Desktop Entry]
Type=Application
Name=Viper Racing (recompiled)
Exec=viper
Icon=viperrecomp
Categories=Game;
Terminal=false
R
# the icon comes from your copy of the game (race.bin's icon resource)
PY=${PY:-.venv/bin/python -I}
for g in "Viper Racing" viper_racing_1.1 viper_racing_1.1_community_1.2.5; do
    [ -f "$g/Data/race.bin" ] && { $PY tools/exeicon.py "$g/Data/race.bin" $AD/viperrecomp.png; break; }
done
cp $AD/viperrecomp.png $AD/.DirIcon

T=build/ai/appimagetool-x86_64.AppImage
[ -x $T ] || { curl -fsSL -o $T https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage; chmod +x $T; }
mkdir -p dist
ARCH=x86_64 $T --appimage-extract-and-run --no-appstream $AD dist/ViperRecomp-x86_64.AppImage >/dev/null 2>&1 \
    || ARCH=x86_64 $T --appimage-extract-and-run --no-appstream $AD dist/ViperRecomp-x86_64.AppImage
echo "built dist/ViperRecomp-x86_64.AppImage"
