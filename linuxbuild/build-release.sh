#!/usr/bin/env bash
set -e

DEFAULT_GAME_DIR="/run/media/system/bookworm/home/daily/Games/Heroic/Mirror's Edge"
GAME_DIR="${1:-$DEFAULT_GAME_DIR}"
OUT_RUN="/home/bazzite/RunnerRecompiled-Linux-x86_64-Installer.run"
OUT_APPIMAGE="/home/bazzite/RunnerRecompiled-Linux-x86_64.AppImage"
APPIMAGETOOL="/home/bazzite/git-repos/mikuflick-recomp/appimagetool"

if [[ ! -f "$GAME_DIR/linux/me_pc" ]]; then
  echo "Error: Could not find $GAME_DIR/linux/me_pc" >&2
  exit 1
fi

echo "==> Staging runtime files..."
STAGE="/tmp/me_installer_stage"
rm -rf "$STAGE" && mkdir -p "$STAGE/linux"

cat << 'LAUNCH' > "$STAGE/MirrorsEdge-Linux.sh"
#!/usr/bin/env bash
set -e
DIR="$(cd "$(dirname "${BASH_SOURCE}")" && pwd)"
cd "$DIR/linux"
export LD_LIBRARY_PATH="$DIR/linux${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export ME_PC_CPUS="${ME_PC_CPUS:-4}"
export DXVK_WSI_DRIVER="SDL2"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-x11}"
mkdir -p "$HOME/.local/share/RunnerRecompiled"
exec ./me_pc "../Binaries" "./deps" "$HOME/.local/share/RunnerRecompiled" "$@"
LAUNCH
chmod +x "$STAGE/MirrorsEdge-Linux.sh"

cp -a "$GAME_DIR/linux/me_pc" "$GAME_DIR/linux/libdxvk_d3d9.so" "$GAME_DIR/linux/libSDL2-2.0.so.0" "$GAME_DIR/linux/mirrors-edge.png" "$STAGE/linux/"
cp -a "$GAME_DIR/linux/deps" "$STAGE/linux/"

echo "==> Building $OUT_RUN..."
cat << 'INST' > "$OUT_RUN"
#!/usr/bin/env bash
set -e
TARGET=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --dir) TARGET="$2"; shift 2 ;;
    *) echo "Usage: $0 [--dir \"/path/to/Mirror's Edge\"]"; exit 1 ;;
  esac
done

notify_err() {
  echo "Error: $1" >&2
  if command -v zenity >/dev/null 2>&1; then
    zenity --error --title="RunnerRecompiled Installer" --text="$1" 2>/dev/null || true
  elif command -v kdialog >/dev/null 2>&1; then
    kdialog --error "$1" --title "RunnerRecompiled Installer" 2>/dev/null || true
  fi
  exit 1
}

if [[ -z "$TARGET" ]]; then
  for cand in \
    "$HOME/Games/Heroic/Mirror's Edge" \
    "$HOME/GOG Games/Mirror's Edge" \
    "$HOME/.local/share/Steam/steamapps/common/mirrors edge"; do
    if [[ -f "$cand/Binaries/MirrorsEdge.exe" ]]; then
      if command -v zenity >/dev/null 2>&1; then
        if zenity --question --title="RunnerRecompiled Installer" --text="Found Mirror's Edge at:\n$cand\n\nInstall here?" 2>/dev/null; then
          TARGET="$cand"
        fi
      elif command -v kdialog >/dev/null 2>&1; then
        if kdialog --yesno "Found Mirror's Edge at:\n$cand\n\nInstall here?" --title "RunnerRecompiled Installer" 2>/dev/null; then
          TARGET="$cand"
        fi
      else
        TARGET="$cand"
      fi
      break
    fi
  done
fi

if [[ -z "$TARGET" || ! -f "$TARGET/Binaries/MirrorsEdge.exe" ]]; then
  if command -v zenity >/dev/null 2>&1; then
    TARGET="$(zenity --file-selection --directory --title="Select Mirror's Edge Install Folder (containing Binaries/MirrorsEdge.exe)" 2>/dev/null || true)"
  elif command -v kdialog >/dev/null 2>&1; then
    TARGET="$(kdialog --getexistingdirectory "$HOME" --title "Select Mirror's Edge Install Folder (containing Binaries/MirrorsEdge.exe)" 2>/dev/null || true)"
  else
    read -rp "Enter path to Mirror's Edge install folder (containing Binaries/MirrorsEdge.exe): " TARGET
  fi
fi

[[ -z "$TARGET" ]] && exit 0
if [[ ! -f "$TARGET/Binaries/MirrorsEdge.exe" ]]; then
  notify_err "Could not find Binaries/MirrorsEdge.exe in:\n$TARGET"
fi

echo "Installing RunnerRecompiled native Linux runtime into: $TARGET"
ARCHIVE_LINE=$(awk '/^__ARCHIVE_BELOW__/ {print NR + 1; exit 0;}' "$0")
tail -n+"$ARCHIVE_LINE" "$0" | tar -xz -C "$TARGET"
chmod +x "$TARGET/MirrorsEdge-Linux.sh" "$TARGET/linux/me_pc"

