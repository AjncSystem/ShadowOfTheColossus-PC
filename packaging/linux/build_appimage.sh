#!/usr/bin/env bash
# Builds dist/SotC-PC-<version>-linux-x86_64.AppImage from the current Linux build.
#   bash packaging/linux/build_ffmpeg.sh   (once: minimal FFmpeg, see that script)
#   ./build.sh
#   bash packaging/linux/build_appimage.sh
# The AppImage carries the loader, the GPU library, the preparation scripts, the launcher with
# this machine's Python and Tcl/Tk (so the host needs neither) and every library they use except
# the base system every desktop has (glibc, the Vulkan loader, fontconfig and
# freetype, which read the host's own font setup, and the libraries of the host's graphics driver
# and sound server: Wayland, X11/xcb, libdrm, gbm, expat, zlib, zstd, PipeWire, ALSA). The build
# compiler's libstdc++ and libgcc_s come along in lib/compat-*, used only where the host's are
# older (AppRun). It never contains game or Sony files: the
# user points it at their own dump and sound modules on first start (packaging/linux/AppRun).
# Tools: patchelf, python3 with Tk (apt install python3-tk, dnf install python3-tkinter), and
# appimagetool (APPIMAGETOOL=path, else downloaded into out/tools).
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
[[ -f out/bb-probe && -f out/gpu/libbbgpu.so ]] || { echo 'Build first: ./build.sh' >&2; exit 1; }
command -v patchelf >/dev/null || { echo 'Need patchelf (dnf/apt install patchelf).' >&2; exit 1; }
python3 -c 'import tkinter, PIL.ImageTk' 2>/dev/null ||
    { echo 'Need python3 with Tk and Pillow for the launcher (apt install python3-tk python3-pil python3-pil.imagetk,' \
           'dnf install python3-tkinter python3-pillow-tk).' >&2; exit 1; }
version=$(sed -n 's/^## \([0-9][0-9.]*\).*/\1/p' CHANGELOG.md | head -1)
output=dist/SotC-PC-${version:-dev}-linux-x86_64.AppImage

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
appdir=$work/AppDir
app=$appdir/usr/share/sotc-pc
mkdir -p "$app/bin/gpu" "$app/lib"
install -m755 packaging/linux/AppRun "$appdir/AppRun"
install -m644 sotc.py LICENSE CHANGELOG.md "$app/"
cp -r scripts "$app/"
find "$app/scripts" -name __pycache__ -prune -exec rm -rf {} +
mkdir -p "$app/launcher"
install -m644 launcher/sotc_*.py launcher/sotc.png launcher/window_icon.png "$app/launcher/"
cp -r launcher/assets "$app/launcher/"
if [[ -n ${SOTC_UPDATE_REPO:-} ]]; then
    printf '%s\n' "$SOTC_UPDATE_REPO" > "$app/launcher/update_repo.txt"
fi
install -m755 out/bb-probe out/bb-gpu-capabilities "$app/bin/"
install -m755 out/gpu/libbbgpu.so "$app/bin/gpu/"
strip --strip-debug "$app/bin/bb-probe" "$app/bin/bb-gpu-capabilities" "$app/bin/gpu/libbbgpu.so"

