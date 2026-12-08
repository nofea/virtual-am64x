/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TI K3 MMCSD subsystem model (AM64x TRM, MMCSD chapter; SD Host Controller
 *        Simplified Specification 3.00; Linux and U-Boot sdhci and sdhci_am654 drivers).
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/range.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "system/dma.h"
#include "ti-k3-mmcsd.h"

/* SDHCI register offsets. */
#define REG_ARGUMENT2 0x00
#define REG_BLOCK_SIZE 0x04
#define REG_BLOCK_COUNT 0x06
#define REG_ARGUMENT 0x08
#define REG_TRANSFER_MODE 0x0c
#define REG_COMMAND 0x0e
#define REG_RESPONSE 0x10
#define REG_BUFFER_DATA 0x20
#define REG_PRESENT_STATE 0x24
#define REG_HOST_CONTROL1 0x28
#define REG_POWER_CONTROL 0x29
#define REG_BLOCK_GAP_CONTROL 0x2a
#define REG_WAKEUP_CONTROL 0x2b
#define REG_CLOCK_CONTROL 0x2c
#define REG_TIMEOUT_CONTROL 0x2e
#define REG_SOFTWARE_RESET 0x2f
#define REG_NORMAL_INT_STATUS 0x30
#define REG_ERROR_INT_STATUS 0x32
#define REG_NORMAL_INT_STATUS_ENABLE 0x34
#define REG_ERROR_INT_STATUS_ENABLE 0x36
#define REG_NORMAL_INT_SIGNAL_ENABLE 0x38
#define REG_ERROR_INT_SIGNAL_ENABLE 0x3a
#define REG_AUTO_CMD_ERROR_STATUS 0x3c
#define REG_HOST_CONTROL2 0x3e
#define REG_CAPABILITIES 0x40
#define REG_FORCE_EVENT 0x50
#define REG_ADMA_ERROR_STATUS 0x54
#define REG_ADMA_ADDRESS 0x58
#define REG_HOST_VERSION 0xfe

/* TRANSFER_MODE bits. */
#define TRANSFER_DMA (1u << 0)
#define TRANSFER_BLOCK_COUNT_ENABLE (1u << 1)
#define TRANSFER_AUTO_CMD_MASK (3u << 2)
#define TRANSFER_AUTO_CMD12 (1u << 2)
#define TRANSFER_AUTO_CMD23 (2u << 2)
#define TRANSFER_READ (1u << 4)
#define TRANSFER_MULTI_BLOCK (1u << 5)

/* COMMAND bits. */
#define COMMAND_RESPONSE_MASK 3u
#define COMMAND_RESPONSE_NONE 0u
#define COMMAND_RESPONSE_48_BUSY 3u
#define COMMAND_DATA_PRESENT (1u << 5)
#define COMMAND_INDEX(command) (((command) >> 8) & 0x3f)

#define BLOCK_SIZE_MASK 0xfff

/* PRESENT_STATE bits. */
#define PRESENT_CARD_INSERTED (1u << 16)
#define PRESENT_CARD_STABLE (1u << 17)
#define PRESENT_CARD_DETECT_LEVEL (1u << 18)
#define PRESENT_WRITE_ENABLED (1u << 19)
#define PRESENT_DAT_LINES_HIGH (0xfu << 20)
#define PRESENT_CMD_LINE_HIGH (1u << 24)

/* HOST_CONTROL1 DMA select. */
#define HOST_CONTROL1_DMA_SHIFT 3
#define HOST_CONTROL1_DMA_MASK 3u
#define DMA_ADMA2_32 2u
#define DMA_ADMA2_64 3u

/* CLOCK_CONTROL bits. */
#define CLOCK_INTERNAL_ENABLE (1u << 0)
#define CLOCK_INTERNAL_STABLE (1u << 1)

/* SOFTWARE_RESET bits. */
#define RESET_ALL (1u << 0)
#define RESET_CMD (1u << 1)
#define RESET_DATA (1u << 2)

/* NORMAL_INT_STATUS bits. */
#define INT_COMMAND_COMPLETE (1u << 0)
#define INT_TRANSFER_COMPLETE (1u << 1)
#define INT_DATA_SIGNALS 0x3eu
#define INT_ERROR_SUMMARY (1u << 15)

