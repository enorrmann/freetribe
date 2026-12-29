# Runs inside the project image, builds the test firmware twice.
# /src is the repository, /out receives cpu images and the DSP boot stream.
set -e
T=$(mktemp -d)
cp -r /src/cpu /src/dsp /src/Makefile /src/test "$T"/
cd "$T"
rm -rf cpu/build dsp/build config.mk
export APP_DIR=../test/app
make -s -j8 APP=test-api MODULE=default > /out/dev.log 2>&1 &
wait $! || { tail -40 /out/dev.log; exit 1; }
make -s -j8 APP=test-api MODULE=default RELEASE=1 > /out/release.log 2>&1 || { tail -40 /out/release.log; exit 1; }
cp cpu/build/cpu.elf /out/dev.elf
cp cpu/build/release/cpu.elf /out/release.elf
cp "$(find dsp/build -name '*.ldr' | head -1)" /out/dsp.ldr
chmod a+rw /out/*
