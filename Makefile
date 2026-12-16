CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra
build/test_kv: tests/test_kv.cpp src/kv.cpp src/kv.hpp
	mkdir -p build && $(CXX) $(CXXFLAGS) tests/test_kv.cpp src/kv.cpp -o $@
build/bench: src/bench.cpp src/kv.cpp src/kv.hpp
	mkdir -p build && $(CXX) $(CXXFLAGS) src/bench.cpp src/kv.cpp -o $@
test: build/test_kv
	./build/test_kv
bench: build/bench
	./build/bench
clean:
	rm -rf build
