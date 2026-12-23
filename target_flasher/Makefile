CROSS_COMPILE ?= aarch64-none-elf-
CC      := $(CROSS_COMPILE)gcc
OBJDUMP := $(CROSS_COMPILE)objdump
SIZE    := $(CROSS_COMPILE)size

CFLAGS := -mcpu=cortex-a53 -mgeneral-regs-only -mstrict-align -ffreestanding -nostdlib \
          -Os -Wall -Wextra -Werror -fno-builtin -fno-stack-protector
LDFLAGS := -T linker.ld -nostdlib -Wl,--gc-sections -Wl,--build-id=none -Wl,-z,max-page-size=0x1000 -Wl,--no-warn-rwx-segments

QSPI_OBJS   := build/start.o build/main.o build/gqspi.o build/qspi_nor.o build/crc32.o
EMMC_OBJS   := build/start.o build/main_emmc.o build/sdhci.o build/emmc.o build/crc32.o
QSPI_TARGET := bin/k26_qspi_flasher.elf
EMMC_TARGET := bin/k26_emmc_flasher.elf

.PHONY: all clean

all: $(QSPI_TARGET) $(EMMC_TARGET)

build:
	mkdir -p build

bin:
	mkdir -p bin

build/start.o: src/start.S | build
	$(CC) $(CFLAGS) -c $< -o $@

build/%.o: src/%.c src/mailbox.h src/mailbox_emmc.h | build
	$(CC) $(CFLAGS) -c $< -o $@

$(QSPI_TARGET): $(QSPI_OBJS) linker.ld | bin
	$(CC) $(CFLAGS) $(QSPI_OBJS) $(LDFLAGS) -o $@
	$(SIZE) $@

$(EMMC_TARGET): $(EMMC_OBJS) linker.ld | bin
	$(CC) $(CFLAGS) $(EMMC_OBJS) $(LDFLAGS) -o $@
	$(SIZE) $@

clean:
	rm -rf build $(QSPI_TARGET) $(EMMC_TARGET)