/* ERROR_INT_STATUS bits. */
#define ERROR_COMMAND_TIMEOUT (1u << 0)
#define ERROR_DATA_TIMEOUT (1u << 4)
#define ERROR_AUTO_CMD (1u << 8)
#define ERROR_ADMA (1u << 9)

/* AUTO_CMD_ERROR_STATUS and ADMA_ERROR_STATUS bits. */
#define AUTO_CMD_TIMEOUT (1u << 1)
#define ADMA_STATE_FETCH_DESCRIPTOR 1u
#define ADMA_STATE_TRANSFER 3u
#define ADMA_LENGTH_MISMATCH (1u << 2)

/* ADMA2 descriptor: u16 attributes, u16 length (0 means 65536), then a 32- or 64-bit address. */
#define ADMA_VALID (1u << 0)
#define ADMA_END (1u << 1)
#define ADMA_ACTION_MASK (3u << 4)
#define ADMA_ACTION_TRANSFER (2u << 4)
#define ADMA_ACTION_LINK (3u << 4)
#define ADMA_DESCRIPTOR_SIZE_32 8
#define ADMA_DESCRIPTOR_SIZE_64 12
#define ADMA_MAX_LENGTH 65536

/*
 * Bound on descriptors read per transfer, so a looping descriptor chain written by the
 * guest can't keep the host busy forever. Drivers use at most a few thousand.
 */
#define ADMA_MAX_DESCRIPTORS 65536

/* Bytes moved between card and memory per step. */
#define DATA_CHUNK_SIZE 4096

/* Commands the host sends by itself (Auto-CMD12/23). */
#define CMD_STOP_TRANSMISSION 12
#define CMD_SET_BLOCK_COUNT 23

/* Size of an R1 (48-bit) and an R2 (136-bit) response as returned by the card. */
#define RESPONSE_48_LEN 4
#define RESPONSE_136_LEN 16

/* SDHCI capabilities register bits (SD Host Controller Simplified Specification 3.00). */
#define CAP_TIMEOUT_CLK_MHZ(mhz) ((uint64_t)(mhz) | (1u << 7))
#define CAP_BASE_CLK_MHZ(mhz) ((uint64_t)(mhz) << 8)
#define CAP_8BIT_BUS (1ull << 18)
#define CAP_ADMA2 (1ull << 19)
#define CAP_HIGH_SPEED (1ull << 21)
#define CAP_VOLTAGE_3V3 (1ull << 24)
#define CAP_64BIT_BUS (1ull << 28)

/* SDHCI base clock: the 200 MHz MMCSD XIN clock (TI-SCI clock "clk_xin"). */
#define BASE_CLK_MHZ 200
#define TIMEOUT_CLK_MHZ 50

/*
 * No SDMA, UHS or 1.8 V signalling is advertised: the reference drivers use ADMA2 when
 * it's available, and QEMU's SD cards don't model voltage switching, so hosts stay at
 * 3.3 V high speed.
 */
#define CAPABILITIES (CAP_TIMEOUT_CLK_MHZ(TIMEOUT_CLK_MHZ) | CAP_BASE_CLK_MHZ(BASE_CLK_MHZ) | \
                      CAP_ADMA2 | CAP_HIGH_SPEED | CAP_VOLTAGE_3V3 | CAP_64BIT_BUS)

/* HOST_VERSION: specification version 3.00. */
#define HOST_VERSION_SPEC_3_00 0x0002

/* Subsystem/PHY register offsets and bits (sdhci_am654 drivers). */
#define PHY_CTRL1 0x100
#define PHY_STAT1 0x130
#define PHY_CTRL1_PDB (1u << 0)
#define PHY_CTRL1_ENDLL (1u << 1)
#define PHY_STAT1_DLLRDY (1u << 0)
#define PHY_STAT1_CALDONE (1u << 1)

/** A guest-writable host register; bytes not covered by one are read-only. */
typedef struct HostRegister
{
    hwaddr offset;      /**< Byte offset. */
    unsigned size;      /**< Size in bytes. */
    uint64_t rw_mask;   /**< Bits the guest writes directly. */
    uint64_t w1c_mask;  /**< Bits the guest clears by writing 1. */
} HostRegister;

