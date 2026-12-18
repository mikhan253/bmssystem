# ============================================================================
# pv_batterysystem - BMS für 6× 16s-LiFePO4-Strings mit PB7170
#
#   make                Host-Build (Simulation möglich, ohne libgpiod)
#   make SIM=0          Host-Build ohne Simulator (schlanker Produktionspfad)
#   make MODE=target CROSS_COMPILE=...   Ziel-Build (RV1103, SIM=0 als Default)
#   make MODE=target SIM=1 CROSS_COMPILE=...  Ziel-Build inkl. Simulation
#   make config         Binärkonfiguration aus config/bms.json erzeugen
#                        (CONFIG_JSON=... für eine andere Vorlage)
#   make test           Unit- und Integrationstests (Host, immer mit SIM=1)
#   make sim            kompletten Stack simuliert starten
#   make install        Installation (DESTDIR/PREFIX)
#   make clean
# ============================================================================
MODE ?= host
PREFIX ?= /usr
DESTDIR ?=
CONFIG_DIR ?= build/config
CONFIG_JSON ?= config/bms.json

# Simulation (core/src/sim.c, bmsd --simulate, Simulationsfehler).
# Host: an. Ziel: aus. Überschreibbar mit SIM=1 bzw. SIM=0.
# SIM=0 bekommt ein eigenes Build-Verzeichnis, damit sich die Varianten
# nicht gegenseitig überschreiben.
SIM ?= $(if $(filter host,$(MODE)),1,0)
SIM_SUFFIX := $(if $(filter 0,$(SIM)),-nosim,)
HOST_BIN := build/host$(SIM_SUFFIX)/bin
TARGET_BIN := build/$(MODE)$(SIM_SUFFIX)/bin

# Zusaetzliche Warnungen fuer `make check` (ueber die Standard-Warnungen
# hinaus: unbenutzte Makros, doppelte Bedingungen, Aliasing, ...).
STRICT_WARNINGS := -Wall -Wextra -Wshadow -Wformat=2 -Wundef \
                   -Wpointer-arith -Wstrict-prototypes -Wmissing-prototypes \
                   -Wvla -Wno-unused-parameter -Wunused-macros \
                   -Wunused-const-variable=2 -Wduplicated-cond \
                   -Wduplicated-branches -Wlogical-op -Wnull-dereference \
                   -Wcast-qual -Wstrict-aliasing=2 -Wmissing-field-initializers

.PHONY: all host target config core-host core-target \
        bmsd-host bmswebd-host bmsmonitord-host bmscli-host \
        bmsd-target bmswebd-target bmsmonitord-target bmscli-target \
        bmsconfigbuilder-host test test-web check clean distclean sim install \
        help

all: host

# ---------------------------------------------------------------------------
# Host-Build
# ---------------------------------------------------------------------------
host: config bmsd-host bmswebd-host bmsmonitord-host bmscli-host
	@echo "Host-Build fertig: $(HOST_BIN) (SIM=$(SIM))"

core-host:
	$(MAKE) -C core MODE=host SIM=$(SIM)

bmsd-host: core-host
	$(MAKE) -C bmsd MODE=host SIM=$(SIM)

bmswebd-host: core-host
	$(MAKE) -C bmswebd MODE=host SIM=$(SIM)

bmsmonitord-host: core-host
	$(MAKE) -C bmsmonitord MODE=host SIM=$(SIM)

bmscli-host: core-host
	$(MAKE) -C bmscli MODE=host SIM=$(SIM)

bmsconfigbuilder-host: core-host
	$(MAKE) -C bmsconfigbuilder MODE=host SIM=$(SIM)

config: bmsconfigbuilder-host
	@mkdir -p $(CONFIG_DIR)
	$(HOST_BIN)/bmsconfigbuilder -i $(CONFIG_JSON) -o $(CONFIG_DIR)

# ---------------------------------------------------------------------------
# Ziel-Build (Cross-Compiler)
# ---------------------------------------------------------------------------
target: core-target bmsd-target bmswebd-target bmsmonitord-target bmscli-target
	@echo "Ziel-Build fertig: $(TARGET_BIN) (SIM=$(SIM))"

core-target:
	$(MAKE) -C core MODE=target SIM=$(SIM) CROSS_COMPILE=$(CROSS_COMPILE)

bmsd-target: core-target
	$(MAKE) -C bmsd MODE=target SIM=$(SIM) CROSS_COMPILE=$(CROSS_COMPILE)

bmswebd-target: core-target
	$(MAKE) -C bmswebd MODE=target SIM=$(SIM) CROSS_COMPILE=$(CROSS_COMPILE)

bmsmonitord-target: core-target
	$(MAKE) -C bmsmonitord MODE=target SIM=$(SIM) CROSS_COMPILE=$(CROSS_COMPILE)

bmscli-target: core-target
	$(MAKE) -C bmscli MODE=target SIM=$(SIM) CROSS_COMPILE=$(CROSS_COMPILE)

