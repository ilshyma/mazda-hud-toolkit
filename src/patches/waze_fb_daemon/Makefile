CXX ?= g++
CXXFLAGS ?= -std=c++11 -O2 -Wall -Wextra -Wno-unused-function
LDFLAGS ?= -lm

M3TOOLCHAIN ?= ../../../m3-toolchain
ARM_TRIPLE  ?= arm-cortexa9_neon-linux-gnueabi
ARM_CXX     ?= $(M3TOOLCHAIN)/bin/$(ARM_TRIPLE)-g++
ARM_STRIP   ?= $(M3TOOLCHAIN)/bin/$(ARM_TRIPLE)-strip
ARM_SYSROOT ?= $(M3TOOLCHAIN)/$(ARM_TRIPLE)/sysroot

TARGET = waze-fb-daemon
ARM_TARGET = waze-fb-daemon-arm
SRCS = waze_fb_daemon.cpp
HDRS = waze_fb_ipc.h waze_fb_parser.h waze_digits.h

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS) $(LDFLAGS)

arm: $(ARM_TARGET)

$(ARM_TARGET): $(SRCS) $(HDRS)
	$(ARM_CXX) -std=c++11 -O2 -DNDEBUG --sysroot=$(ARM_SYSROOT) \
		-march=armv7-a -mtune=cortex-a9 -mfpu=neon \
		-D_GLIBCXX_USE_CXX11_ABI=0 \
		-static-libstdc++ -static-libgcc \
		-Wall -Wextra -Wno-unused-function \
		-o $@ $(SRCS) -lm -lrt
	$(ARM_STRIP) --strip-unneeded $@

clean:
	rm -f $(TARGET) $(ARM_TARGET)

.PHONY: all arm clean
