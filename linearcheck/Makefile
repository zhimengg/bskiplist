ROOT        = ..
INC_DIR     = $(ROOT)/include

# LAYOUT=path/to/layout.h tests that layout's library, and CONFIG=small the
# small configuration, as ../Makefile builds them.
LAYOUT      ?=
CONFIG      ?= default
# VARIANT=name tests that variant's library (see ../test/README.md).
VARIANT     ?=
ifneq ($(LAYOUT),)
    LAYOUT_ABS := $(abspath $(LAYOUT))
    ifneq ($(LAYOUT_ABS),$(abspath $(INC_DIR)/layout/baseline.h))
        LAYOUT_TAG = $(basename $(notdir $(LAYOUT)))
    endif
endif
ifeq ($(CONFIG),small)
    BUILD_DIR = $(ROOT)/build/$(or $(LAYOUT_TAG),baseline).small
else
    BUILD_DIR = $(ROOT)/build$(if $(LAYOUT_TAG),/$(LAYOUT_TAG))
endif
ifneq ($(VARIANT),)
    BUILD_DIR     = $(ROOT)/build/$(VARIANT)$(if $(filter small,$(CONFIG)),.small)
    SCAN_UNSORTED = $(shell $(MAKE) -s --no-print-directory -C $(ROOT) VARIANT=$(VARIANT) print-SCAN_UNSORTED)
endif

CGO_CFLAGS_VAL  = -I$(abspath $(INC_DIR))
CGO_LDFLAGS_VAL = -L$(abspath $(BUILD_DIR)) -lbskiplist -lpthread -lm

GO := $(shell command -v go 2>/dev/null)

.PHONY: all check clean tidy lib

all: check

lib:
	$(MAKE) -C $(ROOT) CONFIG=$(CONFIG) $(if $(LAYOUT),LAYOUT=$(LAYOUT_ABS)) $(if $(VARIANT),VARIANT=$(VARIANT))

tidy:
ifndef GO
	$(error "go not found, please install Go first")
endif
	@echo "--- Running go mod tidy ---"
	go mod tidy


check: tidy lib
	@echo "--- Running Linearizability Tests ---"
	CGO_CFLAGS="$(CGO_CFLAGS_VAL)" \
	CGO_LDFLAGS="$(CGO_LDFLAGS_VAL)" \
	BSL_SCAN_UNSORTED="$(SCAN_UNSORTED)" \
	$(GO) test -v -count=1 -timeout 120s ./...


clean:
ifndef GO
	@echo "go not found, skipping clean-testcache"
else
	$(GO) clean -testcache
endif