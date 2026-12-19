@echo off
REM build_msvc.bat -- build boards.exe with MSVC (x64).
REM Requires VS 2019 16.8+ (for /std:c11). Run from a "x64 Native Tools
REM Command Prompt for VS" in the project directory.
REM
REM Notes:
REM  - Quad-Bitboards (NEON) is compiled out on non-ARM64 targets
REM    (board_qbb.c is entirely guarded by #if defined(__aarch64__)).
REM  - __popcnt64 requires a CPU with POPCNT (any x64 CPU since ~2008).
REM  - Bit reverse uses the portable SWAR path (MSVC has no builtin).
cl /nologo /O2 /std:c11 /W3 /I. ^
  main.c common.c search.c ^
  board_8x8.c board_0x88.c board_10x12.c board_15x15.c ^
  board_plist.c board_pset.c board_magic.c board_kinder.c ^
  board_rotated.c board_rotpure.c board_oline.c board_16x16.c ^
  board_kogge.c board_dumb7.c board_rotidx.c board_classical.c ^
  board_hyper.c board_qbb.c ^
  /Fe:boards.exe
