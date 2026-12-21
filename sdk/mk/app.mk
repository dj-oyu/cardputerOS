# CardputerOS SDK: make rules for an ELF app (README.md of the SDK).
#
# A project's Makefile is three lines:
#
#     APP    = myapp                        # the app's file: myapp.elf
#     CZ_SDK ?= /path/to/cardputeros-sdk
#     include $(CZ_SDK)/mk/app.mk
#
#   make                 $(APP).elf for the card (stripped) and $(APP).debug.elf (with symbols),
#                        plus compile_flags.txt for clangd
#   make install         copy $(APP).elf to /sd/apps on the device
#   make run             install it, then start it
#   make clean
#
# Variables:
#   SRCS                 the sources (default: every .c and .S in the project's directory)
#   CFLAGS ASFLAGS CPPFLAGS LDFLAGS LDLIBS   added after the SDK's own flags
#   CROSS                the toolchain prefix (default: aarch64-elf- or aarch64-none-elf-, the first found)
#   DEVICE               install over SSH: DEVICE=cardputer@<address> (default: the USB console)
#   SSH_OPTS             more ssh options, e.g. SSH_OPTS="-p 2222 -i ~/.ssh/id_ed25519"
#   BUILD                the objects' directory (default build)
#   PYTHON               (default python3)
#   V=1                  show the commands

CZ_SDK_DIR := $(patsubst %/mk/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ifeq ($(wildcard $(CZ_SDK_DIR)/mk/config.mk),)
$(error $(CZ_SDK_DIR) is the SDK's source, not an SDK: make one with `make sdk` in the CardputerOS tree)
endif
include $(CZ_SDK_DIR)/mk/config.mk

ifndef APP
$(error set APP = <name> before including app.mk)
endif

ifeq ($(origin CROSS),undefined)
CROSS := $(firstword $(foreach p,aarch64-elf- aarch64-none-elf-,$(if $(shell command -v $(p)gcc 2>/dev/null),$(p))))
endif
ifeq ($(strip $(CROSS)),)
ifneq ($(filter-out clean,$(or $(MAKECMDGOALS),all)),)
$(error no AArch64 GCC found: install aarch64-elf-gcc (Homebrew) or the Arm GNU Toolchain (aarch64-none-elf), or set CROSS=<prefix>)
endif
endif

CC      := $(CROSS)gcc
NM      := $(CROSS)nm
OBJCOPY := $(CROSS)objcopy
PYTHON  ?= python3
BUILD   ?= build
SRCS    ?= $(sort $(wildcard *.c *.S))

# asked of the compiler once, and only when needed (not for `make clean`)
GCC_INC = $(eval GCC_INC := $(shell $(CC) -print-file-name=include))$(GCC_INC)
LIBGCC  = $(eval LIBGCC := $(shell $(CC) -print-libgcc-file-name))$(LIBGCC)

CZ_INC  = -I$(CZ_SDK_DIR)/include -I$(CZ_SDK_DIR)/include/libc -isystem $(GCC_INC)
OBJS    := $(addprefix $(BUILD)/,$(addsuffix .o,$(SRCS)))
# flags or headers of another SDK: build everything again
REBUILD := $(CZ_SDK_DIR)/mk/config.mk $(firstword $(MAKEFILE_LIST))

DEVICE_ARGS = $(if $(DEVICE),--ssh $(DEVICE)) $(if $(SSH_OPTS),--ssh-opts='$(SSH_OPTS)')

Q    := $(if $(V),,@)
SAY   = $(if $(V),,@printf '  %-8s %s\n' $(1) $(2))

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
.PHONY: all install run clean

all: $(APP).elf compile_flags.txt

$(BUILD)/%.c.o: %.c $(REBUILD)
	@mkdir -p $(dir $@)
	$(call SAY,CC,$<)
	$(Q)$(CC) $(CZ_CFLAGS) $(CZ_INC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.S.o: %.S $(REBUILD)
	@mkdir -p $(dir $@)
	$(call SAY,AS,$<)
	$(Q)$(CC) $(CZ_ASFLAGS) $(CZ_INC) $(CPPFLAGS) $(ASFLAGS) -MMD -MP -c $< -o $@

$(APP).debug.elf: $(OBJS)
	$(call SAY,LD,$@)
	$(Q)$(CC) $(CZ_LDFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS) $(LIBGCC)

# The kernel binds the app by name to what it exports (lib/exports.txt): refuse anything else here
# rather than on the device.  Weak references (w) may stay unresolved: they become 0.
$(APP).elf: $(APP).debug.elf $(CZ_SDK_DIR)/lib/exports.txt
	@rm -f $@
	$(call SAY,CHECK,$<)
	$(Q)und=$$($(NM) -D --undefined-only -P $< | awk '$$2 == "U" { print $$1 }' | \
	        grep -vxF -f $(CZ_SDK_DIR)/lib/exports.txt); \
	if [ -n "$$und" ]; then \
	    echo "$(APP): uses symbols the kernel does not export (only cz_*, ak_* and the C library are):" $$und >&2; \
	    exit 1; \
	fi
	$(Q)$(OBJCOPY) --strip-debug $< $@
	@echo "OK $@ ($$(wc -c < $@ | tr -d ' ') bytes) for CardputerOS $(CZ_VERSION), kernel $(CZ_BUILD_ID)"

# clangd (VS Code, Emacs, Vim, ...) reads this to know the headers and the target
compile_flags.txt: $(REBUILD)
	@printf '%s\n' --target=aarch64-none-elf -std=gnu11 -ffreestanding -nostdlibinc -fPIC \
	    -I$(CZ_SDK_DIR)/include -I$(CZ_SDK_DIR)/include/libc -D__CARDPUTER_OS__=1 > $@

install: $(APP).elf
	$(PYTHON) $(CZ_SDK_DIR)/tools/czapp.py install $(DEVICE_ARGS) $<

run: $(APP).elf
	$(PYTHON) $(CZ_SDK_DIR)/tools/czapp.py run $(DEVICE_ARGS) $<

clean:
	rm -rf $(BUILD) $(APP).elf $(APP).debug.elf

-include $(OBJS:.o=.d)
