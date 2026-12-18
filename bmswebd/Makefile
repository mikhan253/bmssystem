include ../mk/config.mk

MODULE := bmswebd
TARGET := bmswebd
SRCS := src/main.c src/web_state.c src/http_api.c src/http_static.c \
        src/web_command.c
EXTRA_CFLAGS := $(ULFIUS_CFLAGS) $(JSONC_CFLAGS)
LDLIBS += $(ULFIUS_LIBS) $(JSONC_LIBS) $(CBOR_LIBS) -lpthread

include ../mk/module.mk

all: check-webdeps

check-webdeps:
	@if [ "$(HAVE_ULFIUS)" != "1" ]; then \
		echo "FEHLER: libulfius (Entwicklungspaket) fehlt."; \
		echo "        Arch: pacman -S ulfius"; \
		exit 1; \
	fi
	@if [ "$(HAVE_JSONC)" != "1" ]; then \
		echo "FEHLER: json-c (Entwicklungspaket) fehlt."; \
		echo "        Arch: pacman -S json-c"; \
		exit 1; \
	fi
.PHONY: check-webdeps

TEST_CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
               $(WARNINGS) -Werror -std=c11
TEST_CPPFLAGS := $(CPPFLAGS) $(JSONC_CFLAGS) -I$(BMS_TOP)/tests/include -Isrc
TEST_LDFLAGS := -fsanitize=address,undefined
CORE_TEST_LIB := $(BUILD_ROOT)/lib/libbmscore_test.a
TEST_WEB_STATE := $(BUILD_ROOT)/tests/test_web_state
TEST_WEB_COMMAND := $(BUILD_ROOT)/tests/test_web_command

$(CORE_TEST_LIB):
	$(MAKE) -C $(BMS_TOP)/core test-lib MODE=$(MODE) BUILD_ROOT=$(BUILD_ROOT)

$(TEST_WEB_STATE): tests/test_web_state.c src/web_state.c $(CORE_TEST_LIB) \
             $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) -o $@ \
		tests/test_web_state.c src/web_state.c $(CORE_TEST_LIB) \
		$(CBOR_LIBS) -lm -lpthread $(TEST_LDFLAGS)

$(TEST_WEB_COMMAND): tests/test_web_command.c src/web_command.c \
             $(CORE_TEST_LIB) $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) -o $@ \
		tests/test_web_command.c src/web_command.c $(CORE_TEST_LIB) \
		$(JSONC_LIBS) -lm $(TEST_LDFLAGS)

test: $(TEST_WEB_STATE) $(TEST_WEB_COMMAND)
	ASAN_OPTIONS=detect_leaks=0 $(TEST_WEB_STATE)
	ASAN_OPTIONS=detect_leaks=0 $(TEST_WEB_COMMAND)

.PHONY: test
