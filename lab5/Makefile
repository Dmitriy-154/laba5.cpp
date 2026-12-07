CXX ?= g++
CPPFLAGS := -Iinclude
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic
LDLIBS := -pthread
RPATH := -Wl,-rpath,'$$ORIGIN'
HEADERS := $(wildcard include/*.h)

.PHONY: all test clean
all: build/race_console build/horse

build:
	mkdir -p build

build/librace.so: src/race_session.cpp src/options.cpp $(HEADERS) | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fPIC -shared src/race_session.cpp src/options.cpp $(LDLIBS) -o $@

build/race_console: src/race_console.cpp src/console_main.cpp build/librace.so $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/race_console.cpp src/console_main.cpp -Lbuild -lrace $(RPATH) $(LDLIBS) -o $@

build/horse: src/horse.cpp src/horse_main.cpp build/librace.so $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) src/horse.cpp src/horse_main.cpp -Lbuild -lrace $(RPATH) $(LDLIBS) -o $@

build/tests: tests/tests.cpp build/librace.so $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) tests/tests.cpp -Lbuild -lrace $(RPATH) $(LDLIBS) -o $@

test: all build/tests
	./build/tests

clean:
	rm -rf build
