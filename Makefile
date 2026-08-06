BUILD_DIR ?= build
BUILD_TYPE ?= Release
SANITIZER ?=
IMAGE_NAME ?= cppkv
IMAGE_TAG ?= latest

SOURCES := $(shell find src tests -name '*.cpp' -o -name '*.h')

.PHONY: lint build test package clean

lint:
	clang-format --dry-run --Werror $(SOURCES)
	cmake -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Debug > /dev/null
	clang-tidy -p $(BUILD_DIR) $(shell find src -name '*.cpp')

build:
	cmake -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) -DCPPKV_SANITIZER=$(SANITIZER)
	cmake --build $(BUILD_DIR) -j

test: build
	ctest --test-dir $(BUILD_DIR) --output-on-failure

package:
	docker build -t $(IMAGE_NAME):$(IMAGE_TAG) .

clean:
	rm -rf $(BUILD_DIR)