static const HostRegister host_registers[] = {
    { REG_ARGUMENT2, 4, 0xffffffff, 0 },
    { REG_BLOCK_SIZE, 2, 0x7fff, 0 },
    { REG_BLOCK_COUNT, 2, 0xffff, 0 },
    { REG_ARGUMENT, 4, 0xffffffff, 0 },
    { REG_TRANSFER_MODE, 2, 0x003f, 0 },
    { REG_COMMAND, 2, 0x3ffb, 0 },
    { REG_HOST_CONTROL1, 1, 0xff, 0 },
    { REG_POWER_CONTROL, 1, 0x0f, 0 },
    { REG_BLOCK_GAP_CONTROL, 1, 0x0f, 0 },
    { REG_WAKEUP_CONTROL, 1, 0x07, 0 },
    { REG_CLOCK_CONTROL, 2, 0xffe5, 0 },
    { REG_TIMEOUT_CONTROL, 1, 0x0f, 0 },
    { REG_NORMAL_INT_STATUS, 2, 0, 0x00ff },
    { REG_ERROR_INT_STATUS, 2, 0, 0x07ff },
    { REG_NORMAL_INT_STATUS_ENABLE, 2, 0x7fff, 0 },
    { REG_ERROR_INT_STATUS_ENABLE, 2, 0x07ff, 0 },
    { REG_NORMAL_INT_SIGNAL_ENABLE, 2, 0x7fff, 0 },
    { REG_ERROR_INT_SIGNAL_ENABLE, 2, 0x07ff, 0 },
    { REG_HOST_CONTROL2, 2, 0xc0ff, 0 },
    { REG_ADMA_ADDRESS, 8, UINT64_MAX, 0 },
};

/**
 * @brief Reads a host register.
 * @param s MMCSD subsystem.
 * @param offset Byte offset.
 * @param size Size in bytes (1, 2, 4 or 8).
 * @return Register value.
 */
static uint64_t reg_get(TiK3MmcsdState *s, hwaddr offset, unsigned size)
{
    return ldn_le_p(&s->regs[offset], size);
}

/**
 * @brief Sets a host register as the model, ignoring guest write masks.
 * @param s MMCSD subsystem.
 * @param offset Byte offset.
 * @param size Size in bytes (1, 2, 4 or 8).
 * @param value New value.
 */
static void reg_set(TiK3MmcsdState *s, hwaddr offset, unsigned size, uint64_t value)
{
    stn_le_p(&s->regs[offset], size, value);
}

/**
 * @brief Finds the guest-writable register that contains a byte.
 * @param offset Byte offset.
 * @return The register, or NULL if the byte is read-only.
 */
static const HostRegister *find_host_register(hwaddr offset)
{
    for (size_t i = 0; i < ARRAY_SIZE(host_registers); i++)
    {
        const HostRegister *reg = &host_registers[i];

        if (offset >= reg->offset && offset < reg->offset + reg->size)
        {
            return reg;
        }
    }

    return NULL;
}

/**
 * @brief Applies a guest write to one register byte, following the register's masks.
 * @param s MMCSD subsystem.
 * @param offset Byte offset.
 * @param value Byte written.
 */
static void write_host_byte(TiK3MmcsdState *s, hwaddr offset, uint8_t value)
{
    const HostRegister *reg = find_host_register(offset);

    if (reg == NULL)
    {
        return;
    }

    unsigned shift = 8 * (offset - reg->offset);
    uint8_t rw = reg->rw_mask >> shift;
    uint8_t w1c = reg->w1c_mask >> shift;

    s->regs[offset] = (s->regs[offset] & ~rw) | (value & rw);
    s->regs[offset] &= ~(value & w1c);
}

/**
 * @brief Drives the interrupt line from the signal-enabled status bits.
 * @param s MMCSD subsystem.
 */
static void update_irq(TiK3MmcsdState *s)
{
    uint16_t normal = reg_get(s, REG_NORMAL_INT_STATUS, 2) &
                      reg_get(s, REG_NORMAL_INT_SIGNAL_ENABLE, 2);
    uint16_t error = reg_get(s, REG_ERROR_INT_STATUS, 2) &
                     reg_get(s, REG_ERROR_INT_SIGNAL_ENABLE, 2);

    qemu_set_irq(s->irq, normal != 0 || error != 0);
}

