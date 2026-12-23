CROSS_COMPILE ?= aarch64-none-elf-
CC      := $(CROSS_COMPILE)gcc
OBJDUMP := $(CROSS_COMPILE)objdump
SIZE    := $(CROSS_COMPILE)size

CFLAGS := -mcpu=cortex-a53 -mgeneral-regs-only -mstrict-align -ffreestanding -nostdlib \
          -Os -Wall -Wextra -Werror -fno-builtin -fno-stack-protector
LDFLAGS := -T linker.ld -nostdlib -Wl,--gc-sections -Wl,--build-id=none -Wl,-z,max-page-size=0x1000 -Wl,--no-warn-rwx-segments

SRCS_S := src/start.S
SRCS_C := src/main.c src/gqspi.c src/qspi_nor.c src/crc32.c
OBJS   := build/start.o build/main.o build/gqspi.o build/qspi_nor.o build/crc32.o
TARGET := bin/k26_qspi_flasher.elf

.PHONY: all clean

all: $(TARGET)

build:
	mkdir -p build

bin:
	mkdir -p bin

build/start.o: src/start.S | build
	$(CC) $(CFLAGS) -c $< -o $@

build/%.o: src/%.c src/mailbox.h | build
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET): $(OBJS) linker.ld | bin
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) -o $@
	$(SIZE) $@

clean:
	rm -rf build $(TARGET)
