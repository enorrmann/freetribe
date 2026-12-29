# Tests that need no hardware. Firmware is built in the project image and runs
# on the emulator in emu/, which needs the Python package unicorn.

IMAGE ?= bangcorrupt/freetribe:latest
PYTHON ?= python3
OUT := $(CURDIR)/build

.PHONY: all build run dsp clean

all: run dsp

build:
	mkdir -p $(OUT)
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro -v "$(OUT)":/out --entrypoint bash $(IMAGE) /src/test/build.sh

run: build
	PYTHON=$(PYTHON) bash $(CURDIR)/run.sh

dsp:
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro --entrypoint bash $(IMAGE) /src/test/dsp.sh

clean:
	rm -rf $(OUT)
