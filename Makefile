# Janus - cross-platform reverse proxy and gateway.
# GNU Make + Clang + C11.
#
# Common targets:
#   make            debug build
#   make release    optimized build
#   make test       build and run unit tests
#   make check      formatting + tests + AddressSanitizer
#   make asan       tests under AddressSanitizer
#   make help       list all targets
#
# Overrides: CC, CFLAGS, CPPFLAGS, LDFLAGS, LDLIBS, PROFILE, WERROR=0.

ifeq ($(OS),Windows_NT)
  SHELL               := cmd.exe
  EXE                 := .exe
  NULL                := NUL
  to_win               = $(subst /,\,$(1))
  MKDIR_P              = if not exist "$(call to_win,$(1))" mkdir "$(call to_win,$(1))"
  RM_RF                = if exist "$(call to_win,$(1))" rmdir /s /q "$(call to_win,$(1))"
  RM_F                 = if exist "$(call to_win,$(1))" del /q "$(call to_win,$(1))"
  COPY                 = copy /Y
  PLATFORM_CFLAGS      := -D_WIN32_WINNT=0x0601 -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS
  PLATFORM_LIBS        := -lws2_32
else
  EXE                 :=
  NULL                := /dev/null
  to_win               = $(1)
  MKDIR_P              = mkdir -p "$(1)"
  RM_RF                = rm -rf "$(1)"
  RM_F                 = rm -f "$(1)"
  COPY                 = cp -f
  PLATFORM_CFLAGS      := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -pthread
  PLATFORM_LIBS        := -pthread
endif

ifeq ($(origin CC),default)
  CC := clang
endif
CLANG_FORMAT ?= clang-format
CLANG_TIDY   ?= clang-tidy
PROFILE   ?= debug
FUZZ_TIME ?= 60
TLS       ?= 0
PYTHON    ?= python

TLS_SRC := src/platform/tls.c
TLS_TEST_SRC := tests/test_tls.c
ifeq ($(TLS),1)
  TLS_CPPFLAGS := -DJANUS_TLS=1
  ifeq ($(OS),Windows_NT)
    OPENSSL_DIR ?= C:/Program Files/OpenSSL-Win64
    TLS_CPPFLAGS += -I"$(OPENSSL_DIR)/include"
    TLS_LIBS := "$(OPENSSL_DIR)/lib/VC/x64/MD/libssl.lib" "$(OPENSSL_DIR)/lib/VC/x64/MD/libcrypto.lib" -lcrypt32
  else
    TLS_CPPFLAGS += $(shell pkg-config --cflags openssl 2>/dev/null)
    TLS_LIBS := $(shell pkg-config --libs openssl 2>/dev/null || echo "-lssl -lcrypto")
  endif
else
  TLS_CPPFLAGS :=
  TLS_LIBS :=
endif

GIT_VERSION := $(shell git describe --tags --always --dirty 2>$(NULL))
ifeq ($(strip $(GIT_VERSION)),)
  GIT_VERSION := dev
endif

CLANG_RESOURCE_DIR := $(subst \,/,$(shell $(CC) -print-resource-dir 2>$(NULL)))
ifeq ($(OS),Windows_NT)
  ASAN_RUNTIME_DIR := $(call to_win,$(CLANG_RESOURCE_DIR))\lib\windows
  ASAN_PATH_SET    = set "PATH=$(ASAN_RUNTIME_DIR);%PATH%" &&
else
  ASAN_RUNTIME_DIR :=
  ASAN_PATH_SET    =
endif

BUILD_DIR := build/$(PROFILE)
BIN       := $(BUILD_DIR)/janus$(EXE)
TEST_BIN  := $(BUILD_DIR)/janus_tests$(EXE)

