CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2 -Iinclude -D_DEFAULT_SOURCE -D_GNU_SOURCE

UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S),Darwin)
    # macOS XQuartz paths
    X11_INC ?= -I/opt/X11/include
    X11_LIB ?= -L/opt/X11/lib -lX11 -lpthread
else
    # Linux paths
    X11_INC ?= $(shell pkg-config --cflags x11 2>/dev/null || echo -I/usr/include)
    X11_LIB ?= $(shell pkg-config --libs x11 2>/dev/null || echo -lX11) -lpthread -lrt
endif

CFLAGS += $(X11_INC)
LDFLAGS += $(X11_LIB)

SRC_DIR = src
OBJ_DIR = obj
BIN = terminator

SRCS = $(SRC_DIR)/main.c \
       $(SRC_DIR)/x11_gui.c \
       $(SRC_DIR)/tab.c \
       $(SRC_DIR)/shell.c \
       $(SRC_DIR)/jobs.c \
       $(SRC_DIR)/history.c \
       $(SRC_DIR)/autocomplete.c \
       $(SRC_DIR)/multiwatch.c \
       $(SRC_DIR)/script.c \
       $(SRC_DIR)/config.c

OBJS = $(patsubst $(SRC_DIR)/%.c, $(OBJ_DIR)/%.o, $(SRCS))

.PHONY: all clean test run

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

TEST_BIN = tests/unit_tests
TEST_SRCS = tests/unit_tests.c \
            $(SRC_DIR)/history.c \
            $(SRC_DIR)/autocomplete.c \
            $(SRC_DIR)/script.c \
            $(SRC_DIR)/shell.c \
            $(SRC_DIR)/jobs.c \
            $(SRC_DIR)/tab.c \
            $(SRC_DIR)/config.c \
            $(SRC_DIR)/multiwatch.c

test: $(BIN) $(TEST_BIN)
	@./$(TEST_BIN)
	@chmod +x tests/run_all_tests.sh 2>/dev/null || true
	@if [ -f tests/run_all_tests.sh ]; then ./tests/run_all_tests.sh; fi

$(TEST_BIN): $(TEST_SRCS)
	$(CC) $(CFLAGS) $(TEST_SRCS) -o $@ $(LDFLAGS)

clean:
	rm -rf $(OBJ_DIR) $(BIN) $(TEST_BIN)

run: $(BIN)
	./$(BIN)
