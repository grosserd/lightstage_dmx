#!/bin/sh
# Adds LightStage to the application menu (for this user) and opens .lightstage files with it.
# Fügt LightStage ins Startmenü ein (für diesen Benutzer) und öffnet .lightstage-Dateien damit.
DIR="$(cd "$(dirname "$0")" && pwd)"
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
MIME="${XDG_DATA_HOME:-$HOME/.local/share}/mime/packages"
mkdir -p "$APPS" "$MIME"
cat > "$APPS/grosserd-lightstage.desktop" <<EOD
[Desktop Entry]
Type=Application
Name=LightStage
GenericName=3D DMX lighting visualizer
Comment=Free 3D DMX lighting visualizer and controller
Exec="$DIR/LightStage" %f
Path=$DIR
Icon=$DIR/assets/icon.png
Terminal=false
Categories=AudioVideo;Graphics;3DGraphics;
MimeType=application/x-lightstage;
EOD
cat > "$MIME/grosserd-lightstage.xml" <<EOD
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="application/x-lightstage">
    <comment>LightStage show</comment>
    <glob pattern="*.lightstage"/>
  </mime-type>
</mime-info>
EOD
command -v update-mime-database >/dev/null && update-mime-database "${XDG_DATA_HOME:-$HOME/.local/share}/mime" >/dev/null 2>&1
command -v update-desktop-database >/dev/null && update-desktop-database "$APPS" >/dev/null 2>&1
echo "LightStage: menu entry created / Startmenü-Eintrag angelegt ($APPS/grosserd-lightstage.desktop)"
echo "Move the folder? Run this script again. / Ordner verschoben? Skript erneut ausführen."