# ---------------------------------------------------------------------------
# Tests (immer mit Simulation, sonst fehlt der Simulations-Unit-Test)
# ---------------------------------------------------------------------------
test:
	@$(MAKE) --no-print-directory host SIM=1
	$(MAKE) -C core test MODE=host SIM=1
	$(MAKE) -C bmsd test MODE=host SIM=1
	$(MAKE) -C bmsmonitord test MODE=host SIM=1
	$(MAKE) -C bmsconfigbuilder test MODE=host SIM=1
	$(MAKE) -C bmswebd test MODE=host SIM=1
	@$(MAKE) test-web
	@echo
	@echo "=== Integrationstest (Simulation) ==="
	@sh tests/integration/test_sim_stack.sh
	@echo
	@echo "Alle Tests bestanden."

# Frontend-Tests des Dashboards (index.html/cbor.js/app.js) in jsdom.
# Benötigt einmalig: cd tests/web && npm install
test-web:
	@if ! command -v node >/dev/null 2>&1; then \
		echo "Hinweis: Frontend-Tests übersprungen (node fehlt)."; \
	elif [ ! -d tests/web/node_modules ]; then \
		echo "Hinweis: Frontend-Tests übersprungen (tests/web/node_modules fehlt)."; \
		echo "        Einmalig ausführen: cd tests/web && npm install"; \
	else \
		echo; \
		echo "=== Frontend-Tests (jsdom) ==="; \
		cd tests/web && node --test ui.test.mjs; \
	fi

# ---------------------------------------------------------------------------
# Statische Prüfung: Neubau mit erweiterten Warnungen und -Werror.
# ---------------------------------------------------------------------------
check:
	@$(MAKE) -B --no-print-directory host WERROR=1 MODE=host SIM=1 \
		WARNINGS="$(STRICT_WARNINGS)"
	@echo "make check: keine Warnungen."

# ---------------------------------------------------------------------------
# Simulation starten (braucht SIM=1, das ist der Host-Default)
# ---------------------------------------------------------------------------
sim:
	@$(MAKE) --no-print-directory host SIM=1
	@sh scripts/run-sim.sh

# ---------------------------------------------------------------------------
# Installation
# ---------------------------------------------------------------------------
install:
	@if [ ! -x "$(TARGET_BIN)/bmsd" ] && [ ! -x "$(HOST_BIN)/bmsd" ]; then \
		echo "FEHLER: zuerst 'make' oder 'make MODE=target' ausführen"; exit 1; \
	fi
	@BINDIR="$(TARGET_BIN)"; \
	if [ ! -x "$$BINDIR/bmsd" ]; then BINDIR="$(HOST_BIN)"; fi; \
	install -d "$(DESTDIR)$(PREFIX)/bin"; \
	for p in bmsd bmswebd bmsmonitord bmscli bmsconfigbuilder; do \
		if [ -x "$$BINDIR/$$p" ]; then install -m 0755 "$$BINDIR/$$p" "$(DESTDIR)$(PREFIX)/bin/$$p"; fi; \
	done
	install -d "$(DESTDIR)/etc/bmsd"
	@if [ -d "$(CONFIG_DIR)" ]; then cp -f $(CONFIG_DIR)/*.bin "$(DESTDIR)/etc/bmsd/"; fi
	install -d "$(DESTDIR)$(PREFIX)/share/bmswebd"
	cp -f bmswebd/web/* "$(DESTDIR)$(PREFIX)/share/bmswebd/"
	@echo "Installiert nach $(DESTDIR)$(PREFIX)/bin und $(DESTDIR)/etc/bmsd"

# ---------------------------------------------------------------------------
# Aufräumen
# ---------------------------------------------------------------------------
clean:
	@for s in 1 0; do \
		for p in core bmsd bmswebd bmsmonitord bmscli bmsconfigbuilder; do \
			$(MAKE) -C $$p clean MODE=host SIM=$$s >/dev/null 2>&1 || true; \
		done; \
	done
	@for p in core bmsd bmswebd bmsmonitord bmscli; do \
		$(MAKE) -C $$p clean MODE=target SIM=0 >/dev/null 2>&1 || true; \
		$(MAKE) -C $$p clean MODE=target SIM=1 >/dev/null 2>&1 || true; \
	done
	@echo "Objektdateien entfernt"

distclean: clean
	rm -rf build

help:
	@echo "Ziele:"
	@echo "  make                  Host-Build (Simulation, SIM=1)"
	@echo "  make SIM=0            Host-Build ohne Simulator"
	@echo "  make MODE=target CROSS_COMPILE=...   Ziel-Build (SIM=0)"
	@echo "  make MODE=target SIM=1 CROSS_COMPILE=...  Ziel-Build mit Simulation"
	@echo "  make config           Binärkonfiguration erzeugen"
	@echo "  make test             Unit-/Integrationstests (immer SIM=1)"
	@echo "  make check            Neubau mit erweiterten Warnungen (-Werror)"
	@echo "  make sim              simulierten Stack starten"
	@echo "  make install DESTDIR=... PREFIX=/usr"
	@echo "  make clean|distclean"
