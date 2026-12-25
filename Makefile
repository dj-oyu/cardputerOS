# CardputerOS convenience targets (thin wrappers around the python tools).
#
#   make              build kernel8.img                      (build/default)
#   make strict       build, fail on any module failure / unresolved symbol
#   make image        kernel + SD-card image for QEMU          (build/default/sd.img)
#   make release      kernel + release folder/zip/img          (build/release/)
#   make sdk          kernel + the SDK for ELF apps            (build/default/sdk/, see sdk/README.md)
#   make run          boot headless in QEMU, keeps an existing sd.img (serial log on stdout)
#   make console      plain QEMU with an interactive serial console (Ctrl-A X quits)
#   make emu          build the emulator bridge and start the CardputerZero emulator
#   make test         integration tests (tests/integration/run_all.py)
#   make hosttest     host unit tests (tests/host/*/run.sh)
#   make selftest     kernel self test in QEMU
#   make firmware     download Raspberry Pi / WiFi / BT firmware into tools/cache/
#   make clean        remove build/
#
# Variables: BUILD=build/<dir> (default build/default), JOBS=4, TIMEOUT=3600 (make run)

BUILD   ?= build/default
JOBS    ?= 4
TIMEOUT ?= 3600
PYTHON  ?= python3
QEMU    ?= qemu-system-aarch64

.PHONY: all strict image sd-keep release sdk run console emu test test-quick hosttest selftest firmware music clean help

all:
	$(PYTHON) tools/build.py -B $(BUILD) -j$(JOBS)

strict:
	$(PYTHON) tools/build.py -B $(BUILD) -j$(JOBS) --strict

image: all
	$(PYTHON) tools/mkimage.py --emu -B $(BUILD)

release: all
	$(PYTHON) tools/mkimage.py --release -B $(BUILD)

sdk: all
	$(PYTHON) tools/mksdk.py -B $(BUILD)

# run/console/emu keep an existing $(BUILD)/sd.img (your files and settings) and only
# replace its kernel8.img; `make image` always writes a fresh card.
sd-keep: all
	$(PYTHON) tools/mkimage.py --emu --keep -B $(BUILD)

run: sd-keep
	$(PYTHON) tools/emu/czrun.py -k $(BUILD)/kernel8.img --sd $(BUILD)/sd.img --timeout $(TIMEOUT)

console: sd-keep
	$(QEMU) -M raspi3ap -kernel $(BUILD)/kernel8.img -drive if=sd,format=raw,file=$(BUILD)/sd.img \
		-display none -monitor none -serial mon:stdio -serial null

emu: sd-keep
	@if [ -x emu/build.sh ] && [ -x emu/run.sh ]; then \
		emu/build.sh && emu/run.sh -B $(BUILD) --sd $(BUILD)/sd.img --no-build; \
	else \
		echo "emu/build.sh / emu/run.sh not available yet (emulator bridge, see emu/)"; exit 1; \
	fi

test: all
	$(PYTHON) tests/integration/run_all.py -B $(BUILD)

test-quick: all
	$(PYTHON) tests/integration/run_all.py -B $(BUILD) --quick

hosttest:
	@rc=0; for t in tests/host/*/run.sh; do \
		[ -f "$$t" ] || continue; echo "== $$t"; \
		if [ -x "$$t" ]; then "$$t" || rc=1; else sh "$$t" || rc=1; fi; \
	done; exit $$rc

selftest:
	$(PYTHON) tools/build.py -B $(BUILD)-selftest -j$(JOBS) -D CZ_SELFTEST
	$(PYTHON) tools/emu/czrun.py -k $(BUILD)-selftest/kernel8.img --expect "SELFTEST PASSED" --timeout 60

firmware:
	$(PYTHON) tools/fetch_firmware.py

music:
	$(PYTHON) tools/gen_music.py

clean:
	rm -rf build

help:
	@sed -n '1,/^$$/p' Makefile | sed 's/^# \{0,1\}//'
