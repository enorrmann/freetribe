# Runs inside the project image. DSP code in the Blackfin simulator.
set -e
export PATH=$PATH:/opt/uClinux/bfin-elf/bin
K=/src/dsp/src/kernel
for O in -Og -O2; do
    [ $O = -Og ] && O=-O1
    bfin-elf-gcc -mcpu=bf532 -msim -std=gnu99 $O -I$K/service -I$K/peripheral \
        -I$K/system -I/src/cpu/src/common /src/test/dsp/audio_link.c -o /tmp/t.elf
    bfin-elf-run /tmp/t.elf
done
