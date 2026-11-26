// Runs entirely in RP2040 SRAM. No flash erase/program API is used.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "pico/unique_id.h"
#include "pico/bootrom.h"
#include "hardware/structs/io_qspi.h"
#include "hardware/structs/ssi.h"
#include "hardware/watchdog.h"
#include "hardware/sync.h"

static uint8_t jedec[4];
static uint32_t flash_size;
static char unique_id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];

// Read-only SSI transaction, adapted from Pico SDK hardware_flash/flash.c
// (Raspberry Pi Trading Ltd., BSD-3-Clause). That SDK function is deliberately
// excluded from PICO_NO_FLASH builds, so the RAM utility uses this small subset.
static void flash_read_command(const uint8_t *tx, uint8_t *rx, size_t size) {
    rom_connect_internal_flash_fn connect = (rom_connect_internal_flash_fn)rom_func_lookup_inline(ROM_FUNC_CONNECT_INTERNAL_FLASH);
    rom_flash_exit_xip_fn exit_xip = (rom_flash_exit_xip_fn)rom_func_lookup_inline(ROM_FUNC_FLASH_EXIT_XIP);
    rom_flash_flush_cache_fn flush = (rom_flash_flush_cache_fn)rom_func_lookup_inline(ROM_FUNC_FLASH_FLUSH_CACHE);
    rom_flash_enter_cmd_xip_fn enter_xip = (rom_flash_enter_cmd_xip_fn)rom_func_lookup_inline(ROM_FUNC_FLASH_ENTER_CMD_XIP);
    connect();
    exit_xip();
    hw_write_masked(&io_qspi_hw->io[1].ctrl,
                   IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_VALUE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_LSB,
                   IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_BITS);
    size_t sending = size, receiving = size;
    while (sending || receiving) {
        uint32_t flags = ssi_hw->sr;
        if ((flags & SSI_SR_TFNF_BITS) && sending && receiving - sending < 14) {
            ssi_hw->dr0 = *tx++;
            --sending;
        }
        if ((flags & SSI_SR_RFNE_BITS) && receiving) {
            *rx++ = (uint8_t)ssi_hw->dr0;
            --receiving;
        }
    }
    hw_write_masked(&io_qspi_hw->io[1].ctrl,
                   IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_VALUE_HIGH << IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_LSB,
                   IO_QSPI_GPIO_QSPI_SS_CTRL_OUTOVER_BITS);
    flush();
    enter_xip();
}

static uint32_t crc32(const uint8_t *p, uint32_t length) {
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0; i < length; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void command(const char *line) {
    if (!strcmp(line, "INFO")) {
        printf("INFO 1 %s %02X%02X%02X %lu\n", unique_id,
               jedec[1], jedec[2], jedec[3], (unsigned long)flash_size);
    } else if (!strcmp(line, "REBOOT")) {
        puts("REBOOT OK");
        stdio_flush();
        sleep_ms(200);
        watchdog_reboot(0, 0, 10);
        while (true) tight_loop_contents();
    } else {
        unsigned long offset, length;
        char extra;
        if (sscanf(line, "READ %lu %lu %c", &offset, &length, &extra) != 2 ||
            !flash_size || length == 0 || length > 4096 ||
            offset >= flash_size || length > flash_size - offset) {
            puts("ERROR invalid request");
            return;
        }
        const uint8_t *data = (const uint8_t *)(0x10000000u + (uint32_t)offset);
        printf("DATA %lu %lu %08lX\n", offset, length,
               (unsigned long)crc32(data, (uint32_t)length));
        // Raw bytes; CRLF translation is explicitly disabled at build and runtime.
        fwrite(data, 1, length, stdout);
        putchar('\n');
    }
    stdio_flush();
}

int main(void) {
    // Initialize generic 03h XIP after each read-only flash identification command.
    uint8_t request[4] = {0x9f, 0, 0, 0};
    uint32_t irq = save_and_disable_interrupts();
    flash_read_command(request, jedec, sizeof(request));
    uint8_t uid_request[13] = {0x4b};
    uint8_t uid_reply[13];
    flash_read_command(uid_request, uid_reply, sizeof(uid_request));
    restore_interrupts(irq);
    if (jedec[1] != 0 && jedec[1] != 0xff && jedec[3] >= 20 && jedec[3] <= 24)
        flash_size = 1u << jedec[3];
    for (unsigned i = 0; i < 8; ++i) sprintf(unique_id + 2 * i, "%02X", uid_reply[5 + i]);
    stdio_init_all();
    stdio_set_translate_crlf(&stdio_usb, false);
    setvbuf(stdout, NULL, _IONBF, 0);
    char line[96];
    size_t used = 0;
    bool discard = false;
    while (true) {
        int ch = getchar_timeout_us(1000);
        if (ch == PICO_ERROR_TIMEOUT) continue;
        if (ch == '\r') continue;
        if (ch == '\n') {
            if (discard) puts("ERROR line too long");
            else { line[used] = 0; command(line); }
            used = 0;
            discard = false;
        } else if (ch < 32 || ch > 126 || used == sizeof(line) - 1) {
            discard = true;
        } else if (!discard) line[used++] = (char)ch;
    }
}