mkdir -p "$HOME/.local/share/applications"
cat > "$HOME/.local/share/applications/mirrors-edge-recompiled.desktop" <<DESK
[Desktop Entry]
Type=Application
Name=Mirror's Edge (RunnerRecompiled)
Exec="$TARGET/MirrorsEdge-Linux.sh" -nostartupmovies
Icon=$TARGET/linux/mirrors-edge.png
Terminal=false
Categories=Game;ActionGame;
DESK

MSG="Installed RunnerRecompiled into:\n$TARGET\n\nYou can now launch Mirror's Edge from your application menu or:\n$TARGET/MirrorsEdge-Linux.sh"
echo -e "$MSG"
if command -v zenity >/dev/null 2>&1; then
  zenity --info --title="RunnerRecompiled Installer" --text="$MSG" 2>/dev/null || true
elif command -v kdialog >/dev/null 2>&1; then
  kdialog --msgbox "$MSG" --title "RunnerRecompiled Installer" 2>/dev/null || true
fi
exit 0
__ARCHIVE_BELOW__
INST

tar -cz -C "$STAGE" . >> "$OUT_RUN"
chmod +x "$OUT_RUN"

echo "==> Building $OUT_APPIMAGE..."
APPDIR="/tmp/RunnerRecompiled.AppDir"
rm -rf "$APPDIR" && mkdir -p "$APPDIR/usr/bin"
cp -a "$STAGE/linux/"* "$APPDIR/usr/bin/"
cp -a "$STAGE/linux/mirrors-edge.png" "$APPDIR/mirrors-edge.png"

cat << 'DESK' > "$APPDIR/mirrors-edge.desktop"
[Desktop Entry]
Type=Application
Name=Mirror's Edge (RunnerRecompiled)
Exec=AppRun
Icon=mirrors-edge
Terminal=false
Categories=Game;ActionGame;
DESK

cat << 'APPRUN' > "$APPDIR/AppRun"
#!/usr/bin/env bash
set -e
HERE="$(cd "$(dirname "${BASH_SOURCE}")" && pwd)"
CFG_DIR="$HOME/.local/share/RunnerRecompiled"
CFG_FILE="$CFG_DIR/game_dir.txt"
mkdir -p "$CFG_DIR"

DEFAULT_GAME_DIR="/run/media/system/bookworm/home/daily/Games/Heroic/Mirror's Edge"
GAME_DIR="${1:-$DEFAULT_GAME_DIR}"
if [[ -f "$CFG_FILE" ]]; then
  GAME_DIR="$(cat "$CFG_FILE")"
fi

if [[ -z "$GAME_DIR" || ! -f "$GAME_DIR/Binaries/MirrorsEdge.exe" ]]; then
  for cand in \
    "$HOME/Games/Heroic/Mirror's Edge" \
    "$HOME/GOG Games/Mirror's Edge" \
    "$HOME/.local/share/Steam/steamapps/common/mirrors edge" \
    "/run/media/system/bookworm/home/daily/Games/Heroic/Mirror's Edge"; do
    if [[ -f "$cand/Binaries/MirrorsEdge.exe" ]]; then GAME_DIR="$cand"; break; fi
  done
fi

if [[ -z "$GAME_DIR" || ! -f "$GAME_DIR/Binaries/MirrorsEdge.exe" ]]; then
  if command -v zenity >/dev/null 2>&1; then
    GAME_DIR="$(zenity --file-selection --directory --title="Select Mirror's Edge Install Folder (containing Binaries/MirrorsEdge.exe)" 2>/dev/null || true)"
  elif command -v kdialog >/dev/null 2>&1; then
    GAME_DIR="$(kdialog --getexistingdirectory "$HOME" --title "Select Mirror's Edge Install Folder" 2>/dev/null || true)"
  fi
fi

if [[ -z "$GAME_DIR" || ! -f "$GAME_DIR/Binaries/MirrorsEdge.exe" ]]; then
  echo "Error: Could not locate Binaries/MirrorsEdge.exe. Save the path to $CFG_FILE" >&2
  exit 1
fi

printf '%s\n' "$GAME_DIR" > "$CFG_FILE"
cd "$HERE/usr/bin"
export LD_LIBRARY_PATH="$HERE/usr/bin${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export ME_PC_CPUS="${ME_PC_CPUS:-4}"
export DXVK_WSI_DRIVER="SDL2"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-x11}"
exec ./me_pc "$GAME_DIR/Binaries" "./deps" "$CFG_DIR" -nostartupmovies "$@"
APPRUN
chmod +x "$APPDIR/AppRun"

ARCH=x86_64 "$APPIMAGETOOL" --no-appstream "$APPDIR" "$OUT_APPIMAGE"
rm -rf "$STAGE" "$APPDIR"
ls -lh "$OUT_RUN" "$OUT_APPIMAGE"
