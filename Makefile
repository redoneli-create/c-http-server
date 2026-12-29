CC ?= gcc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2
LDFLAGS ?=

SRC = src/main.c src/net.c src/http.c src/cache.c src/util.c src/server.c

ifeq ($(OS),Windows_NT)
TARGET = httpd.exe
PYTHON ?= python
LDLIBS = -lws2_32
else
TARGET = httpd
PYTHON ?= python3
CFLAGS += -D_POSIX_C_SOURCE=200809L
LDLIBS =
endif

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)

test: $(TARGET)
	$(PYTHON) tests/test.py

clean:
	rm -f $(TARGET) *.o
	rm -rf tests/__pycache__

.PHONY: all test clean
