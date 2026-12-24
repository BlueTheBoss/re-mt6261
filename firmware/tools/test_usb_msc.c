#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "hal/sd.h"
#include "hal/usb_msc.h"

static uint32_t blocks = 4096;
static uint32_t fail_lba = UINT32_MAX;
static int read_busy;
static uint32_t tag;
static uint8_t packet[64];

uint32_t sd_export_blocks(void) { return blocks; }

int sd_export_read(uint32_t lba, uint8_t *data)
{
    if (read_busy) return SD_IO_BUSY;
    if (lba == fail_lba) return -1;
    assert(lba < blocks);
    memset(data, (uint8_t)lba, 512);
    return 0;
}

static void put_le(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (i * 8));
}

static void command(const uint8_t *cdb, unsigned size, uint32_t length, int in)
{
    uint8_t cbw[31] = {'U', 'S', 'B', 'C'};
    put_le(cbw + 4, ++tag);
    put_le(cbw + 8, length);
    cbw[12] = in ? 0x80 : 0;
    cbw[14] = (uint8_t)size;
    memcpy(cbw + 15, cdb, size);
    assert(usb_msc_out(cbw, sizeof(cbw)) == 0);
}

static void status(unsigned result, uint32_t residue)
{
    uint8_t expected[13] = {'U', 'S', 'B', 'S'};
    put_le(expected + 4, tag);
    put_le(expected + 8, residue);
    expected[12] = (uint8_t)result;
    assert(usb_msc_in(packet) == 13);
    assert(memcmp(packet, expected, sizeof(expected)) == 0);
}

int main(void)
{
    usb_msc_reset();
    command((uint8_t[]){0x12, 0, 0, 0, 36, 0}, 6, 64, 1);
    assert(usb_msc_in(packet) == 36 && packet[1] == 0x80);
    status(0, 28);
    command((uint8_t[10]){0x25}, 10, 8, 1);
    assert(usb_msc_in(packet) == 8 && packet[2] == 15 && packet[3] == 255 && packet[6] == 2);
    status(0, 0);
    command((uint8_t[10]){0x28, 0, 0, 0, 0, 7, 0, 0, 2}, 10, 1024, 1);
    for (unsigned i = 0; i < 16; i++) {
        assert(usb_msc_in(packet) == 64);
        assert(packet[0] == 7 + i / 8 && packet[63] == packet[0]);
    }
    status(0, 0);

    command((uint8_t[10]){0x28, 0, 0, 0, 0, 9, 0, 0, 1}, 10, 512, 1);
    read_busy = 1;
    assert(usb_msc_in(packet) < 0); /* busy is a retry, not a failed read */
    read_busy = 0;
    for (unsigned i = 0; i < 8; i++) assert(usb_msc_in(packet) == 64);
    status(0, 0);

    command((uint8_t[10]){0x2A, 0, 0, 0, 0, 7, 0, 0, 1}, 10, 512, 0);
    for (unsigned i = 0; i < 8; i++) assert(usb_msc_out(packet, 64) == 0);
    status(1, 512);
    command((uint8_t[]){3, 0, 0, 0, 18, 0}, 6, 18, 1);
    assert(usb_msc_in(packet) == 18 && packet[2] == 7 && packet[12] == 0x27);
    status(0, 0);
    command((uint8_t[10]){0x28, 0, 0, 0, 16, 0, 0, 0, 1}, 10, 512, 1);
    assert(usb_msc_in(packet) == 0);
    status(1, 512);

    fail_lba = 8;
    command((uint8_t[10]){0x28, 0, 0, 0, 0, 7, 0, 0, 2}, 10, 1024, 1);
    for (unsigned i = 0; i < 8; i++) assert(usb_msc_in(packet) == 64);
    assert(usb_msc_in(packet) == 0);
    status(1, 512);
    assert(usb_msc_out(packet, 12) < 0);
    assert(usb_msc_in(packet) < 0);
    usb_msc_reset();
    blocks = 0;
    command((uint8_t[6]){0}, 6, 0, 0);
    status(1, 0);
    puts("USB mass storage transport tests passed");
    return 0;
}