LIB_SRC := \
  src/version.c \
  src/cli.c \
  src/core/error.c \
  src/core/log.c \
  src/core/mem_pool.c \
  src/core/buffer.c \
  src/core/deadline.c \
  src/platform/net.c \
  src/platform/poll.c \
  src/platform/io.c \
  src/platform/thread.c \
  src/http/h2.c \
  src/http/h2_conn.c \
  src/http/h2_request.c \
  src/http/h2_response.c \
  src/http/h2_dispatch.c \
  src/http/h2_serve.c \
  src/http/h2_client.c \
  src/http/h2_client_async.c \
  src/http/status.c \
  src/http/limits.c \
  src/http/method.c \
  src/http/headers.c \
  src/http/uri.c \
  src/http/request.c \
  src/http/parser.c \
  src/http/body.c \
  src/http/response.c \
  src/config/json.c \
  src/config/config.c \
  src/config/caddyfile.c \
  src/http/router.c \
  src/http/proxy.c \
  src/http/connection.c \
  src/http/connection_async.c \
  src/server/server.c \
  src/server/master.c \
  src/server/worker_conn.c \
  src/server/metrics.c

ifeq ($(TLS),1)
  LIB_SRC += $(TLS_SRC)
endif

APP_SRC := src/main.c

TEST_SRC := \
  tests/http_test_util.c \
  tests/test_main.c \
  tests/test_error.c \
  tests/test_cli.c \
  tests/test_mem_pool.c \
  tests/test_buffer.c \
  tests/test_net_io.c \
  tests/test_thread.c \
  tests/test_deadline.c \
  tests/test_h2.c \
  tests/test_h2_conn.c \
  tests/test_h2_request.c \
  tests/test_h2_response.c \
  tests/test_h2_dispatch.c \
  tests/test_h2_serve.c \
  tests/test_h2_client.c \
  tests/test_http_headers.c \
  tests/test_http_uri.c \
  tests/test_http_parser.c \
  tests/test_http_body.c \
  tests/test_http_response.c \
  tests/test_http_hostile.c \
  tests/test_json.c \
  tests/test_config.c \
  tests/test_caddyfile.c \
  tests/test_router.c \
  tests/test_connection.c \
  tests/test_metrics.c

ifeq ($(TLS),1)
  TEST_SRC += $(TLS_TEST_SRC)
endif

FUZZ_HTTP1_SRC := tests/fuzz/fuzz_http_parser.c
FUZZ_JSON_SRC := tests/fuzz/fuzz_json.c
FUZZ_HPACK_SRC := tests/fuzz/fuzz_hpack.c
FUZZ_H2_SRC := tests/fuzz/fuzz_h2_conn.c

