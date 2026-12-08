@echo off
D:\mingw64\bin\windres.exe resource.rc -o resource.o
D:\mingw64\bin\g++.exe images.cpp resource.o -o images.exe -Os -ffunction-sections -fdata-sections -Wl,--gc-sections -static-libgcc -static-libstdc++ -static -mwindows -ld2d1 -ldwrite -lwindowscodecs -lole32 -lshell32 -DUNICODE -D_UNICODE
D:\mingw64\bin\strip.exe --strip-all images.exe
del resource.o