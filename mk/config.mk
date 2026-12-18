# Gemeinsame Build-Konfiguration für alle Module.
#
#   make                -> Host-Build (Simulation, ohne libgpiod)
#   make MODE=target CROSS_COMPILE=arm-...- -> Zielsystem (Hardware)
#
# Alle Objekte landen außerhalb des Quellbaums unter build/$(MODE).

MODE ?= host
BMS_TOP := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)

# Simulation (core/src/sim.c, bmsd --simulate, Simulationsfehler).
# Fuer den Zielbetrieb nicht notwendig: Host standardmaessig an, Ziel aus.
#   make SIM=0            -> schlanker Build ohne Simulator
#   make MODE=target      -> SIM ist dort bereits standardmaessig 0
#   make MODE=target SIM=1 -> Simulation auch fuer das Ziel bauen
SIM ?= $(if $(filter host,$(MODE)),1,0)
SIM_SUFFIX := $(if $(filter 0,$(SIM)),-nosim,)

BUILD_ROOT ?= $(BMS_TOP)/build/$(MODE)$(SIM_SUFFIX)

CROSS_COMPILE ?=
CC := $(CROSS_COMPILE)gcc
AR := $(CROSS_COMPILE)ar
RANLIB := $(CROSS_COMPILE)ranlib
PKG_CONFIG ?= $(if $(CROSS_COMPILE),$(CROSS_COMPILE)pkg-config,pkg-config)
HOST_CC ?= cc

BMS_WITH_GPIO ?= $(if $(filter target,$(MODE)),1,0)
WERROR ?= 0

WARNINGS := -Wall -Wextra -Wshadow -Wformat=2 -Wundef -Wpointer-arith \
            -Wstrict-prototypes -Wmissing-prototypes -Wvla \
            -Wno-unused-parameter

ifeq ($(MODE),target)
CFLAGS_OPT := -O2 -DNDEBUG -mcpu=cortex-a7 -mfpu=neon-vfpv4 \
              -mfloat-abi=hard -fno-math-errno -fno-trapping-math \
              -ffp-contract=fast -ffunction-sections -fdata-sections
LDFLAGS_EXTRA := -Wl,--gc-sections
else
CFLAGS_OPT := -O2 -g
LDFLAGS_EXTRA :=
endif

ifeq ($(WERROR),1)
WARNINGS += -Werror
endif

CFLAGS ?=
CFLAGS += $(CFLAGS_OPT) $(WARNINGS) -std=c11 -MMD -MP
BASE_CPPFLAGS := -D_GNU_SOURCE -DBMS_WITH_GPIO=$(BMS_WITH_GPIO)
BASE_CPPFLAGS += -I$(BMS_TOP)/core/include
CPPFLAGS += $(BASE_CPPFLAGS)
CPPFLAGS += $(CBOR_CFLAGS)
ifeq ($(SIM),0)
CPPFLAGS += -DBMS_WITH_SIM=0
endif
LDFLAGS += $(LDFLAGS_EXTRA)
LDLIBS += -lm

# Bibliotheken über pkg-config suchen. Fehlt eine, bricht das jeweilige
# Modul mit einer klaren Meldung ab.
HAVE_JSONC := $(shell $(PKG_CONFIG) --exists json-c && echo 1 || echo 0)
HAVE_CBOR := $(shell $(PKG_CONFIG) --exists libcbor && echo 1 || echo 0)
HAVE_ULFIUS := $(shell $(PKG_CONFIG) --exists libulfius && echo 1 || echo 0)
HAVE_JANSSON := $(shell $(PKG_CONFIG) --exists jansson && echo 1 || echo 0)
HAVE_GPIOD := $(shell $(PKG_CONFIG) --exists libgpiod && echo 1 || echo 0)

JSONC_CFLAGS := $(shell $(PKG_CONFIG) --cflags json-c 2>/dev/null)
JSONC_LIBS := $(shell $(PKG_CONFIG) --libs json-c 2>/dev/null)
CBOR_CFLAGS := $(shell $(PKG_CONFIG) --cflags libcbor 2>/dev/null)
CBOR_LIBS := $(shell $(PKG_CONFIG) --libs libcbor 2>/dev/null)
ULFIUS_CFLAGS := $(shell $(PKG_CONFIG) --cflags libulfius 2>/dev/null)
ULFIUS_LIBS := $(shell $(PKG_CONFIG) --libs libulfius 2>/dev/null)
JANSSON_CFLAGS := $(shell $(PKG_CONFIG) --cflags jansson 2>/dev/null)
JANSSON_LIBS := $(shell $(PKG_CONFIG) --libs jansson 2>/dev/null)
GPIOD_CFLAGS := $(shell $(PKG_CONFIG) --cflags libgpiod 2>/dev/null)
GPIOD_LIBS := $(shell $(PKG_CONFIG) --libs libgpiod 2>/dev/null)

CORE_LIB := $(BUILD_ROOT)/lib/libbmscore.a

define require_pkg
	@if [ "$(1)" != "1" ]; then \
		echo "FEHLER: $(2) fehlt. Bitte installieren."; exit 1; \
	fi
endef

# Erzeugt Verzeichnisse für ein Ziel.
define ensure_dir
	@mkdir -p $(dir $(1))
endef
