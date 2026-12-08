/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief am64x-bare: loads tispl.bin the way the R5 SPL does, for the tispl= entry point.
 */

#ifndef VAM64X_AM64X_BARE_FIT_H
#define VAM64X_AM64X_BARE_FIT_H

#include "qapi/error.h"

/**
 * @brief Loads the images of a tispl.bin FIT into guest memory.
 *
 * Follows U-Boot common/spl/spl_fit.c for the default configuration: the
 * "firmware" image and every "loadables" image go to their load addresses, and
 * the configuration's devicetree is appended, 8-byte aligned and with 8 KiB of
 * room, after each image whose OS is U-Boot (the A53 SPL). Images are
 * registered as ROM blobs, so every system reset loads them again, as the R5
 * SPL would. The file is untrusted: its structure, every image's data range
 * and every load range (MSRAM or DDR only) are checked before anything is
 * loaded. Signed images (TI X.509 certificate first) are refused: they need
 * the R5 boot chain and TIFS image authentication.
 *
 * @param path Host path of tispl.bin.
 * @param ddr_size Size of the board's DDR.
 * @param entry Output: entry point of the "firmware" image (TF-A BL31).
 * @param errp Error output.
 * @return true on success.
 */
bool am64x_bare_fit_load(const char *path, uint64_t ddr_size, uint64_t *entry, Error **errp);

#endif
