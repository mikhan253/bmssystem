include ../mk/config.mk

ifeq ($(MODE),target)
ifeq ($(HAVE_GPIOD),0)
$(error libgpiod (Entwicklungspaket) fehlt für den Hardware-Build. Arch: pacman -S libgpiod)
endif
endif

MODULE := bmsd
TARGET := bmsd
SRCS := src/main.c src/daemon.c src/hw.c
EXTRA_CFLAGS := $(GPIOD_CFLAGS)
LDLIBS += $(GPIOD_LIBS) -lpthread

include ../mk/module.mk

ifeq ($(MODE),target)
all: check-gpiod

check-gpiod:
	@if [ "$(HAVE_GPIOD)" != "1" ]; then \
		echo "FEHLER: libgpiod (Entwicklungspaket) fehlt für MODE=target."; \
		echo "        Arch: pacman -S libgpiod"; \
		exit 1; \
	fi
.PHONY: check-gpiod
endif

# Unit-Test der Zustandsmaschine. Die Testuebersetzung bindet src/daemon.c
# direkt ein (Zugriff auf die statischen Funktionen) und braucht daher nur
# hw.c und die Testbibliothek des Kerns.
TEST_CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
               $(WARNINGS) -Werror -std=c11
TEST_CPPFLAGS := $(CPPFLAGS) -I$(BMS_TOP)/tests/include -Isrc
TEST_LDFLAGS := -fsanitize=address,undefined
CORE_TEST_LIB := $(BUILD_ROOT)/lib/libbmscore_test.a
TEST_DAEMON := $(BUILD_ROOT)/tests/test_daemon

$(CORE_TEST_LIB):
	$(MAKE) -C $(BMS_TOP)/core test-lib MODE=$(MODE) BUILD_ROOT=$(BUILD_ROOT)

$(TEST_DAEMON): tests/test_daemon.c src/daemon.c src/hw.c $(CORE_TEST_LIB) \
                $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) -o $@ \
		tests/test_daemon.c src/hw.c $(CORE_TEST_LIB) \
		$(CBOR_LIBS) -lm -lpthread $(TEST_LDFLAGS)

test: $(TEST_DAEMON)
	ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 $(TEST_DAEMON)

.PHONY: test