/**
 * @brief Latches normal interrupt status bits that the guest enabled.
 * @param s MMCSD subsystem.
 * @param bits NORMAL_INT_STATUS bits.
 */
static void raise_normal(TiK3MmcsdState *s, uint16_t bits)
{
    uint16_t status = reg_get(s, REG_NORMAL_INT_STATUS, 2);

    status |= bits & reg_get(s, REG_NORMAL_INT_STATUS_ENABLE, 2);
    reg_set(s, REG_NORMAL_INT_STATUS, 2, status);
}

/**
 * @brief Latches error interrupt status bits that the guest enabled.
 * @param s MMCSD subsystem.
 * @param bits ERROR_INT_STATUS bits.
 */
static void raise_error(TiK3MmcsdState *s, uint16_t bits)
{
    uint16_t status = reg_get(s, REG_ERROR_INT_STATUS, 2);

    status |= bits & reg_get(s, REG_ERROR_INT_STATUS_ENABLE, 2);
    reg_set(s, REG_ERROR_INT_STATUS, 2, status);
}

/**
 * @brief Records an ADMA error and raises its interrupt.
 * @param s MMCSD subsystem.
 * @param status ADMA_ERROR_STATUS value: engine state, plus ADMA_LENGTH_MISMATCH if set.
 */
static void raise_adma_error(TiK3MmcsdState *s, uint8_t status)
{
    reg_set(s, REG_ADMA_ERROR_STATUS, 1, status);
    raise_error(s, ERROR_ADMA);
}

/**
 * @brief Sends one command to the card.
 * @param s MMCSD subsystem.
 * @param index Command index.
 * @param argument Command argument.
 * @param response Output: response bytes as sent by the card, most significant first.
 * @return Response length in bytes; 0 if the card didn't answer.
 */
static size_t send_card_command(TiK3MmcsdState *s, uint8_t index, uint32_t argument,
                                uint8_t response[RESPONSE_136_LEN])
{
    SDRequest request = { .cmd = index, .arg = argument };

    return sdbus_do_command(&s->sdbus, &request, response, RESPONSE_136_LEN);
}

/**
 * @brief Stores a command response in the RESPONSE registers.
 *
 * A 48-bit response keeps its card status bits [39:8] in RESPONSE[31:0]. A 136-bit
 * response keeps bits [127:8] in RESPONSE[119:0]: the CRC byte is dropped.
 * @param s MMCSD subsystem.
 * @param response Response bytes, most significant first.
 * @param length Response length in bytes.
 */
static void store_response(TiK3MmcsdState *s, const uint8_t *response, size_t length)
{
    if (length == RESPONSE_48_LEN)
    {
        reg_set(s, REG_RESPONSE, 4, ldl_be_p(response));
        return;
    }

    if (length == RESPONSE_136_LEN)
    {
        for (int i = 0; i < RESPONSE_136_LEN - 1; i++)
        {
            s->regs[REG_RESPONSE + i] = response[RESPONSE_136_LEN - 2 - i];
        }

        s->regs[REG_RESPONSE + RESPONSE_136_LEN - 1] = 0;
    }
}

/**
 * @brief Sends a command the host issues by itself (Auto-CMD12 or Auto-CMD23).
 * @param s MMCSD subsystem.
 * @param index CMD_STOP_TRANSMISSION or CMD_SET_BLOCK_COUNT.
 * @param argument Command argument.
 * @return true if the card answered; otherwise the Auto CMD error is raised.
 */
static bool send_auto_command(TiK3MmcsdState *s, uint8_t index, uint32_t argument)
{
    uint8_t response[RESPONSE_136_LEN];

    if (send_card_command(s, index, argument, response) != RESPONSE_48_LEN)
    {
        reg_set(s, REG_AUTO_CMD_ERROR_STATUS, 2, AUTO_CMD_TIMEOUT);
        raise_error(s, ERROR_AUTO_CMD);
        return false;
    }

    /* The Auto-CMD12 response goes to RESPONSE[127:96]; the Auto-CMD23 one isn't kept. */
    if (index == CMD_STOP_TRANSMISSION)
    {
        reg_set(s, REG_RESPONSE + 12, 4, ldl_be_p(response));
    }

    return true;
}

