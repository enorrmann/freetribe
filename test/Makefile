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

# Diagnostic firmware from start to end, on its own, from hacktribe and from the
# launcher, and the tools that install it. Needs hacktribe next to this repository.
diag:
	mkdir -p $(OUT)/diag0 $(OUT)/diag1
	for r in 0 1; do docker run --rm --network none -v "$(CURDIR)/..":/src:ro -v "$(OUT)/diag$$r":/out --entrypoint bash $(IMAGE) /src/test/diag.sh $$r & p="$$p $$!"; done; for i in $$p; do wait $$i || exit 1; done
	run() { $(PYTHON) $(CURDIR)/$$1 $(OUT)/$$2 $$3 > $(OUT)/$$1$$3.log 2>&1 || { tail -5 $(OUT)/$$1$$3.log; exit 1; }; }; \
	run test_load.py diag1 & p="$$p $$!"; run test_launch.py diag1 & p="$$p $$!"; run test_menu.py diag1 & p="$$p $$!"; run test_apps.py diag1 & p="$$p $$!"; \
	run test_diag.py diag0 & p="$$p $$!"; run test_diag.py diag0 copy & p="$$p $$!"; run test_diag.py diag0 long & p="$$p $$!"; \
	for i in $$p; do wait $$i || exit 1; done; echo ok

clean:
	rm -rf $(OUT)
