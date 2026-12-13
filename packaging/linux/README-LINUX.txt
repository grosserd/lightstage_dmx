LightStage 2.3 for Linux - free 3D DMX lighting visualizer & controller - kostenlos
by Grosserd
=====================================================================

ENGLISH
---------------------------------------------------------------------
Start
  Unpack the folder anywhere you can write to (e.g. your home folder) and run
      ./LightStage
  LightStage keeps its settings, autosave and log next to the program
  file, just like on Windows - so the folder must be writable.
  Optional: ./install-desktop-entry.sh adds LightStage to your app menu.

Requirements
  - 64-bit Linux (x86_64) with glibc 2.38 or newer:
    Ubuntu 24.04+, Linux Mint 22+, Debian 13+, Fedora 39+, Arch / Manjaro,
    openSUSE Tumbleweed, Pop!_OS 24.04 ...
  - OpenGL 4.3 (any current Mesa driver: Intel, AMD; NVIDIA driver 418+)
  - X11 or Wayland (Wayland runs through XWayland, which every common
    desktop has)

Optional helpers (install with your package manager)
  - zenity (GNOME / most desktops) or kdialog (KDE): file dialogs and
    questions. Without one of them, Open / Save dialogs cannot appear.
      sudo apt install zenity
  - ffmpeg: video files on screens, MP4 video export, and audio files in
    aiff / m4a / aac / wma (wav, mp3 and flac work without it).
      sudo apt install ffmpeg
  - NDI: install the NDI SDK for Linux (libndi.so.6); LightStage finds it
    on its own (or put libndi.so.6 into a "lib" folder next to the program).

USB DMX interface (Enttec DMX USB Pro and compatible)
  Appears as /dev/ttyUSB0 (no driver needed). Your user must be allowed to
  use serial ports - once, then log out and in again:
      sudo usermod -aG dialout $USER        (Arch: group "uucp")
  Art-Net and sACN work without any setup.

MIDI
  All MIDI inputs are opened through ALSA (USB controllers work directly).
  LightStage also offers its own MIDI port "LightStage In": other programs
  (Bitwig, Ardour, Reaper ...) can send to it. MIDI timecode and clock work
  as on Windows. With PipeWire / JACK, the ALSA ports appear as usual.

What is different from Windows
  - Resolume is not available for Linux: the Resolume preset export writes
    into ~/Documents/Resolume Arena/... for copying to a Windows / Mac PC.
  - The "power plan" hint in the Performance tab shows the CPU governor.
  - Hang memory dumps are not written (use the log lightstage.log).

Shows are the same files on every system - a show made on Windows opens
on Linux and the other way round.

Source code (GPL-3.0-or-later): https://github.com/grosserd/lightstage_dmx
Build on Linux: see CMakeLists.txt (cmake -S . -B build && cmake --build build)


DEUTSCH
---------------------------------------------------------------------
Start
  Den Ordner an einen Ort entpacken, an dem du schreiben darfst (z. B. in
  dein Home-Verzeichnis), und starten mit
      ./LightStage
  Einstellungen, automatische Sicherung und Log liegen wie unter Windows
  neben dem Programm - der Ordner muss also beschreibbar sein.
  Optional: ./install-desktop-entry.sh trägt LightStage ins Startmenü ein.

Voraussetzungen
  - 64-Bit-Linux (x86_64) mit glibc 2.38 oder neuer:
    Ubuntu 24.04+, Linux Mint 22+, Debian 13+, Fedora 39+, Arch / Manjaro,
    openSUSE Tumbleweed, Pop!_OS 24.04 ...
  - OpenGL 4.3 (jeder aktuelle Mesa-Treiber: Intel, AMD; NVIDIA ab 418)
  - X11 oder Wayland (Wayland läuft über XWayland, das jeder gängige
    Desktop mitbringt)

Hilfsprogramme (optional, über die Paketverwaltung)
  - zenity (GNOME / die meisten Desktops) oder kdialog (KDE): Datei-Dialoge
    und Rückfragen. Ohne eines davon erscheinen keine Öffnen-/Speichern-
    Dialoge.
      sudo apt install zenity
  - ffmpeg: Videodateien auf Leinwänden, MP4-Video-Export und Audiodateien
    in aiff / m4a / aac / wma (wav, mp3 und flac gehen auch ohne).
      sudo apt install ffmpeg
  - NDI: das NDI SDK für Linux installieren (libndi.so.6); LightStage findet
    es selbst (oder libndi.so.6 in einen Ordner "lib" neben das Programm legen).

USB-DMX-Interface (Enttec DMX USB Pro und kompatible)
  Erscheint als /dev/ttyUSB0 (kein Treiber nötig). Dein Benutzer braucht
  Zugriff auf serielle Schnittstellen - einmalig, danach ab- und anmelden:
      sudo usermod -aG dialout $USER        (Arch: Gruppe "uucp")
  Art-Net und sACN funktionieren ohne Einrichtung.

MIDI
  Alle MIDI-Eingänge werden über ALSA geöffnet (USB-Controller direkt).
  Zusätzlich gibt es einen eigenen MIDI-Port "LightStage In", an den andere
  Programme (Bitwig, Ardour, Reaper ...) senden können. MIDI-Timecode und
  MIDI-Clock funktionieren wie unter Windows.

Unterschiede zu Windows
  - Resolume gibt es nicht für Linux: der Resolume-Preset-Export schreibt
    nach ~/Dokumente/Resolume Arena/... zum Kopieren auf einen Windows-/Mac-PC.
  - Der Energieplan-Hinweis im Tab Performance zeigt den CPU-Governor.
  - Bei Hängern wird kein Speicherabbild geschrieben (siehe lightstage.log).

Show-Dateien sind auf allen Systemen gleich - eine unter Windows gebaute
Show öffnet unter Linux und umgekehrt.

Quellcode (GPL-3.0-or-later): https://github.com/grosserd/lightstage_dmx
