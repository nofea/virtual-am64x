/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TI K3 UART: a 16550 core plus TI's register-mode and extension registers.
 *
 * Registers are 32-bit spaced. Offsets 0x00..0x1c are the 16550 registers,
 * except in configuration mode B (LCR == 0xBF), where they are EFR and the
 * XON/XOFF characters. Offsets 0x20 and above are TI extension registers
 * (MDR1, SCR, SSR, MVR, SYSC, SYSS, RX/TX FIFO level ...).
 */

#ifndef VAM64X_TI_K3_UART_H
#define VAM64X_TI_K3_UART_H

#include "hw/char/serial.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_TI_K3_UART "ti-k3-uart"
OBJECT_DECLARE_SIMPLE_TYPE(TiK3UartState, TI_K3_UART)

/** Size of the UART register window. */
#define TI_K3_UART_MMIO_SIZE 0x100

/** Number of 32-bit extension registers kept as plain storage (offsets 0x20..0xff). */
#define TI_K3_UART_NUM_EXT_REGS ((TI_K3_UART_MMIO_SIZE - 0x20) / 4)

/** Number of mode-B registers (EFR, XON1, XON2, XOFF1, XOFF2 at 0x08..0x18). */
#define TI_K3_UART_NUM_MODE_B_REGS 5

/** K3 UART device state. */
struct TiK3UartState
{
    SysBusDevice parent_obj;

    SerialState serial;                               /**< 16550 core. */
    MemoryRegion mmio;
    uint32_t ext[TI_K3_UART_NUM_EXT_REGS];            /**< Extension register storage. */
    uint8_t mode_b[TI_K3_UART_NUM_MODE_B_REGS];       /**< EFR and XON/XOFF characters. */
};

#endif
