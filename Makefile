# Thin wrapper around CMake for people who type "make".
BUILD ?= build
TYPE  ?= Release
CMAKE ?= cmake

.PHONY: all configure test asan check install package clean

all: configure
	$(CMAKE) --build $(BUILD) --config $(TYPE) --parallel

configure:
	$(CMAKE) -S . -B $(BUILD) -DCMAKE_BUILD_TYPE=$(TYPE)

test: all
	ctest --test-dir $(BUILD) -C $(TYPE) --output-on-failure

asan:
	$(CMAKE) -S . -B $(BUILD)-asan -DCMAKE_BUILD_TYPE=Debug -DPF_SANITIZE=ON
	$(CMAKE) --build $(BUILD)-asan --parallel
	ctest --test-dir $(BUILD)-asan --output-on-failure

check:
	python3 scripts/check_hygiene.py
	python3 scripts/check_panel.py
	python3 tests/scripts_test.py

# make package PLATFORM=linux-x64
package: all
	python3 scripts/package.py --build $(BUILD) --platform $(PLATFORM)

install: all
	$(CMAKE) --install $(BUILD) --config $(TYPE)

clean:
	$(CMAKE) -E rm -rf $(BUILD) $(BUILD)-asan
