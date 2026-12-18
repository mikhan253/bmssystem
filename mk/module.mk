# Wird von den Programm-Makefiles eingebunden, nachdem MODULE, SRCS und
# TARGET gesetzt wurden.

OBJS := $(patsubst %.c,$(BUILD_ROOT)/$(MODULE)/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)
TARGET_PATH := $(BUILD_ROOT)/bin/$(TARGET)

.PHONY: all clean install

all: $(TARGET_PATH)

$(TARGET_PATH): $(OBJS) $(CORE_LIB)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(CORE_LIB) $(LDLIBS)

$(BUILD_ROOT)/$(MODULE)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD_ROOT)/$(MODULE) $(TARGET_PATH)

-include $(DEPS)