/**
 * @brief Moves data between the card and guest memory.
 * @param s MMCSD subsystem.
 * @param address Guest physical address.
 * @param length Bytes to move.
 * @param to_memory true to read from the card into memory, false to write to the card.
 * @return true on success; otherwise a data timeout or ADMA error is raised.
 */
static bool move_data(TiK3MmcsdState *s, uint64_t address, uint64_t length, bool to_memory)
{
    uint8_t buffer[DATA_CHUNK_SIZE];

    while (length > 0)
    {
        size_t chunk = MIN(length, sizeof(buffer));
        bool card_ready = to_memory ? sdbus_data_ready(&s->sdbus) : sdbus_receive_ready(&s->sdbus);

        if (!card_ready)
        {
            raise_error(s, ERROR_DATA_TIMEOUT);
            return false;
        }

        if (to_memory)
        {
            sdbus_read_data(&s->sdbus, buffer, chunk);

            if (dma_memory_write(&address_space_memory, address, buffer, chunk,
                                 MEMTXATTRS_UNSPECIFIED) != MEMTX_OK)
            {
                raise_adma_error(s, ADMA_STATE_TRANSFER);
                return false;
            }
        }
        else
        {
            if (dma_memory_read(&address_space_memory, address, buffer, chunk,
                                MEMTXATTRS_UNSPECIFIED) != MEMTX_OK)
            {
                raise_adma_error(s, ADMA_STATE_TRANSFER);
                return false;
            }

            sdbus_write_data(&s->sdbus, buffer, chunk);
        }

        address += chunk;
        length -= chunk;
    }

    return true;
}

/**
 * @brief Runs an ADMA2 transfer: walks the descriptor table and moves each transfer
 *        descriptor's data. Every length and address comes from the guest.
 * @param s MMCSD subsystem.
 * @param length Total bytes of the transfer (block size × block count).
 * @param to_memory true for a read from the card.
 * @param address_64 true for 64-bit (12-byte) descriptors, false for 32-bit ones.
 * @return Bytes moved. If fewer than length, an error has been raised.
 */
static uint64_t run_adma2(TiK3MmcsdState *s, uint64_t length, bool to_memory, bool address_64)
{
    unsigned descriptor_size = address_64 ? ADMA_DESCRIPTOR_SIZE_64 : ADMA_DESCRIPTOR_SIZE_32;
    uint64_t descriptor_address = reg_get(s, REG_ADMA_ADDRESS, address_64 ? 8 : 4);
    uint64_t moved = 0;
    bool failed = false;
    bool ended = false;

    for (unsigned count = 0; moved < length && !ended; count++)
    {
        uint8_t descriptor[ADMA_DESCRIPTOR_SIZE_64];

        if (count == ADMA_MAX_DESCRIPTORS ||
            dma_memory_read(&address_space_memory, descriptor_address, descriptor,
                            descriptor_size, MEMTXATTRS_UNSPECIFIED) != MEMTX_OK)
        {
            raise_adma_error(s, ADMA_STATE_FETCH_DESCRIPTOR);
            failed = true;
            break;
        }

        uint16_t attributes = lduw_le_p(&descriptor[0]);
        uint32_t data_length = lduw_le_p(&descriptor[2]);
        uint64_t data_address = address_64 ? ldq_le_p(&descriptor[4])
                                           : (uint32_t)ldl_le_p(&descriptor[4]);

        if (data_length == 0)
        {
            data_length = ADMA_MAX_LENGTH;
        }

        if (!(attributes & ADMA_VALID))
        {
            raise_adma_error(s, ADMA_STATE_FETCH_DESCRIPTOR);
            failed = true;
            break;
        }

        if ((attributes & ADMA_ACTION_MASK) == ADMA_ACTION_LINK)
        {
            descriptor_address = data_address;
            continue;
        }

        if ((attributes & ADMA_ACTION_MASK) == ADMA_ACTION_TRANSFER)
        {
            uint64_t chunk = MIN(data_length, length - moved);

            if (!move_data(s, data_address, chunk, to_memory))
            {
                failed = true;
                break;
            }

            moved += chunk;
        }

        descriptor_address += descriptor_size;
        ended = attributes & ADMA_END;
    }

    reg_set(s, REG_ADMA_ADDRESS, 8, descriptor_address);

    if (!failed && moved < length)
    {
        raise_adma_error(s, ADMA_STATE_TRANSFER | ADMA_LENGTH_MISMATCH);
    }

    return moved;
}