HEADERS := $(wildcard include/janus/*.h include/janus/core/*.h include/janus/http/*.h \
             include/janus/config/*.h include/janus/platform/*.h tests/*.h)
ALL_CODE := $(LIB_SRC) $(APP_SRC) $(TEST_SRC) $(FUZZ_HTTP1_SRC) $(FUZZ_JSON_SRC) \
            $(FUZZ_HPACK_SRC) $(FUZZ_H2_SRC) $(TLS_SRC) $(TLS_TEST_SRC) $(HEADERS)

LIB_OBJ  := $(patsubst %.c,$(BUILD_DIR)/obj/%.o,$(LIB_SRC))
APP_OBJ  := $(patsubst %.c,$(BUILD_DIR)/obj/%.o,$(APP_SRC))
TEST_OBJ := $(patsubst %.c,$(BUILD_DIR)/obj/%.o,$(TEST_SRC))
DEPS     := $(LIB_OBJ:.o=.d) $(APP_OBJ:.o=.d) $(TEST_OBJ:.o=.d)

CPPFLAGS += -Iinclude -Isrc $(PLATFORM_CFLAGS) $(TLS_CPPFLAGS) -DJANUS_VERSION=\"$(GIT_VERSION)\"

WARNINGS := \
  -Wall -Wextra -Wpedantic -Wshadow \
  -Wconversion -Wsign-conversion -Wformat=2 \
  -Wnull-dereference -Wdouble-promotion -Wimplicit-fallthrough \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wundef \
  -Werror=return-type

ifeq ($(WERROR),0)
else
  WARNINGS += -Werror
endif

CFLAGS += -std=c11 $(WARNINGS) -MMD -MP -fno-common

ifeq ($(OS),Windows_NT)
  ASAN_SAN := -fsanitize=address
else
  ASAN_SAN := -fsanitize=address,undefined -fno-sanitize-recover=all
endif

ifeq ($(PROFILE),debug)
  CFLAGS  += -O0 -g3 -fno-omit-frame-pointer -DJANUS_DEBUG=1
else ifeq ($(PROFILE),release)
  CFLAGS  += -O2 -DNDEBUG -fstack-protector-strong
  LDFLAGS += -fstack-protector-strong
ifneq ($(OS),Windows_NT)
  CFLAGS  += -fPIE -fvisibility=hidden -D_FORTIFY_SOURCE=2
  LDFLAGS += -pie -Wl,-z,relro,-z,now -Wl,-z,noexecstack
endif
else ifeq ($(PROFILE),asan)
  CFLAGS  += -O1 -g -fno-omit-frame-pointer -DJANUS_DEBUG=1 $(ASAN_SAN)
  LDFLAGS += $(ASAN_SAN)
else ifeq ($(PROFILE),ubsan)
ifeq ($(OS),Windows_NT)
  $(error PROFILE=ubsan is not supported by the current Windows target; use PROFILE=asan)
endif
  CFLAGS  += -O1 -g -fsanitize=undefined -fno-sanitize-recover=all
  LDFLAGS += -fsanitize=undefined
else ifeq ($(PROFILE),tsan)
ifeq ($(OS),Windows_NT)
  $(error PROFILE=tsan is not supported by the current Windows target)
endif
  CFLAGS  += -O1 -g -fsanitize=thread
  LDFLAGS += -fsanitize=thread
else ifeq ($(PROFILE),coverage)
  CFLAGS  += -O0 -g --coverage
  LDFLAGS += --coverage
else
  $(error Unknown PROFILE '$(PROFILE)')
endif

LDLIBS += $(PLATFORM_LIBS) $(TLS_LIBS)

.PHONY: all debug release asan ubsan tsan coverage test check integration fuzz-http1 fuzz-json fuzz-hpack fuzz-h2 fuzz-smoke \
        format format-check lint analyze clean distclean help install uninstall version examples

all: $(BIN)

debug release:
	@$(MAKE) --no-print-directory PROFILE=$@ all

asan coverage:
	@$(MAKE) --no-print-directory PROFILE=$@ test

ifeq ($(OS),Windows_NT)
ubsan tsan:
	@echo "[skip] $@ is not supported by the current Windows target; use 'make asan'."
else
ubsan tsan:
	@$(MAKE) --no-print-directory PROFILE=$@ test
endif

$(BUILD_DIR)/obj/%.o: %.c
	@$(call MKDIR_P,$(@D))
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BIN): $(APP_OBJ) $(LIB_OBJ)
	@$(call MKDIR_P,$(@D))
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

$(TEST_BIN): $(TEST_OBJ) $(LIB_OBJ)
	@$(call MKDIR_P,$(@D))
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

test: $(TEST_BIN)
	@$(ASAN_PATH_SET)$(call to_win,$(TEST_BIN))

check: format-check test asan

integration: $(BIN)
	@$(PYTHON) -m unittest discover -s tests/integration -p "test_*.py" -v

format:
	$(CLANG_FORMAT) -i $(ALL_CODE)

format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(ALL_CODE)

lint:
	$(CLANG_TIDY) $(LIB_SRC) $(APP_SRC) -- $(CPPFLAGS) -std=c11

analyze:
	$(CC) --analyze $(CPPFLAGS) -std=c11 $(LIB_SRC) $(APP_SRC)

fuzz-http1:
ifeq ($(OS),Windows_NT)
	@echo "[skip] libFuzzer is not supported by the current Windows target."
else
	@$(call MKDIR_P,build/fuzz/corpus/http)
	@cp -f tests/fuzz/corpus/http/* build/fuzz/corpus/http/
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=fuzzer,address $(LIB_SRC) $(FUZZ_HTTP1_SRC) \
		-o build/fuzz/janus_fuzz_http1 $(LDLIBS)
	./build/fuzz/janus_fuzz_http1 build/fuzz/corpus/http -dict=tests/fuzz/dictionaries/http.dict -max_total_time=$(FUZZ_TIME)
endif

fuzz-json:
ifeq ($(OS),Windows_NT)
	@echo "[skip] libFuzzer is not supported by the current Windows target."
else
	@$(call MKDIR_P,build/fuzz/corpus/json)
	@cp -f tests/fuzz/corpus/json/* build/fuzz/corpus/json/
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=fuzzer,address $(LIB_SRC) $(FUZZ_JSON_SRC) \
		-o build/fuzz/janus_fuzz_json $(LDLIBS)
	./build/fuzz/janus_fuzz_json build/fuzz/corpus/json -dict=tests/fuzz/dictionaries/json.dict -max_total_time=$(FUZZ_TIME)
endif

fuzz-hpack:
ifeq ($(OS),Windows_NT)
	@echo "[skip] libFuzzer is not supported by the current Windows target."
else
	@$(call MKDIR_P,build/fuzz/corpus/hpack)
	@cp -f tests/fuzz/corpus/hpack/* build/fuzz/corpus/hpack/
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=fuzzer,address $(LIB_SRC) $(FUZZ_HPACK_SRC) \
		-o build/fuzz/janus_fuzz_hpack $(LDLIBS)
	./build/fuzz/janus_fuzz_hpack build/fuzz/corpus/hpack -dict=tests/fuzz/dictionaries/hpack.dict -max_total_time=$(FUZZ_TIME)
endif

fuzz-h2:
ifeq ($(OS),Windows_NT)
	@echo "[skip] libFuzzer is not supported by the current Windows target."
else
	@$(call MKDIR_P,build/fuzz/corpus/h2)
	@cp -f tests/fuzz/corpus/h2/* build/fuzz/corpus/h2/ 2>/dev/null || true
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=fuzzer,address $(LIB_SRC) $(FUZZ_H2_SRC) \
		-o build/fuzz/janus_fuzz_h2 $(LDLIBS)
	./build/fuzz/janus_fuzz_h2 build/fuzz/corpus/h2 -dict=tests/fuzz/dictionaries/h2.dict -max_total_time=$(FUZZ_TIME)
endif

fuzz-smoke:
	@$(MAKE) --no-print-directory fuzz-http1 FUZZ_TIME=20
	@$(MAKE) --no-print-directory fuzz-json FUZZ_TIME=20
	@$(MAKE) --no-print-directory fuzz-hpack FUZZ_TIME=20
	@$(MAKE) --no-print-directory fuzz-h2 FUZZ_TIME=20

PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin

install: $(BIN)
	@$(call MKDIR_P,$(BINDIR))
	$(COPY) "$(call to_win,$(BIN))" "$(call to_win,$(BINDIR)/janus$(EXE))"

uninstall:
	@$(call RM_F,$(BINDIR)/janus$(EXE))

clean:
	@$(call RM_RF,build)

distclean: clean

version:
	@echo $(GIT_VERSION)

examples:
	@echo "Configuration examples will live in examples/ once the config layer lands."

help:
	@echo "Janus build targets"
	@echo "  all            build $(BIN)"
	@echo "  debug          build with -O0 -g3"
	@echo "  release        build with -O2 and hardening"
	@echo "  test           build and run unit tests"
	@echo "  integration    run the black-box Python integration suite"
	@echo "  asan           run tests with AddressSanitizer"
	@echo "  ubsan          run tests with UndefinedBehaviorSanitizer (POSIX)"
	@echo "  tsan           run tests with ThreadSanitizer (POSIX)"
	@echo "  coverage       run tests with coverage instrumentation"
	@echo "  check          format-check + test + asan"
	@echo "  format         apply clang-format"
	@echo "  format-check   verify clang-format"
	@echo "  lint           run clang-tidy"
	@echo "  analyze        run the Clang static analyzer"
	@echo "  fuzz-http1     run the HTTP parser libFuzzer harness (POSIX)"
	@echo "  fuzz-json      run the JSON parser libFuzzer harness (POSIX)"
	@echo "  fuzz-hpack     run the HTTP/2 HPACK libFuzzer harness (POSIX)"
	@echo "  fuzz-h2        run the HTTP/2 frame/state libFuzzer harness (POSIX)"
	@echo "  fuzz-smoke     run the fuzz harnesses for 20s each"
	@echo "  install        install $(BIN) into $(BINDIR)"
	@echo "  clean          remove build/"
	@echo "  version        print the embedded version"
	@echo "  TLS=1          build optional OpenSSL client TLS support"

-include $(DEPS)
