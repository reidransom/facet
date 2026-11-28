ifeq ($(origin CC),default)
CC := clang
endif
CC ?= clang
STATIC_CC ?= musl-gcc

TARGET := premap
BUILD_DIR := build

BASE_CPPFLAGS := -D_POSIX_C_SOURCE=200809L -DYAML_DECLARE_STATIC \
                 -Iinclude -Isrc \
                 -isystem third_party \
                 -isystem third_party/yyjson \
                 -isystem third_party/tomlc17 \
                 -isystem third_party/libyaml \
                 -isystem third_party/stb_ds \
                 -isystem third_party/cwalk \
                 -isystem third_party/optparse \
                 -isystem third_party/utest

ifdef VERSION
BASE_CPPFLAGS += -DPREMAP_VERSION_STRING=\"$(VERSION)\"
endif

BASE_CFLAGS := -std=c17
WARN_CFLAGS := -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion \
               -Wstrict-prototypes -Wformat=2 -Wundef
VENDOR_CFLAGS := -w -DHAVE_CONFIG_H
DEPFLAGS = -MMD -MP

RELEASE_CFLAGS := -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE
RELEASE_LDFLAGS := -Wl,-z,relro,-z,now -lpthread

DEBUG_CFLAGS := -O0 -g3
DEBUG_LDFLAGS := -lpthread

TEST_CFLAGS := -O1 -g
TEST_LDFLAGS := -lpthread

ASAN_CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
ASAN_LDFLAGS := -fsanitize=address,undefined -lpthread

TSAN_CFLAGS := -O1 -g -fsanitize=thread -fno-omit-frame-pointer
TSAN_LDFLAGS := -fsanitize=thread -lpthread

FUZZ_OBJ_CFLAGS := -O1 -g -fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer
FUZZ_BIN_CFLAGS := -O1 -g -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer
FUZZ_LDFLAGS := -fsanitize=fuzzer,address,undefined -lpthread

STATIC_CFLAGS := -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -fstack-protector-strong
STATIC_LDFLAGS := -static -lpthread

