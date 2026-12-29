# Tests that need no hardware. Firmware is built in the project image and runs
# on the emulator in emu/, which needs the Python package unicorn.

IMAGE ?= bangcorrupt/freetribe:latest
PYTHON ?= python3
OUT := $(CURDIR)/build

.PHONY: all build run dsp diag reference clean

all: run dsp

build:
	mkdir -p $(OUT)
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro -v "$(OUT)":/out --entrypoint bash $(IMAGE) /src/test/build.sh

run: build
	PYTHON=$(PYTHON) bash $(CURDIR)/run.sh

dsp:
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro --entrypoint bash $(IMAGE) /src/test/dsp.sh

# Same programs with the original FreeRTOS, to know what is correct. Only needed
# if app/rtos_random.c changes. FREERTOS is the folder with tasks.c.
reference:
	mkdir -p $(OUT)
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro -v "$(OUT)":/out -v "$(abspath $(FREERTOS))":/freertos:ro --entrypoint bash $(IMAGE) /src/test/reference/build.sh
	$(PYTHON) $(CURDIR)/test_rtos.py $(OUT)

# Diagnostic firmware from start to end, about a minute.
diag:
	mkdir -p $(OUT)
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro -v "$(OUT)":/out --entrypoint bash $(IMAGE) /src/test/diag.sh
	$(PYTHON) $(CURDIR)/test_diag.py $(OUT)

clean:
	rm -rf $(OUT)
