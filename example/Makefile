# ---------------------------------------------------------------------------
# Minimal demonstration of the counted_by bounds-checking GCC plugin.
#
#   make                                compile example.c with the plugin
#                                       (system gcc; shows the warning)
#   make run                            compile and run the example
#   make WERROR=1                       promote the plugin's diagnostic to a
#                                       hard error (-Werror)
#   make clean                          remove build products
#
# The compiler defaults to the system `gcc` (>= 16, matching the plugin
# project's default build).  To use a specific GCC build tree instead, pass
# its gcc/ subdirectory:
#
#   make GCC_BUILD_DIR=/path/to/gcc/build/gcc
#
#   make XGCC=/path/to/xgcc GCC_BUILD_DIR=/path/to/gcc/build/gcc \
#        PLUGIN=/path/to/counted_by_warning.so
#
# With GCC_BUILD_DIR the compiler is derived from it (<dir>/xgcc) and a -B
# flag is passed so it finds its support files; a plain XGCC=... needs none.
# ---------------------------------------------------------------------------

# Directory containing this Makefile (absolute), so the relative default for
# PLUGIN resolves correctly no matter where make is invoked from.
MAKEFILE_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))

# Compiler and plugin locations.  XGCC defaults to <GCC_BUILD_DIR>/xgcc when
# a GCC build tree was given, and to the system gcc otherwise; PLUGIN
# defaults to the CMake build output next to this directory.
GCC_BUILD_DIR ?=
XGCC          ?= $(if $(GCC_BUILD_DIR),$(GCC_BUILD_DIR)/xgcc,gcc)
PLUGIN        ?= $(abspath $(MAKEFILE_DIR)../build/counted_by_warning.so)

# Optimization level the plugin runs at (it works at -O0 through -O3).
OPT ?= -O1

# WERROR=1 turns the plugin's diagnostic into a build-stopping error.
WERROR ?= 0
ifeq ($(WERROR),1)
PROMOTE = -Werror
endif

# -B is only needed (and only meaningful) for a compiler from a GCC build
# tree, i.e. when GCC_BUILD_DIR was given.
ifneq ($(GCC_BUILD_DIR),)
CBW_B = -B"$(GCC_BUILD_DIR)/"
endif

CBW_FLAGS = $(CBW_B) -fplugin=$(PLUGIN) $(OPT) $(PROMOTE)

.PHONY: all run clean

all: example

example: example.c
	@test -n "$(XGCC)" || { echo "error: no compiler configured."; \
		echo "       pass XGCC=... or a GCC build tree, e.g.:"; \
		echo "       make GCC_BUILD_DIR=/path/to/gcc/build/gcc"; exit 1; }
	@command -v "$(XGCC)" >/dev/null 2>&1 || { \
		echo "error: compiler not found: '$(XGCC)'"; \
		echo "       set GCC_BUILD_DIR or XGCC to your GCC build tree."; exit 1; }
	@test -f "$(PLUGIN)" || { echo "error: plugin not found at '$(PLUGIN)'"; \
		echo "       build it first, e.g.:"; \
		echo "       cmake -S .. -B ../build"; \
		echo "       cmake --build ../build"; exit 1; }
	$(XGCC) $(CBW_FLAGS) -o "$@" "$<"
	@echo
	@echo "==> example built with the counted_by plugin at $(OPT)."
	@echo "==> any 'counted-by-bounds:' lines above are the warnings it emitted."

run: example
	./example

clean:
	rm -f example