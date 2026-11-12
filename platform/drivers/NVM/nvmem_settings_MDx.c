/*
 * SPDX-FileCopyrightText: Copyright 2020-2026 OpenRTX Contributors
 * 
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "interfaces/nvmem.h"
#include <string.h>
#include "core/cps.h"
#include "core/crc.h"
#include "core/utils.h"
#include "flash.h"

/*
 * Data structures defining the memory layout used for saving and restore
 * of user settings and VFO configuration.
 */
typedef struct
{
    uint16_t   crc;
    settings_t settings;
    channel_t  vfoData;
}
__attribute__((packed)) dataBlock_t;

/*
 * The flags give room for 1024 blocks but the sector holds far fewer of them
 * (a block is ~200 bytes, the sector 128 KiB): size the array to what fits so
 * that the data never runs past the end of the flash.
 */
#define SETTINGS_SECTOR_SIZE 131072u
#define SETTINGS_NUM_BLOCKS  ((SETTINGS_SECTOR_SIZE - sizeof(uint32_t) * 33) / \
                              sizeof(dataBlock_t))

typedef struct
{
    uint32_t    magic;
    uint32_t    flags[32];
    dataBlock_t data[SETTINGS_NUM_BLOCKS];
}
__attribute__((packed)) memory_t;

static const uint32_t MEM_MAGIC   = 0x584E504F;    // "OPNX"
static const uint32_t baseAddress = 0x080E0000;
memory_t *memory = ((memory_t *) baseAddress);


/**
 * \internal
 * Utility function to find the currently active data block inside memory, that
 * is the one containing the last saved settings. Blocks containing legacy data
 * are marked with numbers starting from 4096.
 *
 * @return number currently active data block or -1 if memory data is invalid.
 */
static int findActiveBlock()
{
    // Check for invalid memory data
    if(memory->magic != MEM_MAGIC)
        return -1;

    uint16_t block = 0;
    uint16_t bit   = 0;

    // Find the first 32-bit block not full of zeroes
    for(; block < 32; block++)
    {
        if(memory->flags[block] != 0x00000000)
        {
            break;
        }
    }

    // All the flags used: the memory is full, point past the last block so
    // that the next write erases the sector.
    if(block >= 32)
        return SETTINGS_NUM_BLOCKS;

    // Find the last zero within a block
    for(; bit < 32; bit++)
    {
        if((memory->flags[block] & (1 << bit)) != 0)
        {
            break;
        }
    }

    block = (block * 32) + bit;
    if(block == 0)
        return -1;          // Magic written but no block saved yet

    block -= 1;
    if(block >= SETTINGS_NUM_BLOCKS)
        return SETTINGS_NUM_BLOCKS;

    // Check data validity
    uint16_t crc = crc_ccitt(&(memory->data[block].settings),
                             sizeof(settings_t) + sizeof(channel_t));
    if(crc != memory->data[block].crc)
        return -2;

    return block;
}


int nvm_readVfoChannelData(channel_t *channel)
{
    int block = findActiveBlock();

    // Invalid data found
    if((block < 0) || (block >= (int) SETTINGS_NUM_BLOCKS)) return -1;

    memcpy(channel, &(memory->data[block].vfoData), sizeof(channel_t));

    return 0;
}

int nvm_readSettings(settings_t *settings)
{
    int block = findActiveBlock();

    // Invalid data found
    if((block < 0) || (block >= (int) SETTINGS_NUM_BLOCKS)) return -1;

    memcpy(settings, &(memory->data[block].settings), sizeof(settings_t));

    return 0;
}

/* Result of the last save, for the Info menu: 1 = nothing saved yet,
 * 0 = saved and read back, negative = step that failed. */
static int lastSaveStatus = 1;

int nvmSettings_getStatus(int *activeBlock)
{
    if(activeBlock != NULL)
        *activeBlock = findActiveBlock();
    return lastSaveStatus;
}

/* Write the data block and set its flag bit. Returns 0, or -3/-4 at the step
 * that failed. The flag word is ANDed (1 -> 0 only) so the NOR flash accepts
 * it, then both writes are read back inside flash_write(). */
static int writeOneBlock(const dataBlock_t *tmp, int block)
{
    uint32_t addr = ((uint32_t) &(memory->data[block]));
    if(flash_write(addr, tmp, sizeof(dataBlock_t)) == false)
        return -3;

    uint32_t flag = memory->flags[block / 32] & ~(1u << (block % 32));
    addr = ((uint32_t) &(memory->flags[block / 32]));
    if(flash_write(addr, &flag, sizeof(uint32_t)) == false)
        return -4;

    return 0;
}

/* Erase the whole sector and write the block at index 0, from a clean slate.
 * Used first time and as a recovery when an incremental write lands on a
 * slot an earlier, half-finished save left dirty. */
static int writeFreshBlock(const dataBlock_t *tmp)
{
    if(flash_eraseSector(11) == false)
        return -1;
    if(flash_write((uint32_t) &(memory->magic), &MEM_MAGIC, sizeof(MEM_MAGIC)) == false)
        return -2;
    return writeOneBlock(tmp, 0);
}

int nvm_writeSettingsAndVfo(const settings_t *settings, const channel_t *vfo)
{
    int block = findActiveBlock();

    dataBlock_t tmpBlock;
    memcpy((&tmpBlock.settings), settings, sizeof(settings_t));
    memcpy((&tmpBlock.vfoData), vfo, sizeof(channel_t));
    tmpBlock.crc = crc_ccitt(&(tmpBlock.settings),
                             sizeof(settings_t) + sizeof(channel_t));

    // Nothing changed since the active block: skip the write
    if((block >= 0) && ((uint32_t) block < SETTINGS_NUM_BLOCKS) &&
       (tmpBlock.crc == memory->data[block].crc))
    {
        lastSaveStatus = 0;
        return 0;
    }

    int rc;
    if((block < 0) || ((uint32_t)(block + 1) >= SETTINGS_NUM_BLOCKS))
    {
        // No valid block yet, or the sector is full: start over clean
        rc = writeFreshBlock(&tmpBlock);
    }
    else
    {
        // Append to the next free slot; if it is dirty (readback fails), the
        // flash is out of step with the flags -- erase and start over clean
        rc = writeOneBlock(&tmpBlock, block + 1);
        if(rc != 0)
            rc = writeFreshBlock(&tmpBlock);
    }

    if(rc != 0)
    {
        lastSaveStatus = rc;
        return -1;
    }

    // What is in flash must now be read back as the active, CRC-valid block
    int active = findActiveBlock();
    if((active < 0) || ((uint32_t) active >= SETTINGS_NUM_BLOCKS) ||
       (memory->data[active].crc != tmpBlock.crc))
    {
        lastSaveStatus = -5;
        return -1;
    }

    lastSaveStatus = 0;
    return 0;
}
