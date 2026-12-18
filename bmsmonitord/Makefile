include ../mk/config.mk

MODULE := bmsmonitord
TARGET := bmsmonitord
SRCS := src/main.c src/checks.c src/mqtt.c
LDLIBS += $(CBOR_LIBS) -lpthread

include ../mk/module.mk

TEST_CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
               $(WARNINGS) -Werror -std=c11
TEST_CPPFLAGS := $(CPPFLAGS) -I$(BMS_TOP)/tests/include -Isrc
TEST_LDFLAGS := -fsanitize=address,undefined
CORE_TEST_LIB := $(BUILD_ROOT)/lib/libbmscore_test.a
TEST_CHECKS := $(BUILD_ROOT)/tests/test_checks
TEST_MQTT := $(BUILD_ROOT)/tests/test_mqtt

$(CORE_TEST_LIB):
	$(MAKE) -C $(BMS_TOP)/core test-lib MODE=$(MODE) BUILD_ROOT=$(BUILD_ROOT)

$(TEST_CHECKS): tests/test_checks.c src/checks.c $(CORE_TEST_LIB) \
             $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) -o $@ tests/test_checks.c \
		src/checks.c $(CORE_TEST_LIB) $(CBOR_LIBS) -lm -lpthread \
		$(TEST_LDFLAGS)

$(TEST_MQTT): tests/test_mqtt.c src/mqtt.c $(CORE_TEST_LIB) \
              $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) -o $@ tests/test_mqtt.c \
		src/mqtt.c $(CORE_TEST_LIB) $(CBOR_LIBS) -lm -lpthread \
		$(TEST_LDFLAGS)

test: $(TEST_CHECKS) $(TEST_MQTT)
	ASAN_OPTIONS=detect_leaks=0 $(TEST_CHECKS)
	ASAN_OPTIONS=detect_leaks=0 $(TEST_MQTT)

.PHONY: test
