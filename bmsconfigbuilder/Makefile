include ../mk/config.mk

MODULE := bmsconfigbuilder
TARGET := bmsconfigbuilder
SRCS := src/main.c src/config_json.c
EXTRA_CFLAGS := $(JSONC_CFLAGS)
LDLIBS += $(JSONC_LIBS)

include ../mk/module.mk

all: check-jsonc

check-jsonc:
	@if [ "$(HAVE_JSONC)" != "1" ]; then \
		echo "FEHLER: json-c (Entwicklungspaket) fehlt."; \
		echo "        Arch: pacman -S json-c"; \
		exit 1; \
	fi
.PHONY: check-jsonc

TEST_CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
               $(WARNINGS) -Werror -std=c11
TEST_CPPFLAGS := $(CPPFLAGS) $(JSONC_CFLAGS) -I$(BMS_TOP)/tests/include -Isrc
TEST_LDFLAGS := -fsanitize=address,undefined
CORE_TEST_LIB := $(BUILD_ROOT)/lib/libbmscore_test.a
TEST_BIN := $(BUILD_ROOT)/tests/test_json

$(CORE_TEST_LIB):
	$(MAKE) -C $(BMS_TOP)/core test-lib MODE=$(MODE) BUILD_ROOT=$(BUILD_ROOT)

$(TEST_BIN): tests/test_json.c src/config_json.c $(CORE_TEST_LIB) \
             $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) \
		-DBMS_TEST_SOURCE_DIR='"$(BMS_TOP)"' \
		-o $@ tests/test_json.c src/config_json.c $(CORE_TEST_LIB) \
		$(JSONC_LIBS) $(CBOR_LIBS) -lm -lpthread $(TEST_LDFLAGS)

test: $(TEST_BIN)
	ASAN_OPTIONS=detect_leaks=0 $(TEST_BIN)

.PHONY: test
