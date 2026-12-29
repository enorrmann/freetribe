# Tests that need no hardware. Firmware is built in the project image and runs
# on the emulator in emu/, which needs the Python package unicorn.

IMAGE ?= bangcorrupt/freetribe:latest
PYTHON ?= python3
OUT := $(CURDIR)/build

.PHONY: all build run clean

all: run

build:
	mkdir -p $(OUT)
	docker run --rm --network none -v "$(CURDIR)/..":/src:ro -v "$(OUT)":/out --entrypoint bash $(IMAGE) /src/test/build.sh

run: run-dev run-release

run-%: build
	cd $(CURDIR) && $(PYTHON) test_kernel.py $(OUT) $*

clean:
	rm -rf $(OUT)