# Sources
MAIN_SRC := src/main.c
LIB_SRCS := $(filter-out $(MAIN_SRC),$(sort $(wildcard src/*.c)))

VENDOR_SRCS := \
	third_party/yyjson/yyjson.c \
	third_party/tomlc17/tomlc17.c \
	third_party/cwalk/cwalk.c \
	third_party/stb_ds/stb_ds_impl.c \
	third_party/optparse/optparse_impl.c \
	third_party/libyaml/api.c \
	third_party/libyaml/dumper.c \
	third_party/libyaml/emitter.c \
	third_party/libyaml/loader.c \
	third_party/libyaml/parser.c \
	third_party/libyaml/reader.c \
	third_party/libyaml/scanner.c \
	third_party/libyaml/writer.c

UNIT_TEST_SRCS := $(sort $(wildcard tests/unit/test_*.c))
INTEGRATION_TESTS := $(sort $(wildcard tests/integration/test_*.sh))
FUZZ_SRCS := $(sort $(wildcard tests/fuzz/fuzz_*.c))

.DEFAULT_GOAL := release
.PHONY: release debug test asan tsan fuzz static clean

# Template to generate per-profile object and binary rules.
# Args: $(1)=profile, $(2)=cc, $(3)=extra_cflags, $(4)=ldflags, $(5)=bin_path
define PROFILE_RULES
$(1)_LIB_OBJS := $$(patsubst src/%.c,$(BUILD_DIR)/$(1)/src/%.o,$$(LIB_SRCS))
$(1)_MAIN_OBJ := $(BUILD_DIR)/$(1)/src/main.o
$(1)_VENDOR_OBJS := $$(patsubst third_party/%.c,$(BUILD_DIR)/$(1)/vendor/%.o,$$(VENDOR_SRCS))
$(1)_UNIT_BINS := $$(patsubst tests/unit/%.c,$(BUILD_DIR)/$(1)/unit/%,$$(UNIT_TEST_SRCS))
$(1)_DEPS := $$($(1)_LIB_OBJS:.o=.d) $$($(1)_MAIN_OBJ:.o=.d) \
             $$(patsubst tests/unit/%.c,$(BUILD_DIR)/$(1)/unit/%.d,$$(UNIT_TEST_SRCS))

$(BUILD_DIR)/$(1)/src/%.o: src/%.c
	@mkdir -p $$(dir $$@)
	$(2) $$(BASE_CPPFLAGS) $$(BASE_CFLAGS) $$(WARN_CFLAGS) $(3) $$(DEPFLAGS) -c $$< -o $$@

$(BUILD_DIR)/$(1)/vendor/%.o: third_party/%.c
	@mkdir -p $$(dir $$@)
	$(2) $$(BASE_CPPFLAGS) $$(BASE_CFLAGS) $$(VENDOR_CFLAGS) $(3) -c $$< -o $$@

$(5): $$($(1)_MAIN_OBJ) $$($(1)_LIB_OBJS) $$($(1)_VENDOR_OBJS)
	@mkdir -p $$(dir $$@)
	$(2) $$^ $(4) -o $$@

$(BUILD_DIR)/$(1)/unit/%: tests/unit/%.c $$($(1)_LIB_OBJS) $$($(1)_VENDOR_OBJS)
	@mkdir -p $$(dir $$@)
	$(2) $$(BASE_CPPFLAGS) $$(BASE_CFLAGS) $$(WARN_CFLAGS) $(3) $$(DEPFLAGS) -MF $(BUILD_DIR)/$(1)/unit/$$*.d $$< $$($(1)_LIB_OBJS) $$($(1)_VENDOR_OBJS) $(4) -o $$@

-include $$($(1)_DEPS)
endef

$(eval $(call PROFILE_RULES,release,$(CC),$(RELEASE_CFLAGS),$(RELEASE_LDFLAGS),$(TARGET)))
$(eval $(call PROFILE_RULES,debug,$(CC),$(DEBUG_CFLAGS),$(DEBUG_LDFLAGS),$(BUILD_DIR)/debug/$(TARGET)))
$(eval $(call PROFILE_RULES,test,$(CC),$(TEST_CFLAGS),$(TEST_LDFLAGS),$(BUILD_DIR)/test/$(TARGET)))
$(eval $(call PROFILE_RULES,asan,$(CC),$(ASAN_CFLAGS),$(ASAN_LDFLAGS),$(BUILD_DIR)/asan/$(TARGET)))
$(eval $(call PROFILE_RULES,tsan,$(CC),$(TSAN_CFLAGS),$(TSAN_LDFLAGS),$(BUILD_DIR)/tsan/$(TARGET)))
$(eval $(call PROFILE_RULES,static,$(STATIC_CC),$(STATIC_CFLAGS),$(STATIC_LDFLAGS),$(BUILD_DIR)/static/$(TARGET)))

# Fuzz profile rules
FUZZ_LIB_OBJS := $(patsubst src/%.c,$(BUILD_DIR)/fuzz/src/%.o,$(LIB_SRCS))
FUZZ_VENDOR_OBJS := $(patsubst third_party/%.c,$(BUILD_DIR)/fuzz/vendor/%.o,$(VENDOR_SRCS))
FUZZ_BINS := $(patsubst tests/fuzz/%.c,$(BUILD_DIR)/fuzz/%,$(FUZZ_SRCS))

$(BUILD_DIR)/fuzz/src/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CPPFLAGS) $(BASE_CFLAGS) $(WARN_CFLAGS) $(FUZZ_OBJ_CFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/fuzz/vendor/%.o: third_party/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CPPFLAGS) $(BASE_CFLAGS) $(VENDOR_CFLAGS) $(FUZZ_OBJ_CFLAGS) -c $< -o $@

$(BUILD_DIR)/fuzz/%: tests/fuzz/%.c $(FUZZ_LIB_OBJS) $(FUZZ_VENDOR_OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CPPFLAGS) $(BASE_CFLAGS) $(WARN_CFLAGS) $(FUZZ_BIN_CFLAGS) $< $(FUZZ_LIB_OBJS) $(FUZZ_VENDOR_OBJS) $(FUZZ_LDFLAGS) -o $@

-include $(FUZZ_LIB_OBJS:.o=.d)

# Top-level targets
release: $(TARGET)

debug: $(BUILD_DIR)/debug/$(TARGET)
	cp $< $(TARGET)

static: $(BUILD_DIR)/static/$(TARGET)
	cp $< $(TARGET)

define RUN_TEST_SUITE
	@set -e; \
	for bin in $(1); do \
		echo "=== Running $$bin ==="; \
		"$$bin"; \
	done; \
	for script in $(INTEGRATION_TESTS); do \
		echo "=== Running $$script ==="; \
		PREMAP_BIN="$(2)" bash "$$script"; \
	done
endef

test: $(BUILD_DIR)/test/$(TARGET) $(test_UNIT_BINS)
	$(call RUN_TEST_SUITE,$(test_UNIT_BINS),$(CURDIR)/$(BUILD_DIR)/test/$(TARGET))

asan: $(BUILD_DIR)/asan/$(TARGET) $(asan_UNIT_BINS)
	$(call RUN_TEST_SUITE,$(asan_UNIT_BINS),$(CURDIR)/$(BUILD_DIR)/asan/$(TARGET))

tsan: $(BUILD_DIR)/tsan/$(TARGET) $(tsan_UNIT_BINS)
	$(call RUN_TEST_SUITE,$(tsan_UNIT_BINS),$(CURDIR)/$(BUILD_DIR)/tsan/$(TARGET))

fuzz: $(FUZZ_BINS)
	@if [ -z "$(FUZZ_BINS)" ]; then \
		echo "No fuzz targets found in tests/fuzz/fuzz_*.c"; \
	else \
		echo "Built fuzz targets: $(FUZZ_BINS)"; \
	fi

clean:
	rm -rf $(BUILD_DIR) $(TARGET)