# The launcher's Python: this machine's interpreter with its standard library (compiled modules
# kept valid by cp -a) and Tcl/Tk. It finds the library next to itself (lib/python3.X).
read -r py_exe py_stdlib py_dynload py_platlib tcl_dir tk_version < <(python3 -c '
import os, sys, sysconfig, tkinter, _tkinter
print(os.path.realpath(sys.executable), sysconfig.get_path("stdlib"), os.path.dirname(_tkinter.__file__),
      sys.platlibdir, tkinter.Tcl().eval("info library"), tkinter.TkVersion)')
python=$app/python
stdlib=$python/$py_platlib/$(basename "$py_stdlib")
mkdir -p "$python/bin" "$python/$py_platlib"
install -m755 "$py_exe" "$python/bin/python3"
cp -a "$py_stdlib" "$stdlib"
[[ -d $stdlib/lib-dynload ]] || cp -a "$py_dynload" "$stdlib/lib-dynload"
# Not used by the launcher or sotc.py: tests, IDLE, pip bootstrap, the static build configuration,
# the terminal modules (they pull curses and readline) and the dbm databases.
rm -rf "$stdlib"/{test,idlelib,turtledemo,ensurepip,site-packages,dist-packages} "$stdlib"/config-*
rm -f "$stdlib"/lib-dynload/{_test,xxlimited,_xxtestfuzz,_ctypes_test,_curses,readline,_dbm,_gdbm}*
# Links out of the tree (Debian's sitecustomize.py -> /etc/python3.X) would load the host's files.
find "$stdlib" -type l -lname '/*' -delete
# Tcl/Tk's own scripts (init.tcl, tk.tcl): AppRun points TCL_LIBRARY/TK_LIBRARY at these copies.
tk_dir=$(dirname "$tcl_dir")/tk$tk_version
[[ -f $tcl_dir/init.tcl && -f $tk_dir/tk.tcl ]] || { echo "Tcl/Tk scripts not found in $tcl_dir, $tk_dir" >&2; exit 1; }
cp -a "$tcl_dir" "$python/tcl"
cp -a "$tk_dir" "$python/tk"
# Pillow with ImageTk: the launcher's theme draws its rounded images with it. Debian's site.py looks
# for it in lib/python3/dist-packages next to the standard library.
pil_dir=$(python3 -c 'import os, PIL; print(os.path.dirname(PIL.__file__))')
pil=$python/lib/python3/dist-packages/PIL
mkdir -p "$(dirname "$pil")"
cp -a "$pil_dir" "$pil"

# Every library the given binaries load, except the base system, the port's own GPU library and
# what loads the host's own plugins or is loaded by them into the same process: the Vulkan
# driver's libraries, PipeWire (its modules) and ALSA (its plugins). A bundled copy of another
# version shadows the host's: Arch's Mesa 26.2 RADV needs wl_fixes_interface from libwayland 1.24
# (the window then reports no VK_KHR_surface), and Debian's libpipewire 1.4 crashed in Ubuntu
# 24.04's 1.0 client-node module when SDL opened the audio.
host='^(linux-vdso|ld-linux-x86-64|libc|libm|libdl|librt|libpthread|libresolv|libstdc\+\+|libgcc_s|libvulkan|libfontconfig|libfreetype)\.so'
driver='^(libdrm|libgbm|libwayland-[a-z]+|libxcb|libX11|libX11-xcb|libxshmfence|libexpat|libz|libzstd|libpipewire-[0-9.]+|libasound)\.so'
bundle() {
    while read -r name path; do
        [[ $name =~ $host || $name =~ $driver || $path == */out/gpu/* ]] && continue
        cp -L "$path" "$app/lib/$name"
    done < <(ldd "$@" | awk '$2 == "=>" && $3 ~ /^\// {print $1, $3}' | sort -u)
}
bundle out/bb-probe out/bb-gpu-capabilities out/gpu/libbbgpu.so
count=$(find "$app/lib" -type f | wc -l)
if (( count > 25 )); then
    echo "Warning: $count bundled libraries; the system FFmpeg pulls in many. For a small, portable" >&2
    echo "AppImage build the minimal one: bash packaging/linux/build_ffmpeg.sh, rm -rf out/gpu, ./build.sh" >&2
fi
bundle "$python/bin/python3" "$stdlib"/lib-dynload/*.so "$pil"/*.so
count=$(find "$app/lib" -type f | wc -l)
strip --strip-unneeded "$app"/lib/*
patchelf --set-rpath '$ORIGIN/gpu:$ORIGIN/../lib' "$app/bin/bb-probe"
patchelf --set-rpath '$ORIGIN/../lib' "$app/bin/bb-gpu-capabilities"
patchelf --set-rpath '$ORIGIN/../../lib' "$app/bin/gpu/libbbgpu.so"
patchelf --set-rpath '$ORIGIN/../../lib' "$python/bin/python3"
for module in "$stdlib"/lib-dynload/*.so; do patchelf --set-rpath '$ORIGIN/../../../../lib' "$module"; done
for module in "$pil"/*.so; do patchelf --set-rpath '$ORIGIN/../../../../../lib' "$module"; done
for library in "$app"/lib/*; do patchelf --set-rpath '$ORIGIN' "$library"; done
# The build compiler's libstdc++ and libgcc_s (GCC 14 on the CI runner), each in a folder of its
# own outside the rpath. AppRun puts a folder first in LD_LIBRARY_PATH only when the host's copy is
# older (Ubuntu 22.04, Debian 12, an older SteamOS); a newer host copy always wins, since the
# host's Vulkan driver and Mesa, loaded into the same process, may need it. After the loops above:
# they would try to strip and patch these folders.
compat() {  # $1 = soname, $2 = folder under lib/
    local path
    path=$(ldd out/bb-probe out/gpu/libbbgpu.so | awk -v n="$1" '$1 == n && $3 ~ /^\// {print $3; exit}')
    [[ -n $path ]] || { echo "$1: not found by ldd" >&2; exit 1; }
    mkdir -p "$app/lib/$2"
    cp -L "$path" "$app/lib/$2/$1"
    strip --strip-unneeded "$app/lib/$2/$1"
}
compat libstdc++.so.6 compat-libstdc++
compat libgcc_s.so.1 compat-libgcc_s
# What the host needs, measured: the newest glibc and libstdc++ symbol versions the packaged
# binaries use (the compat copies themselves left out).
needs() {
    find "$app" -type f \( -name '*.so*' -o -perm -u+x \) -not -path '*/compat-*' \
        -exec objdump -p {} + 2>/dev/null | grep -oE "$1" | sort -uV | tail -1 || true
}
echo "Host needs $(needs 'GLIBC_2\.[0-9]+') or newer; C++ runtime $(needs 'GLIBCXX_3\.4\.[0-9]+')" \
     "(bundled: $(grep -aoE 'GLIBCXX_3\.4\.[0-9]+' "$app/lib/compat-libstdc++/libstdc++.so.6" | sort -uV | tail -1))"

install -m644 launcher/sotc.png "$appdir/sotc-pc.png"
cat > "$appdir/sotc-pc.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Shadow of the Colossus PC
Comment=Native Linux port of the PS4 Shadow of the Colossus (your own game dump required)
Exec=AppRun
Icon=sotc-pc
Categories=Game;
Terminal=false
EOF

# Sony firmware never goes into the package (same rule as packaging/windows/package_sotc.sh).
if find "$appdir" -iname '*.sprx' -o -iname '*.prx' | grep -q .; then
    echo 'Refusing to package .sprx/.prx files.' >&2; exit 1
fi

tool=${APPIMAGETOOL:-}
if [[ -z $tool ]]; then
    tool=out/tools/appimagetool
    if [[ ! -x $tool ]]; then
        mkdir -p out/tools
        curl -fsSL -o "$tool" https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage
        chmod +x "$tool"
    fi
fi
mkdir -p dist
if [[ ${SOTC_BUILD_TARBALL:-1} != 0 ]]; then
    tar_output=dist/SotC-PC-${version:-dev}-linux-x86_64.tar.gz
    tar_stage=$work/tar-stage/SotC-PC
    mkdir -p "$tar_stage"
    cp -a "$appdir"/. "$tar_stage"/
    ln -sf AppRun "$tar_stage/SotC-PC"
    tar -C "$work/tar-stage" -czf "$tar_output" SotC-PC
    echo "Built $tar_output ($(du -h "$tar_output" | cut -f1))"
fi
# APPIMAGE_EXTRACT_AND_RUN: appimagetool itself runs without FUSE (containers, CI).
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 "$tool" --no-appstream "$appdir" "$output" >/dev/null
echo "Built $output ($count bundled libraries, $(du -h "$output" | cut -f1))"
