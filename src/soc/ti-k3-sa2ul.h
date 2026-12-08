/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 SA2UL security accelerator: engine enables and its EIP-76D true random number
 *        generator.
 *
 * Only the TRNG is modeled, as OP-TEE uses it (core/arch/arm/plat-k3/drivers/sa2ul.c,
 * core/drivers/eip76d_trng.c); the crypto engines stay unmodeled.
 *
 * Region 0, SA2UL registers (AM64x TRM "SA2UL"; Linux drivers/crypto/sa2ul.h):
 *  - 0x0008 ES: engine status; the TRNG bit (3) follows its enable;
 *  - 0x1000 EEC: engine enable control.
 * Region 1, EIP-76D TRNG (at SA2UL + 0x10000):
 *  - 0x00..0x0c OUTPUT_0..3: 128 random bits, valid while STATUS.READY;
 *  - 0x10 STATUS (read) / INTACK (write): READY (bit 0) is acknowledged by
 *    writing it, which makes the next 128 bits ready at once;
 *  - 0x14 CONTROL: ENABLE_TRNG (bit 10) starts the generator;
 *  - 0x18..0x2c CONFIG, ALARMCNT, FROENABLE, FRODETUNE, ALARMMASK, ALARMSTOP:
 *    tuning registers, stored only (the model never raises alarms).
 * Random bits come from QEMU's guest RNG, so -seed makes them reproducible.
 */

#ifndef VAM64X_TI_K3_SA2UL_H
#define VAM64X_TI_K3_SA2UL_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_TI_K3_SA2UL "ti-k3-sa2ul"
OBJECT_DECLARE_SIMPLE_TYPE(TiK3Sa2ulState, TI_K3_SA2UL)

/** sysbus MMIO region indices. */
enum
{
    TI_K3_SA2UL_ENGINE = 0,   /**< SA2UL registers. */
    TI_K3_SA2UL_TRNG = 1,     /**< EIP-76D TRNG registers. */
};

/** Size of the SA2UL register window. */
#define TI_K3_SA2UL_ENGINE_SIZE 0x1200

/** Size of the TRNG register window. */
#define TI_K3_SA2UL_TRNG_SIZE 0x80

/** Number of 32-bit TRNG output words. */
#define TI_K3_SA2UL_TRNG_OUTPUT_WORDS 4

/** Number of stored TRNG tuning registers (CONFIG..ALARMSTOP). */
#define TI_K3_SA2UL_TRNG_TUNING_REGS 6

/** SA2UL device state. */
struct TiK3Sa2ulState
{
    SysBusDevice parent_obj;

    MemoryRegion engine_mmio;
    MemoryRegion trng_mmio;
    uint32_t eec;                                         /**< Engine enable control. */
    uint32_t trng_control;                                /**< TRNG CONTROL. */
    uint32_t trng_tuning[TI_K3_SA2UL_TRNG_TUNING_REGS];   /**< CONFIG..ALARMSTOP. */
    uint32_t trng_output[TI_K3_SA2UL_TRNG_OUTPUT_WORDS];  /**< Current random block. */
    bool trng_ready;                                      /**< STATUS.READY. */
};

#endif