/**
 * @brief Runs the data phase of the current command.
 * @param s MMCSD subsystem.
 * @param mode TRANSFER_MODE value.
 * @return true if all blocks were transferred.
 */
static bool transfer_data(TiK3MmcsdState *s, uint16_t mode)
{
    uint32_t block_size = reg_get(s, REG_BLOCK_SIZE, 2) & BLOCK_SIZE_MASK;
    uint32_t blocks = 1;
    unsigned dma = (reg_get(s, REG_HOST_CONTROL1, 1) >> HOST_CONTROL1_DMA_SHIFT) &
                   HOST_CONTROL1_DMA_MASK;

    if (mode & TRANSFER_MULTI_BLOCK)
    {
        if (!(mode & TRANSFER_BLOCK_COUNT_ENABLE))
        {
            qemu_log_mask(LOG_UNIMP, "%s: transfers without a block count aren't modeled\n",
                          TYPE_TI_K3_MMCSD);
            raise_error(s, ERROR_DATA_TIMEOUT);
            return false;
        }

        blocks = reg_get(s, REG_BLOCK_COUNT, 2);
    }

    if (!(mode & TRANSFER_DMA))
    {
        qemu_log_mask(LOG_UNIMP, "%s: PIO data transfers aren't modeled\n", TYPE_TI_K3_MMCSD);
        raise_error(s, ERROR_DATA_TIMEOUT);
        return false;
    }

    if (dma != DMA_ADMA2_32 && dma != DMA_ADMA2_64)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: DMA mode %u isn't supported (capabilities: ADMA2)\n",
                      TYPE_TI_K3_MMCSD, dma);
        raise_adma_error(s, ADMA_STATE_FETCH_DESCRIPTOR);
        return false;
    }

    uint64_t length = (uint64_t)block_size * blocks;
    uint64_t moved = run_adma2(s, length, mode & TRANSFER_READ, dma == DMA_ADMA2_64);

    if (block_size > 0 && (mode & TRANSFER_BLOCK_COUNT_ENABLE))
    {
        reg_set(s, REG_BLOCK_COUNT, 2, blocks - moved / block_size);
    }

    return moved == length;
}

/**
 * @brief Runs the command written to COMMAND to completion: Auto-CMD23, the command,
 *        its data phase and Auto-CMD12, then raises the completion interrupts.
 * @param s MMCSD subsystem.
 */
static void execute_command(TiK3MmcsdState *s)
{
    uint16_t command = reg_get(s, REG_COMMAND, 2);
    uint16_t mode = reg_get(s, REG_TRANSFER_MODE, 2);
    uint16_t auto_command = mode & TRANSFER_AUTO_CMD_MASK;
    bool has_data = command & COMMAND_DATA_PRESENT;
    bool multi_block = has_data && (mode & TRANSFER_MULTI_BLOCK);
    unsigned response_type = command & COMMAND_RESPONSE_MASK;
    uint8_t response[RESPONSE_136_LEN];

    if (multi_block && auto_command == TRANSFER_AUTO_CMD23 &&
        !send_auto_command(s, CMD_SET_BLOCK_COUNT, reg_get(s, REG_ARGUMENT2, 4)))
    {
        return;
    }

    size_t length = send_card_command(s, COMMAND_INDEX(command), reg_get(s, REG_ARGUMENT, 4),
                                      response);

    if (response_type != COMMAND_RESPONSE_NONE && length == 0)
    {
        raise_error(s, ERROR_COMMAND_TIMEOUT);
        return;
    }

    store_response(s, response, length);
    raise_normal(s, INT_COMMAND_COMPLETE);

    if (has_data)
    {
        if (!transfer_data(s, mode))
        {
            return;
        }

        if (multi_block && auto_command == TRANSFER_AUTO_CMD12 &&
            !send_auto_command(s, CMD_STOP_TRANSMISSION, 0))
        {
            return;
        }

        raise_normal(s, INT_TRANSFER_COMPLETE);
    }
    else if (response_type == COMMAND_RESPONSE_48_BUSY)
    {
        /* The card isn't busy after the command, so the busy phase ends at once. */
        raise_normal(s, INT_TRANSFER_COMPLETE);
    }
}

