#include "hal/sd.h"
#include "hal/usb_msc.h"

enum { WAIT_CBW, SEND_DATA, DRAIN_DATA, SEND_CSW, NEED_RESET };

static struct {
    uint32_t tag, residue, lba, data_left;
    unsigned offset;
    uint8_t state, status, sense, asc, ascq;
    uint8_t reading, short_packet, ejected;
    uint8_t buffer[512];
} msc __attribute__((section(".psram_bss"), aligned(4)));

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t le32(const uint8_t *p)
{
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

static void put32(uint8_t *p, uint32_t value, int big_endian)
{
    for (unsigned i = 0; i < 4u; i++) p[big_endian ? 3u - i : i] = (uint8_t)(value >> (8u * i));
}

static void fail(uint8_t key, uint8_t asc, uint8_t ascq)
{
    msc.status = 1u;
    msc.sense = key;
    msc.asc = asc;
    msc.ascq = ascq;
}

static uint32_t media_blocks(void)
{
    return msc.ejected ? 0u : sd_export_blocks();
}

void usb_msc_reset(void)
{
    msc.state = WAIT_CBW;
    msc.sense = msc.asc = msc.ascq = msc.ejected = 0u;
}

static void response(const uint8_t *data, unsigned length, unsigned allocation)
{
    if (length > allocation) length = allocation;
    for (unsigned i = 0; i < length; i++) msc.buffer[i] = data[i];
    msc.data_left = length;
}

static void read_blocks(uint32_t lba, uint32_t count)
{
    uint32_t blocks = media_blocks();
    if (!blocks) fail(2u, 0x3Au, 0u);
    else if (count == 0u) return;
    else if (lba >= blocks || count > blocks - lba) fail(5u, 0x21u, 0u);
    else if (count > UINT32_MAX / 512u) fail(5u, 0x24u, 0u);
    else {
        msc.lba = lba;
        msc.offset = 512u;
        msc.data_left = count * 512u;
        msc.reading = 1u;
    }
}

static void scsi_command(const uint8_t *c, unsigned size)
{
    static const uint8_t inquiry[] = {
        0, 0x80, 4, 2, 31, 0, 0, 0,
        'L','A','V','A',' ',' ',' ',' ',
        'S','D',' ','C','a','r','d',' ','R','e','a','d','e','r',' ',' ',
        '0','0','0','1'
    };
    static const uint8_t vpd_pages[] = {0, 0, 0, 3, 0, 0x80, 0xB0};
    /* Small requests fit the polled full-speed endpoint's service budget. */
    static const uint8_t limits[64] = {0, 0xB0, 0, 60, [11] = 32};
    static const uint8_t serial[] = {0, 0x80, 0, 4, '0', '0', '0', '1'};
    static const uint8_t modes6[] = {3, 0, 0x80, 0};
    static const uint8_t modes10[] = {0, 6, 0, 0x80, 0, 0, 0, 0};
    static const uint8_t luns[] = {0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    unsigned min = c[0] == 0xA0u || c[0] == 0xA8u || c[0] == 0xAAu ? 12u :
                   (c[0] >= 0x20u ? 10u : 6u);
    if (size < min) { fail(5u, 0x24u, 0u); return; }

    switch (c[0]) {
    case 0x00: /* TEST UNIT READY */
        if (!media_blocks()) fail(2u, 0x3Au, 0u);
        break;
    case 0x03: { /* REQUEST SENSE */
        uint8_t sense[18] = {0x70, 0, msc.sense, 0, 0, 0, 0, 10, 0, 0, 0, 0, msc.asc, msc.ascq};
        response(sense, sizeof(sense), c[4]);
        msc.sense = msc.asc = msc.ascq = 0u;
        break;
    }
    case 0x12: /* INQUIRY */
        if ((c[1] & 1u) == 0u && c[2] == 0u) response(inquiry, sizeof(inquiry), c[4]);
        else if ((c[1] & 1u) && c[2] == 0u) response(vpd_pages, sizeof(vpd_pages), c[4]);
        else if ((c[1] & 1u) && c[2] == 0x80u) response(serial, sizeof(serial), c[4]);
        else if ((c[1] & 1u) && c[2] == 0xB0u) response(limits, sizeof(limits), c[4]);
        else fail(5u, 0x24u, 0u);
        break;
    case 0x1A: response(modes6, sizeof(modes6), c[4]); break;
    case 0x5A: response(modes10, sizeof(modes10), ((unsigned)c[7] << 8) | c[8]); break;
    case 0x1B: /* START STOP UNIT: software eject until START or reconnect */
        if (c[4] & 1u) msc.ejected = 0u;
        else if (c[4] & 2u) msc.ejected = 1u;
        break;
    case 0x1E: /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x35: /* SYNCHRONIZE CACHE */
        break;
    case 0x23: /* READ FORMAT CAPACITIES */
    case 0x25: { /* READ CAPACITY(10) */
        uint32_t blocks = media_blocks();
        if (!blocks) { fail(2u, 0x3Au, 0u); break; }
        if (c[0] == 0x23u) {
            uint8_t cap[12] = {0, 0, 0, 8, 0, 0, 0, 0, 2, 0, 2, 0};
            put32(cap + 4, blocks, 1);
            response(cap, sizeof(cap), ((unsigned)c[7] << 8) | c[8]);
        } else {
            uint8_t cap[8];
            put32(cap, blocks - 1u, 1);
            put32(cap + 4, 512u, 1);
            response(cap, sizeof(cap), sizeof(cap));
        }
        break;
    }
    case 0x08: read_blocks((((uint32_t)c[1] & 31u) << 16) | ((uint32_t)c[2] << 8) | c[3],
                          c[4] ? c[4] : 256u); break;
    case 0x28: read_blocks(be32(c + 2), ((uint32_t)c[7] << 8) | c[8]); break;
    case 0xA8: read_blocks(be32(c + 2), be32(c + 6)); break;
    case 0x0A: case 0x2A: case 0xAA: case 0x8A: case 0x04:
        fail(7u, 0x27u, 0u); /* DATA PROTECT, WRITE PROTECTED */
        break;
    case 0xA0: response(luns, sizeof(luns), be32(c + 6)); break;
    default: fail(5u, 0x20u, 0u); break;
    }
}

int usb_msc_out(const uint8_t *data, unsigned size)
{
    if (msc.state == DRAIN_DATA) {
        unsigned remaining = msc.residue - msc.offset;
        if (size > remaining) msc.status = 2u;
        if (size >= remaining || size < 64u) msc.state = SEND_CSW;
        else msc.offset += size;
        /* Rejected writes process no data, so CSW residue stays unchanged. */
        return 0;
    }
    if (msc.state != WAIT_CBW || size != 31u || le32(data) != 0x43425355u ||
        (data[12] & 0x7Fu) != 0u || data[13] != 0u || data[14] == 0u || data[14] > 16u) {
        msc.state = NEED_RESET;
        return -1;
    }
    msc.tag = le32(data + 4);
    msc.residue = le32(data + 8);
    msc.data_left = 0u;
    msc.offset = 0u;
    msc.status = msc.reading = msc.short_packet = 0u;
    scsi_command(data + 15, data[14]);
    if (!msc.residue) {
        if (msc.data_left) msc.status = 2u;
        msc.state = SEND_CSW;
    } else if ((data[12] & 0x80u) != 0u) {
        if (msc.data_left > msc.residue) {
            msc.data_left = msc.residue;
            msc.status = 2u;
        }
        msc.state = SEND_DATA;
    } else {
        if (msc.status == 0u) msc.status = 2u;
        msc.offset = 0u;
        msc.state = DRAIN_DATA;
    }
    return 0;
}

int usb_msc_in(uint8_t data[64])
{
    if (msc.state == SEND_DATA) {
        if (msc.reading && msc.data_left && msc.offset == 512u) {
            int rc = sd_export_read(msc.lba, msc.buffer);
            if (rc == SD_IO_BUSY) return -1;
            if (rc != 0) {
                fail(3u, 0x11u, 0u);
                msc.data_left = 0u;
            } else {
                msc.lba++;
            }
            msc.offset = 0u;
        }
        if (msc.data_left) {
            unsigned size = msc.data_left > 64u ? 64u : (unsigned)msc.data_left;
            for (unsigned i = 0; i < size; i++) data[i] = msc.buffer[msc.offset++];
            msc.residue -= size;
            msc.data_left -= size;
            msc.short_packet = size < 64u;
            return (int)size;
        }
        msc.state = SEND_CSW;
        if (msc.residue && !msc.short_packet) return 0;
    }
    if (msc.state != SEND_CSW) return -1;
    put32(data, 0x53425355u, 0);
    put32(data + 4, msc.tag, 0);
    put32(data + 8, msc.residue, 0);
    data[12] = msc.status;
    msc.state = msc.status == 2u ? NEED_RESET : WAIT_CBW;
    return 13;
}
