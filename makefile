BUILD ?= build
CONFIG ?= Release

.PHONY: build test clean

build:
	cmake -B $(BUILD) -DCMAKE_BUILD_TYPE=$(CONFIG)
	cmake --build $(BUILD) -j

test: build
	ctest --test-dir $(BUILD) --output-on-failure

clean:
	rm -rf $(BUILD)
