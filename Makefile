CXX      ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic
LDLIBS   := -lz
SRC      := src/util.cpp src/liberty.cpp src/verilog.cpp src/sdc.cpp src/sta.cpp
OBJ      := $(SRC:src/%.cpp=build/%.o)

all: build/sta build/unit_tests

build/%.o: src/%.cpp src/*.h | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build/sta: $(OBJ) build/main.o
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)

build/unit_tests: $(OBJ) tests/unit_tests.cpp src/*.h | build
	$(CXX) $(CXXFLAGS) -Isrc tests/unit_tests.cpp $(OBJ) -o $@ $(LDLIBS)

build:
	mkdir -p build

test: build/unit_tests build/sta
	./build/unit_tests
	./tests/run_small.sh

sanitize:
	$(MAKE) clean
	$(MAKE) CXXFLAGS="-std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer" LDLIBS="-lz -fsanitize=address,undefined" test

# Static analysis (clang-tidy and cppcheck must be installed). useStlAlgorithm is a style
# suggestion (replace raw loops with std::algorithms) and is not enforced.
lint:
	clang-tidy --quiet $(SRC) src/main.cpp tests/unit_tests.cpp -- -std=c++17 -Isrc
	cppcheck --enable=warning,performance,portability,style --std=c++17 --check-level=exhaustive \
	  --suppress=useStlAlgorithm --error-exitcode=1 --quiet -Isrc src tests/unit_tests.cpp

clean:
	rm -rf build

.PHONY: all test sanitize lint clean
