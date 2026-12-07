/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TI K3 UART model (AM64x TRM, UART chapter; Linux 8250_omap driver).
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "ti-k3-uart.h"

#define REG_SHIFT 2
#define EXT_BASE 0x20

/* 16550 register indices used to pick the mode-B registers. */
#define REG_EFR 2
#define REG_LCR 3
#define REG_XON1 4
#define REG_XOFF2 7

/* 16550 register values used for a soft reset. */
#define REG_IER 1
#define REG_FCR 2
#define REG_MCR 4
#define FCR_CLEAR_FIFOS 0x06

#define LCR_CONFIG_MODE_B 0xbf
#define LSR_DATA_READY 0x01
#define FCR_FIFO_ENABLE 0x01

/* Extension registers (byte offsets). */
#define EXT_SSR 0x44
#define EXT_MVR 0x50
#define EXT_SYSC 0x54
#define EXT_SYSS 0x58
#define EXT_RXFIFO_LVL 0x64
#define EXT_TXFIFO_LVL 0x68

#define SYSC_SOFTRESET (1u << 1)
#define SYSS_RESETDONE (1u << 0)

/*
 * Module version in the "new" scheme (bits 31:30 = 1), major 6 minor 3; the
 * 8250_omap driver treats revision 6.3 like the K3 UART. Unverified against silicon.
 */
#define MVR_VALUE 0x40000603u

/* UART functional clock: 48 MHz, divided by 16 in the 16550 baud generator. */
#define UART_FCLK_HZ 48000000u
#define BAUD_BASE (UART_FCLK_HZ / 16)

/**
 * @brief Maps a 16550 register index to its mode-B register slot.
 * @param reg 16550 register index.
 * @return Slot in TiK3UartState::mode_b, or -1 if the register isn't replaced in mode B.
 */
static int mode_b_slot(unsigned reg)
{
    if (reg == REG_EFR)
    {
        return 0;
    }

    if (reg >= REG_XON1 && reg <= REG_XOFF2)
    {
        return 1 + reg - REG_XON1;
    }

    return -1;
}

/**
 * @brief Tells whether configuration mode B is active.
 * @param s UART.
 * @return true if LCR holds the mode-B key.
 */
static bool in_mode_b(TiK3UartState *s)
{
    return s->serial.lcr == LCR_CONFIG_MODE_B;
}

/**
 * @brief Returns the number of bytes waiting in the receive FIFO.
 * @param s UART.
 * @return Byte count.
 */
static uint32_t rx_level(TiK3UartState *s)
{
    if (s->serial.fcr & FCR_FIFO_ENABLE)
    {
        return fifo8_num_used(&s->serial.recv_fifo);
    }

    return (s->serial.lsr & LSR_DATA_READY) ? 1 : 0;
}

/**
 * @brief Writes a 16550 register through the core.
 * @param s UART.
 * @param reg 16550 register index.
 * @param value Value to write.
 */
static void core_write(TiK3UartState *s, unsigned reg, uint8_t value)
{
    serial_io_ops.write(&s->serial, reg, value, 1);
}

/**
 * @brief Performs the SYSC soft reset: core registers and extension registers to reset values.
 * @param s UART.
 */
static void soft_reset(TiK3UartState *s)
{
    core_write(s, REG_LCR, 0);
    core_write(s, REG_IER, 0);
    core_write(s, REG_MCR, 0);
    core_write(s, REG_FCR, FCR_CLEAR_FIFOS);
    memset(s->ext, 0, sizeof(s->ext));
    memset(s->mode_b, 0, sizeof(s->mode_b));
}

/**
 * @brief Reads an extension register.
 * @param s UART.
 * @param offset Byte offset, at least EXT_BASE.
 * @return Register value.
 */
static uint32_t ext_read(TiK3UartState *s, hwaddr offset)
{
    switch (offset)
    {
    case EXT_SSR:
        return 0;
    case EXT_MVR:
        return MVR_VALUE;
    case EXT_SYSS:
        return SYSS_RESETDONE;
    case EXT_RXFIFO_LVL:
        return rx_level(s);
    case EXT_TXFIFO_LVL:
        return 0;
    default:
        return s->ext[(offset - EXT_BASE) / 4];
    }
}

/**
 * @brief Reads a UART register.
 * @param opaque UART.
 * @param offset Byte offset.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t ti_k3_uart_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3UartState *s = opaque;

    if (offset >= EXT_BASE)
    {
        return ext_read(s, offset);
    }

    unsigned reg = offset >> REG_SHIFT;
    int slot = mode_b_slot(reg);

    if (in_mode_b(s) && slot >= 0)
    {
        return s->mode_b[slot];
    }

    return serial_io_ops.read(&s->serial, reg, 1);
}

/**
 * @brief Writes a UART register.
 * @param opaque UART.
 * @param offset Byte offset.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void ti_k3_uart_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3UartState *s = opaque;

    if (offset >= EXT_BASE)
    {
        if (offset == EXT_SYSC && (value & SYSC_SOFTRESET))
        {
            soft_reset(s);
            value &= ~SYSC_SOFTRESET;
        }

        s->ext[(offset - EXT_BASE) / 4] = value;
        return;
    }

    unsigned reg = offset >> REG_SHIFT;
    int slot = mode_b_slot(reg);

    if (in_mode_b(s) && slot >= 0)
    {
        s->mode_b[slot] = value;
        return;
    }

    core_write(s, reg, value);
}

static const MemoryRegionOps ti_k3_uart_ops = {
    .read = ti_k3_uart_read,
    .write = ti_k3_uart_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/**
 * @brief Creates the 16550 core and exposes its chardev property.
 * @param obj UART object.
 */
static void ti_k3_uart_init(Object *obj)
{
    TiK3UartState *s = TI_K3_UART(obj);

    object_initialize_child(obj, "core", &s->serial, TYPE_SERIAL);
    qdev_alias_all_properties(DEVICE(&s->serial), obj);
}

/**
 * @brief Realizes the core and maps the register window.
 * @param dev UART device.
 * @param errp Error output.
 */
static void ti_k3_uart_realize(DeviceState *dev, Error **errp)
{
    TiK3UartState *s = TI_K3_UART(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    qdev_prop_set_uint32(DEVICE(&s->serial), "baudbase", BAUD_BASE);

    if (!qdev_realize(DEVICE(&s->serial), NULL, errp))
    {
        return;
    }

    memory_region_init_io(&s->mmio, OBJECT(dev), &ti_k3_uart_ops, s, TYPE_TI_K3_UART,
                          TI_K3_UART_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->mmio);
    sysbus_init_irq(sbd, &s->serial.irq);
}

/**
 * @brief Clears extension and mode-B registers; the 16550 core resets itself.
 * @param obj UART object.
 * @param type Reset type.
 */
static void ti_k3_uart_reset_hold(Object *obj, ResetType type)
{
    TiK3UartState *s = TI_K3_UART(obj);

    memset(s->ext, 0, sizeof(s->ext));
    memset(s->mode_b, 0, sizeof(s->mode_b));
}

/**
 * @brief Sets up realize and reset.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_k3_uart_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->realize = ti_k3_uart_realize;
    rc->phases.hold = ti_k3_uart_reset_hold;
}

static const TypeInfo ti_k3_uart_types[] = {
    {
        .name = TYPE_TI_K3_UART,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiK3UartState),
        .instance_init = ti_k3_uart_init,
        .class_init = ti_k3_uart_class_init,
    },
};

DEFINE_TYPES(ti_k3_uart_types)