/**
 * @brief Returns all host registers to their reset values.
 * @param s MMCSD subsystem.
 */
static void reset_host_registers(TiK3MmcsdState *s)
{
    uint64_t capabilities = CAPABILITIES | (s->bus_8bit ? CAP_8BIT_BUS : 0);

    memset(s->regs, 0, sizeof(s->regs));
    reg_set(s, REG_CAPABILITIES, 8, capabilities);
    reg_set(s, REG_HOST_VERSION, 2, HOST_VERSION_SPEC_3_00);
}

/**
 * @brief Handles a write to SOFTWARE_RESET. Commands complete when issued, so resetting
 *        the CMD or DAT line only clears that line's completion status.
 * @param s MMCSD subsystem.
 * @param mask SOFTWARE_RESET bits written.
 */
static void software_reset(TiK3MmcsdState *s, uint8_t mask)
{
    uint16_t status = reg_get(s, REG_NORMAL_INT_STATUS, 2);

    if (mask & RESET_ALL)
    {
        reset_host_registers(s);
        return;
    }

    if (mask & RESET_CMD)
    {
        status &= ~INT_COMMAND_COMPLETE;
    }

    if (mask & RESET_DATA)
    {
        status &= ~INT_DATA_SIGNALS;
    }

    reg_set(s, REG_NORMAL_INT_STATUS, 2, status);
}

/**
 * @brief Refreshes the register bits that reflect current state rather than stored values.
 * @param s MMCSD subsystem.
 */
static void update_status_registers(TiK3MmcsdState *s)
{
    uint32_t present = PRESENT_CARD_STABLE | PRESENT_DAT_LINES_HIGH | PRESENT_CMD_LINE_HIGH;
    uint16_t clock = reg_get(s, REG_CLOCK_CONTROL, 2) & ~CLOCK_INTERNAL_STABLE;
    uint16_t normal = reg_get(s, REG_NORMAL_INT_STATUS, 2) & ~INT_ERROR_SUMMARY;

    if (sdbus_get_inserted(&s->sdbus))
    {
        present |= PRESENT_CARD_INSERTED | PRESENT_CARD_DETECT_LEVEL;
    }

    if (!sdbus_get_readonly(&s->sdbus))
    {
        present |= PRESENT_WRITE_ENABLED;
    }

    if (clock & CLOCK_INTERNAL_ENABLE)
    {
        clock |= CLOCK_INTERNAL_STABLE;
    }

    if (reg_get(s, REG_ERROR_INT_STATUS, 2) != 0)
    {
        normal |= INT_ERROR_SUMMARY;
    }

    reg_set(s, REG_PRESENT_STATE, 4, present);
    reg_set(s, REG_CLOCK_CONTROL, 2, clock);
    reg_set(s, REG_NORMAL_INT_STATUS, 2, normal);
}

/**
 * @brief Logs an access to a register whose function isn't modeled.
 * @param offset Byte offset of the access.
 * @param size Access size in bytes.
 * @param is_write true for a write.
 */
static void log_unmodeled_access(hwaddr offset, unsigned size, bool is_write)
{
    if (ranges_overlap(offset, size, REG_BUFFER_DATA, 4))
    {
        qemu_log_mask(LOG_UNIMP, "%s: buffer data port (PIO) isn't modeled\n", TYPE_TI_K3_MMCSD);
    }

    if (is_write && ranges_overlap(offset, size, REG_FORCE_EVENT, 4))
    {
        qemu_log_mask(LOG_UNIMP, "%s: FORCE_EVENT isn't modeled\n", TYPE_TI_K3_MMCSD);
    }
}

