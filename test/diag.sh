# Runs inside the project image, builds the diagnostic firmware.
set -e
T=$(mktemp -d)
cp -r /src/cpu /src/dsp /src/Makefile "$T"/
cd "$T"
rm -rf cpu/build dsp/build config.mk
make -s -j8 APP=diag MODULE=default RELEASE=${1:-1} > /out/diag.log 2>&1 || { tail -40 /out/diag.log; exit 1; }
cp "$(find cpu/build -name cpu.elf | head -1)" /out/diag.elf
make -s -C cpu launcher
cp cpu/build/launcher.bin cpu/build/menu.bin /out/
cp "$(find cpu/build -name cpu.bin | head -1)" /out/diag.bin
cp "$(find dsp/build -name '*.ldr' | head -1)" /out/diag.ldr
make -s -j8 APP=launcher MODULE=default RELEASE=${1:-1} > /out/apps.log 2>&1 || { tail -40 /out/apps.log; exit 1; }
cp "$(find cpu/build -name cpu.elf | head -1)" /out/apps.elf
cp "$(find cpu/build -name cpu.bin | head -1)" /out/apps.bin
chmod a+rw /out/*
