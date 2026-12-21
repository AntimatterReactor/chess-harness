AM_CFLAGS = -std=c11 -Wall -Wextra -O2

bin_PROGRAMS = board harness
board_SOURCES = board.c
harness_SOURCES = main.c
harness_CFLAGS = $(AM_CFLAGS) $(CURL_CFLAGS) $(YYJSON_CFLAGS) -pthread
harness_LDADD = $(CURL_LIBS) $(YYJSON_LIBS)
harness_LDFLAGS = -pthread

TESTS = tests/board_test.sh tests/harness_test.sh
EXTRA_DIST = $(TESTS) tests/mock_server.py
