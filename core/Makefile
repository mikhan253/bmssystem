# libbmscore - gemeinsame Logik und ABI aller BMS-Programme.
include ../mk/config.mk

MODULE := core
SRCS := src/common.c src/util.c src/log.c src/config.c src/model.c \
        src/ipc.c src/command.c src/afe.c src/control.c src/calib.c src/soc.c \
        src/protocol.c src/sim.c

# Die Testbibliothek braucht immer die Simulation; die Produktionsbibliothek
# laesst sim.c bei SIM=0 weg.
LIB_SRCS := $(SRCS)
ifeq ($(SIM),0)
LIB_SRCS := $(filter-out src/sim.c,$(LIB_SRCS))
endif

OBJS := $(patsubst %.c,$(BUILD_ROOT)/$(MODULE)/%.o,$(LIB_SRCS))
DEPS := $(OBJS:.o=.d)

TEST_OBJS := $(patsubst %.c,$(BUILD_ROOT)/$(MODULE)-test/%.o,$(SRCS))
TEST_DEPS := $(TEST_OBJS:.o=.d)
TEST_CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
               $(WARNINGS) -Werror -std=c11 -MMD -MP
TEST_CPPFLAGS := $(BASE_CPPFLAGS) $(CBOR_CFLAGS) -I$(BMS_TOP)/tests/include
TEST_LDFLAGS := -fsanitize=address,undefined
CORE_TEST_LIB := $(BUILD_ROOT)/lib/libbmscore_test.a
TEST_SRCS := test_util test_config test_afe test_control test_soc \
             test_ipc test_command test_protocol test_sim test_model test_calib
TEST_BINS := $(addprefix $(BUILD_ROOT)/tests/,$(TEST_SRCS))

.PHONY: all clean test

all: $(CORE_LIB)

$(CORE_LIB): $(OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^
	$(RANLIB) $@

$(BUILD_ROOT)/$(MODULE)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

# Sanitizer-Variante ausschließlich für Unit-Tests.
$(BUILD_ROOT)/$(MODULE)-test/%.o: %.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(CPPFLAGS) $(TEST_CFLAGS) $(CBOR_CFLAGS) -c $< -o $@

$(BUILD_ROOT)/lib/libbmscore_test.a: $(TEST_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^
	$(RANLIB) $@

test-lib: $(CORE_TEST_LIB)

$(BUILD_ROOT)/tests/%: tests/%.c $(CORE_TEST_LIB) $(BMS_TOP)/tests/include/bms_test.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(TEST_CPPFLAGS) $(TEST_CFLAGS) -o $@ $< $(CORE_TEST_LIB) \
		$(CBOR_LIBS) -lm -lpthread $(TEST_LDFLAGS)

test: $(TEST_BINS)
	@set -e; for t in $(TEST_BINS); do echo; \
		ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 $$t; done
test-lib: $(BUILD_ROOT)/lib/libbmscore_test.a

clean:
	rm -rf $(BUILD_ROOT)/$(MODULE) $(BUILD_ROOT)/$(MODULE)-test \
	       $(BUILD_ROOT)/lib/libbmscore.a \
	       $(BUILD_ROOT)/lib/libbmscore_test.a \
	       $(BUILD_ROOT)/tests

-include $(DEPS) $(TEST_DEPS)
