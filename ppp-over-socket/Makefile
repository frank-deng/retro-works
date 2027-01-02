CXX ?= g++
CXXFLAGS ?= -O2 -g -std=gnu++14 -Wall -Wextra
PKG_CONFIG ?= pkg-config
SLIRP_CFLAGS := $(shell $(PKG_CONFIG) --cflags slirp 2>/dev/null)
SLIRP_LIBS := $(shell $(PKG_CONFIG) --libs slirp 2>/dev/null || echo -lslirp)

SRCS := src/ppp_hdlc.cpp src/ppp_fsm.cpp src/ppp_lcp.cpp src/ppp_ipcp.cpp \
        src/ppp_auth.cpp src/ppp_server.cpp src/slirp_backend.cpp src/port_remap.cpp \
        src/terminal_login.cpp
TEST_SRCS := tests/test_ppp.cpp src/ppp_hdlc.cpp src/ppp_fsm.cpp src/ppp_lcp.cpp \
             src/ppp_ipcp.cpp src/ppp_auth.cpp src/port_remap.cpp \
             src/terminal_login.cpp

all: pppispd

pppispd: $(SRCS) src/main.cpp $(wildcard src/*.h)
	$(CXX) $(CXXFLAGS) $(SLIRP_CFLAGS) -o $@ $(SRCS) src/main.cpp $(SLIRP_LIBS)

test: tests/test_ppp
	./tests/test_ppp

tests/test_ppp: $(TEST_SRCS) $(wildcard src/*.h)
	$(CXX) $(CXXFLAGS) $(SLIRP_CFLAGS) -Isrc -o $@ $(TEST_SRCS)

clean:
	rm -f pppispd tests/test_ppp tests/*.o

.PHONY: all test clean
