LightStage 2.3 - source code
by Grosserd - GNU GPL v3 or later (see LICENSE.txt and COPYING.txt)
=====================================================================

Contents
  src\            LightStage source (C++17, Dear ImGui, OpenGL 4.3)
  src\platform\   compatibility layer for Linux (POSIX) and the miniaudio build unit
  src\mcp\        lightstage-mcp: MCP server (stdio) for AI programs, talks to
                  the AI / remote control API of a running LightStage
  assets\         fonts, program icon, jazz club demo model
  library\        fixture library (Open Fixture Library data + generic fixtures)
  third_party\    Dear ImGui 1.91.9 (docking branch), GLFW 3.4, GLEW 2.1.0,
                  ufbx, cgltf, stb, miniaudio (Linux), Ableton Link (with
                  standalone asio)
  tools\i18n\     helper scripts for the translation table (Python)
  packaging\linux\  Linux package script, README and desktop entry
  build.bat       build script (Windows, quick)
  CMakeLists.txt  CMake build (Windows and Linux)

Build (Windows 10/11, 64-bit)
  1. Install Visual Studio 2022 or the "Build Tools for Visual Studio 2022"
     with the workload "Desktop development with C++" (Windows SDK
     10.0.19041 or newer - the patch plan import uses the Windows text
     recognition through C++/WinRT).
  2. Run build.bat (double click or from a command prompt).
  3. Result: LightStage.exe and lightstage-mcp.exe in this folder.
     LightStage.exe needs the folders library and assets next to it.

Build (Linux, e.g. Ubuntu 24.04)
  sudo apt install build-essential cmake libasound2-dev libgl-dev libx11-dev
       libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
  Result: build/LightStage/LightStage with assets and library next to it.
  (On Linux the patch plan import from photos works with Claude only.)

Self test
  LightStage.exe --selftest   runs the built-in tests (writes selftest.log
  and some test images into the program folder). A few tests use optional
  sample files and only print a note when they are missing.

Languages: the German interface texts in the code are the keys; the English
translations live in src\i18n_table.inc (LS_TR( "de", "en" ) lines; since 2.0
edited directly - tools\i18n holds the scripts that generated the first table). Wrap literal UI texts with L("..."), runtime
texts with Ls(text). Do not call L() in global or static initializers.
Code comments are English.