/**
 * @brief Reads SDHCI host registers.
 * @param opaque MMCSD subsystem.
 * @param offset Byte offset.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t host_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3MmcsdState *s = opaque;

    log_unmodeled_access(offset, size, false);
    update_status_registers(s);
    return reg_get(s, offset, size);
}

/**
 * @brief Writes SDHCI host registers and starts what the write triggers: a software
 *        reset, or the command when COMMAND's upper byte is written.
 * @param opaque MMCSD subsystem.
 * @param offset Byte offset.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void host_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3MmcsdState *s = opaque;

    log_unmodeled_access(offset, size, true);

    for (unsigned i = 0; i < size; i++)
    {
        write_host_byte(s, offset + i, value >> (8 * i));
    }

    if (ranges_overlap(offset, size, REG_SOFTWARE_RESET, 1))
    {
        software_reset(s, value >> (8 * (REG_SOFTWARE_RESET - offset)));
    }

    if (ranges_overlap(offset, size, REG_COMMAND + 1, 1))
    {
        execute_command(s);
    }

    update_irq(s);
}

static const MemoryRegionOps host_ops = {
    .read = host_read,
    .write = host_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/**
 * @brief Reads a subsystem/PHY register.
 * @param opaque MMCSD subsystem.
 * @param offset Byte offset.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t ss_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3MmcsdState *s = opaque;

    if (offset == PHY_STAT1)
    {
        uint32_t ctrl1 = s->ss_regs[PHY_CTRL1 / 4];
        uint32_t stat = 0;

        if (ctrl1 & PHY_CTRL1_ENDLL)
        {
            stat |= PHY_STAT1_DLLRDY;
        }

        if (ctrl1 & PHY_CTRL1_PDB)
        {
            stat |= PHY_STAT1_CALDONE;
        }

        return stat;
    }

    return s->ss_regs[offset / 4];
}

/**
 * @brief Writes a subsystem/PHY register; status registers are read-only.
 * @param opaque MMCSD subsystem.
 * @param offset Byte offset.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void ss_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3MmcsdState *s = opaque;

    if (offset >= PHY_STAT1)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write to read-only PHY status 0x%" HWADDR_PRIx "\n",
                      TYPE_TI_K3_MMCSD, offset);
        return;
    }

    s->ss_regs[offset / 4] = value;
}

static const MemoryRegionOps ss_ops = {
    .read = ss_read,
    .write = ss_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/**
 * @brief Creates the SD bus, both register regions and the interrupt.
 * @param obj MMCSD subsystem object.
 */
static void ti_k3_mmcsd_init(Object *obj)
{
    TiK3MmcsdState *s = TI_K3_MMCSD(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    qbus_init(&s->sdbus, sizeof(s->sdbus), TYPE_SD_BUS, DEVICE(obj), "sd-bus");

    memory_region_init_io(&s->host, obj, &host_ops, s, "mmcsd.host", TI_K3_MMCSD_HOST_SIZE);
    sysbus_init_mmio(sbd, &s->host);

    memory_region_init_io(&s->ss, obj, &ss_ops, s, "mmcsd.ss", TI_K3_MMCSD_SS_SIZE);
    sysbus_init_mmio(sbd, &s->ss);

    sysbus_init_irq(sbd, &s->irq);
}

/**
 * @brief Returns the host and the subsystem/PHY registers to their reset values.
 * @param obj MMCSD subsystem object.
 * @param type Reset type.
 */
static void ti_k3_mmcsd_reset_hold(Object *obj, ResetType type)
{
    TiK3MmcsdState *s = TI_K3_MMCSD(obj);

    reset_host_registers(s);
    memset(s->ss_regs, 0, sizeof(s->ss_regs));
    update_irq(s);
}

static const Property ti_k3_mmcsd_properties[] = {
    DEFINE_PROP_BOOL("bus-8bit", TiK3MmcsdState, bus_8bit, false),
};

/**
 * @brief Sets up reset and properties.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_k3_mmcsd_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = ti_k3_mmcsd_reset_hold;
    device_class_set_props(dc, ti_k3_mmcsd_properties);
}

static const TypeInfo ti_k3_mmcsd_types[] = {
    {
        .name = TYPE_TI_K3_MMCSD,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiK3MmcsdState),
        .instance_init = ti_k3_mmcsd_init,
        .class_init = ti_k3_mmcsd_class_init,
    },
};

DEFINE_TYPES(ti_k3_mmcsd_types)
