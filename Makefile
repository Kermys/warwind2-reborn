CXX ?= i686-w64-mingw32-g++
CXXFLAGS = -O2 -Wall -Wextra -Werror -std=c++17 -Iinclude -DWIN32_LEAN_AND_MEAN -DNOMINMAX
LDFLAGS = -shared -static-libgcc -static-libstdc++ -Wl,--enable-stdcall-fixup -Wl,--kill-at

TARGET = build/dsound.dll
SRCS = src/dllmain.cpp src/patches.cpp src/widescreen.cpp

all: $(TARGET)

$(TARGET): $(SRCS) src/dsound.def include/ww2reborn.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(SRCS) src/dsound.def -o $(TARGET) $(LDFLAGS) -luser32 -lgdi32 -lkernel32

test: $(TARGET)
	python3 tests/verify_mod.py --dll $(TARGET) --src src

clean:
	rm -rf build

.PHONY: all test clean
