CC      = gcc
CFLAGS  = -Wall -Wextra -MMD -MP -I./include
LDFLAGS = -pthread -lm

SRC_DIR   = src
INC_DIR   = include
TEST_DIR  = test
BUILD_DIR = build$(if $(LAYOUT_TAG),/$(LAYOUT_TAG))

# ------------------------------------------------------------------ #
# Build options        												 #
# ------------------------------------------------------------------ #

DEBUG           ?= 0
MEASURE_LATENCY ?= 0

ASAN			?= 0
STATS			?= 1
CHECK_STRUCTURE ?= 0
OPT             ?= 3

# LAYOUT=path/to/layout.h (default include/layout/baseline.h); builds into build/<name>/.
LAYOUT          ?=

# CONFIG=small (tests only): defines BSL_LAYOUT_SMALL, which every layout
# honours with at most about eight entries per node, and sets the promotion
# denominator to 4, so that splits, promotions and multi-leaf scans are
# common. Builds into build/<name>.small/ (build/baseline.small/ for the
# reference layout). Performance runs use CONFIG=default.
CONFIG          ?= default

# VARIANT=name builds one variant into build/<name>/: a layout header
# (include/layout/<name>.h) or a folder (variants/<name>/). In a folder, a .c
# file replaces the file of the same name in src/, other .c files are added, and
# variant.mk (settings only, no rules) can set LAYOUT, SCAN_UNSORTED, NODE_TEST
# and STRUCTURE_TEST and extend CFLAGS. See test/README.md.
VARIANT         ?=
VARIANT_DIR     = $(if $(VARIANT),$(wildcard variants/$(VARIANT)))

ifneq ($(VARIANT),)
    ifneq ($(VARIANT_DIR),)
        ifneq ($(wildcard $(INC_DIR)/layout/$(VARIANT).h),)
            $(error variant '$(VARIANT)' is both a folder and a layout header; rename one)
        endif
        -include $(VARIANT_DIR)/variant.mk
    else ifneq ($(wildcard $(INC_DIR)/layout/$(VARIANT).h),)
        LAYOUT = $(INC_DIR)/layout/$(VARIANT).h
    else
        $(error unknown VARIANT '$(VARIANT)'; no variants/$(VARIANT)/ and no $(INC_DIR)/layout/$(VARIANT).h)
    endif
endif

SCAN_UNSORTED   ?= 0
NODE_TEST       ?= 1
STRUCTURE_TEST  ?= 1

ifeq ($(SCAN_UNSORTED),1)
    CFLAGS += -DBSL_SCAN_UNSORTED
endif

ifeq ($(STRUCTURE_TEST),0)
    CFLAGS += -DBSL_NO_STRUCTURE_TEST
endif

ifeq ($(DEBUG),1)
    CFLAGS += -O0 -g -DDEBUG
else
    CFLAGS += -O$(OPT) -DNDEBUG -march=native
endif

ifeq ($(MEASURE_LATENCY),1)
    CFLAGS += -DMEASURE_LATENCY=1
endif

ifeq ($(ASAN),1)
    CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
endif

ifeq ($(STATS),1)
    CFLAGS += -DSTATS=1
endif

ifeq ($(CHECK_STRUCTURE),1)
    CFLAGS += -DCHECK_STRUCTURE=1
endif

ifneq ($(LAYOUT),)
    ifeq ($(wildcard $(LAYOUT)),)
        $(error LAYOUT file '$(LAYOUT)' not found)
    endif
    ifneq ($(abspath $(LAYOUT)),$(abspath $(INC_DIR)/layout/baseline.h))
        LAYOUT_TAG = $(basename $(notdir $(LAYOUT)))
        CFLAGS += -DBSL_LAYOUT_HEADER=\"$(abspath $(LAYOUT))\"
    endif
endif

ifeq ($(CONFIG),small)
    CFLAGS += -DBSL_LAYOUT_SMALL -DBSL_PROMOTE_DENOM=4
    BUILD_DIR = build/$(or $(VARIANT),$(LAYOUT_TAG),baseline).small
else ifneq ($(CONFIG),default)
    $(error unknown CONFIG '$(CONFIG)'; use CONFIG=default or CONFIG=small)
else ifneq ($(VARIANT),)
    BUILD_DIR = build/$(VARIANT)
endif

# ------------------------------------------------------------------ #
# Sources and targets                                                #
# ------------------------------------------------------------------ #

VARIANT_SRCS = $(if $(VARIANT_DIR),$(wildcard $(VARIANT_DIR)/*.c))
ENGINE_SRCS  = $(wildcard $(SRC_DIR)/*.c)
TEST_SRCS    = $(wildcard $(TEST_DIR)/*.c)

ifeq ($(STRUCTURE_TEST),0)
    ENGINE_SRCS := $(filter-out $(SRC_DIR)/bsl_inspect.c,$(ENGINE_SRCS))
endif
ifeq ($(NODE_TEST),0)
    TEST_SRCS := $(filter-out $(TEST_DIR)/test_layout.c,$(TEST_SRCS))
endif

SRCS      = $(VARIANT_SRCS) $(filter-out $(addprefix $(SRC_DIR)/,$(notdir $(VARIANT_SRCS))),$(ENGINE_SRCS))
OBJS      = $(addprefix $(BUILD_DIR)/,$(notdir $(SRCS:.c=.o)))
TEST_BINS = $(TEST_SRCS:$(TEST_DIR)/%.c=$(BUILD_DIR)/%)
STATIC_LIB  = $(BUILD_DIR)/libbskiplist.a
FLAGS_STAMP = $(BUILD_DIR)/.flags

# ------------------------------------------------------------------ #
# Rules                                                              #
# ------------------------------------------------------------------ #

.PHONY: all lib clean debug FORCE

all: $(BUILD_DIR) $(OBJS) $(TEST_BINS) lib

debug:
	$(MAKE) DEBUG=1

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Changes only when the options or the source list change, so that everything
# is then rebuilt.
$(FLAGS_STAMP): FORCE | $(BUILD_DIR)
	@printf '%s\n' '$(CC) $(CFLAGS) $(LDFLAGS) $(SRCS)' | cmp -s - $@ || \
	 printf '%s\n' '$(CC) $(CFLAGS) $(LDFLAGS) $(SRCS)' > $@

ifneq ($(VARIANT_DIR),)
$(BUILD_DIR)/%.o: $(VARIANT_DIR)/%.c $(FLAGS_STAMP) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@
endif

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c $(FLAGS_STAMP) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%: $(TEST_DIR)/%.c $(OBJS) $(FLAGS_STAMP) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(OBJS) -o $@ $(LDFLAGS)


$(STATIC_LIB): $(OBJS)
	rm -f $@
	ar rcs $@ $^

lib: $(BUILD_DIR) $(STATIC_LIB)

clean:
	rm -rf $(BUILD_DIR)

# make -s print-NAME prints a setting, for test/run_variants.sh and linearcheck.
print-%:
	@echo '$($*)'

-include $(OBJS:.o=.d)