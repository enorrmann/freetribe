# Runs inside the project image. Same test program with the original FreeRTOS,
# which is in /freertos, instead of our scheduler.
set -e
T=$(mktemp -d)
cp -r /src/cpu /src/dsp /src/Makefile /src/test "$T"/
cd "$T"
rm -rf cpu/build dsp/build config.mk
K=cpu/src/kernel/rtos
mv $K/rtos_port.S rtos_port.S
rm -rf $K
mkdir $K
cp rtos_port.S /freertos/*.c /freertos/include/*.h $K/
cp test/reference/*.c test/reference/*.h $K/
sed -i 's/g_rtos_current/pxCurrentTCB/' $K/rtos_port.S

# Writes what fits now, and not what fitted before waiting.
sed -i 's/if( xSpace == ( size_t ) 0 )/if( 1 )/' $K/stream_buffer.c

export APP_DIR=../test/app
make -s -j8 APP=test-api MODULE=default > /out/reference.log 2>&1 || { tail -40 /out/reference.log; exit 1; }
make -s -j8 APP=test-api MODULE=default RELEASE=1 >> /out/reference.log 2>&1 || { tail -40 /out/reference.log; exit 1; }
cp cpu/build/cpu.elf /out/reference.elf
cp cpu/build/release/cpu.elf /out/reference_release.elf
chmod a+rw /out/reference*
