/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief am64x-bare: tispl.bin loader standing in for the R5 SPL. See am64x-bare-fit.h.
 *
 * FIT format: U-Boot doc/usage/fit/source_file_format.rst and boot/image-fit.c.
 * Image data is either embedded ("data") or external: "data-size" plus
 * "data-offset" (from the end of the FIT structure, 4-byte aligned) or
 * "data-position" (from the start of the file). Addresses are 32-bit, or
 * 64-bit when the property is 8 bytes long.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "hw/core/loader.h"
#include "vam64x/ti-am64x.h"
#include <libfdt.h>
#include "am64x-bare-fit.h"

/* Largest tispl.bin accepted; TI's are about 1 MiB. */
#define TISPL_MAX_SIZE (32 * MiB)

/* Room added to the appended devicetree (U-Boot spl_fit_append_fdt: fdt_shrink_to_minimum). */
#define FDT_EXTRA_SPACE 8192

/* Alignment of the devicetree appended after an image (U-Boot spl_fit_append_fdt). */
#define FDT_ALIGN 8

/* A U-Boot FIT image whose OS is this gets the configuration's devicetree appended. */
#define OS_TAKES_DEVICETREE "u-boot"

/** A tispl.bin file read into memory. */
typedef struct Fit
{
    const char *path;      /**< Host path, for messages. */
    const uint8_t *data;   /**< File contents. */
    size_t size;           /**< File size. */
    int images;            /**< Offset of the /images node. */
} Fit;

/** One image, located and checked. */
typedef struct FitImage
{
    const char *name;      /**< Image node name. */
    const void *data;      /**< Image bytes inside the file. */
    size_t size;           /**< Image size. */
    uint64_t load;         /**< Load address. */
    uint64_t entry;        /**< Entry point ("entry", else the load address). */
    bool takes_fdt;        /**< The devicetree is appended after it. */
} FitImage;

/**
 * @brief Reads an address property: 32-bit or 64-bit big-endian.
 * @param fit FIT.
 * @param node Node offset.
 * @param name Property name.
 * @param value Output: the address.
 * @return true if the property exists with a valid length.
 */
static bool get_address(const Fit *fit, int node, const char *name, uint64_t *value)
{
    int len = 0;
    const void *prop = fdt_getprop(fit->data, node, name, &len);

    if (prop != NULL && len == 4)
    {
        *value = (uint32_t)ldl_be_p(prop);
        return true;
    }

    if (prop != NULL && len == 8)
    {
        *value = ldq_be_p(prop);
        return true;
    }

    return false;
}

/**
 * @brief Reads a 32-bit property.
 * @param fit FIT.
 * @param node Node offset.
 * @param name Property name.
 * @param value Output: the value.
 * @return true if the property exists and is 4 bytes long.
 */
static bool get_u32(const Fit *fit, int node, const char *name, uint32_t *value)
{
    int len = 0;
    const void *prop = fdt_getprop(fit->data, node, name, &len);

    if (prop == NULL || len != 4)
    {
        return false;
    }

    *value = (uint32_t)ldl_be_p(prop);
    return true;
}

/**
 * @brief Locates an image's data inside the file.
 * @param fit FIT.
 * @param node Image node offset.
 * @param image Image being filled: data and size are set.
 * @param errp Error output.
 * @return true if the data lies entirely inside the file.
 */
static bool locate_data(const Fit *fit, int node, FitImage *image, Error **errp)
{
    int len = 0;
    const void *embedded = fdt_getprop(fit->data, node, "data", &len);
    uint32_t size = 0;
    uint32_t offset = 0;
    uint64_t start = 0;

    if (embedded != NULL)
    {
        image->data = embedded;
        image->size = len;
        return true;
    }

    if (!get_u32(fit, node, "data-size", &size))
    {
        error_setg(errp, "%s: image '%s' has no data", fit->path, image->name);
        return false;
    }

    if (get_u32(fit, node, "data-position", &offset))
    {
        start = offset;
    }
    else if (get_u32(fit, node, "data-offset", &offset))
    {
        start = ROUND_UP((uint64_t)fdt_totalsize(fit->data), 4) + offset;
    }
    else
    {
        error_setg(errp, "%s: image '%s' has no data position", fit->path, image->name);
        return false;
    }

    if (start > fit->size || size > fit->size - start)
    {
        error_setg(errp, "%s: image '%s' data lies outside the file", fit->path, image->name);
        return false;
    }

    image->data = fit->data + start;
    image->size = size;
    return true;
}

/**
 * @brief Tells whether a range lies inside MSRAM or the board's DDR.
 * @param load Start address.
 * @param size Size in bytes.
 * @param ddr_size Size of the board's DDR.
 * @return true if the whole range is inside one of them.
 */
static bool fits_in_memory(uint64_t load, uint64_t size, uint64_t ddr_size)
{
    static const struct
    {
        uint64_t base;
        uint64_t size;
    } windows[] = {
        { TI_AM64X_MSRAM_BASE, TI_AM64X_MSRAM_SIZE },
        { TI_AM64X_DDR_BASE, 0 },
    };

    for (size_t i = 0; i < ARRAY_SIZE(windows); i++)
    {
        uint64_t base = windows[i].base;
        uint64_t window_size = windows[i].size != 0 ? windows[i].size : ddr_size;

        if (load >= base && load - base <= window_size && size <= window_size - (load - base))
        {
            return true;
        }
    }

    return false;
}

/**
 * @brief Tells whether image data starts with a TI X.509 signing certificate.
 * @param image Image.
 * @return true if it does (U-Boot arch/arm/mach-k3/security.c ti_secure_cert_detected()).
 */
static bool is_signed(const FitImage *image)
{
    const uint8_t *p = image->data;

    return image->size >= 6 && p[0] == 0x30 && p[1] == 0x82 && p[4] == 0x30 && p[5] == 0x82;
}

/**
 * @brief Finds, locates and checks one image.
 * @param fit FIT.
 * @param name Image node name.
 * @param ddr_size Size of the board's DDR.
 * @param image Output: the checked image.
 * @param errp Error output.
 * @return true if the image can be loaded.
 */
static bool get_image(const Fit *fit, const char *name, uint64_t ddr_size, FitImage *image,
                      Error **errp)
{
    int node = fdt_subnode_offset(fit->data, fit->images, name);
    const char *compression = NULL;
    const char *os = NULL;

    *image = (FitImage) { .name = name };

    if (node < 0)
    {
        error_setg(errp, "%s: no image '%s'", fit->path, name);
        return false;
    }

    if (!locate_data(fit, node, image, errp))
    {
        return false;
    }

    compression = fdt_getprop(fit->data, node, "compression", NULL);
    os = fdt_getprop(fit->data, node, "os", NULL);
    image->takes_fdt = os != NULL && g_ascii_strcasecmp(os, OS_TAKES_DEVICETREE) == 0;

    if (compression != NULL && strcmp(compression, "none") != 0)
    {
        error_setg(errp, "%s: image '%s' is compressed (%s)", fit->path, name, compression);
        return false;
    }

    if (is_signed(image))
    {
        error_setg(errp, "%s: image '%s' is signed; signed images need the R5 boot chain "
                   "(use tispl.bin_unsigned)", fit->path, name);
        return false;
    }

    if (!get_address(fit, node, "load", &image->load))
    {
        error_setg(errp, "%s: image '%s' has no load address", fit->path, name);
        return false;
    }

    if (!get_address(fit, node, "entry", &image->entry))
    {
        image->entry = image->load;
    }

    if (!fits_in_memory(image->load, image->size, ddr_size))
    {
        error_setg(errp, "%s: image '%s' (0x%zx bytes at 0x%" PRIx64 ") is outside MSRAM and DDR",
                   fit->path, name, image->size, image->load);
        return false;
    }

    return true;
}

/**
 * @brief Checks the configuration's devicetree and makes the copy appended after U-Boot images.
 * @param fit FIT.
 * @param name Devicetree image node name.
 * @param fdt Output: devicetree with FDT_EXTRA_SPACE free bytes; free with g_free().
 * @param fdt_size Output: its size.
 * @param errp Error output.
 * @return true on success.
 */
static bool get_fdt(const Fit *fit, const char *name, void **fdt, size_t *fdt_size,
                    Error **errp)
{
    int node = fdt_subnode_offset(fit->data, fit->images, name);
    FitImage image = { .name = name };

    if (node < 0)
    {
        error_setg(errp, "%s: no devicetree image '%s'", fit->path, name);
        return false;
    }

    if (!locate_data(fit, node, &image, errp))
    {
        return false;
    }

    if (image.size > INT_MAX - FDT_EXTRA_SPACE)
    {
        error_setg(errp, "%s: devicetree '%s' is too large", fit->path, name);
        return false;
    }

    /* libfdt needs an aligned blob; inside the FIT the devicetree may sit at any offset. */
    g_autofree void *aligned = g_memdup2(image.data, image.size);

    if (fdt_check_full(aligned, image.size) != 0)
    {
        error_setg(errp, "%s: devicetree '%s' is invalid", fit->path, name);
        return false;
    }

    *fdt_size = image.size + FDT_EXTRA_SPACE;
    *fdt = g_malloc0(*fdt_size);

    if (fdt_open_into(aligned, *fdt, *fdt_size) != 0)
    {
        error_setg(errp, "%s: devicetree '%s' can't be expanded", fit->path, name);
        g_clear_pointer(fdt, g_free);
        return false;
    }

    return true;
}

/**
 * @brief Lists the images of the default configuration: the firmware first, then the loadables.
 * @param fit FIT.
 * @param fdt_name Output: devicetree image name, or NULL if the configuration has none.
 * @param errp Error output.
 * @return Image names (borrowed from the FIT; free the array with g_ptr_array_unref()), or NULL.
 */
static GPtrArray *default_configuration(const Fit *fit, const char **fdt_name, Error **errp)
{
    int configurations = fdt_path_offset(fit->data, "/configurations");
    const char *default_name = NULL;
    const char *firmware = NULL;
    int config = -1;
    int num_loadables = 0;

    if (configurations >= 0)
    {
        default_name = fdt_getprop(fit->data, configurations, "default", NULL);
    }

    if (default_name != NULL)
    {
        config = fdt_subnode_offset(fit->data, configurations, default_name);
    }

    if (config >= 0)
    {
        firmware = fdt_getprop(fit->data, config, "firmware", NULL);
    }

    if (firmware == NULL)
    {
        error_setg(errp, "%s: no default configuration with a firmware image", fit->path);
        return NULL;
    }

    GPtrArray *names = g_ptr_array_new();

    g_ptr_array_add(names, (gpointer)firmware);
    num_loadables = MAX(fdt_stringlist_count(fit->data, config, "loadables"), 0);

    for (int i = 0; i < num_loadables; i++)
    {
        const char *loadable = fdt_stringlist_get(fit->data, config, "loadables", i, NULL);

        if (loadable != NULL && strcmp(loadable, firmware) != 0)
        {
            g_ptr_array_add(names, (gpointer)loadable);
        }
    }

    *fdt_name = fdt_stringlist_get(fit->data, config, "fdt", 0, NULL);
    return names;
}

/**
 * @brief Checks every image of the default configuration, then loads them.
 * @param fit FIT.
 * @param ddr_size Size of the board's DDR.
 * @param entry Output: entry point of the firmware image.
 * @param errp Error output.
 * @return true on success.
 */
static bool load_configuration(const Fit *fit, uint64_t ddr_size, uint64_t *entry, Error **errp)
{
    const char *fdt_name = NULL;
    g_autoptr(GPtrArray) names = default_configuration(fit, &fdt_name, errp);
    g_autofree FitImage *images = NULL;
    g_autofree void *fdt = NULL;
    size_t fdt_size = 0;

    if (names == NULL)
    {
        return false;
    }

    images = g_new0(FitImage, names->len);

    for (guint i = 0; i < names->len; i++)
    {
        FitImage *image = &images[i];

        if (!get_image(fit, g_ptr_array_index(names, i), ddr_size, image, errp))
        {
            return false;
        }

        if (image->takes_fdt && fdt_name == NULL)
        {
            error_setg(errp, "%s: no devicetree for image '%s'", fit->path, image->name);
            return false;
        }

        if (image->takes_fdt && fdt == NULL && !get_fdt(fit, fdt_name, &fdt, &fdt_size, errp))
        {
            return false;
        }

        if (image->takes_fdt &&
            !fits_in_memory(ROUND_UP(image->load + image->size, FDT_ALIGN), fdt_size, ddr_size))
        {
            error_setg(errp, "%s: devicetree after image '%s' is outside DDR", fit->path,
                       image->name);
            return false;
        }
    }

    /* Everything checked: nothing is loaded from a file that fails part way. */
    for (guint i = 0; i < names->len; i++)
    {
        const FitImage *image = &images[i];
        g_autofree char *rom_name = g_strdup_printf("tispl.bin/%s", image->name);

        if (image->size > 0)
        {
            rom_add_blob_fixed(rom_name, image->data, image->size, image->load);
        }

        if (image->takes_fdt)
        {
            g_autofree char *fdt_rom_name = g_strdup_printf("%s.fdt", rom_name);

            rom_add_blob_fixed(fdt_rom_name, fdt, fdt_size,
                               ROUND_UP(image->load + image->size, FDT_ALIGN));
        }
    }

    *entry = images[0].entry;
    return true;
}

bool am64x_bare_fit_load(const char *path, uint64_t ddr_size, uint64_t *entry, Error **errp)
{
    g_autofree gchar *contents = NULL;
    gsize size = 0;
    g_autoptr(GError) gerr = NULL;

    if (!g_file_get_contents(path, &contents, &size, &gerr))
    {
        error_setg(errp, "%s: %s", path, gerr->message);
        return false;
    }

    if (size > TISPL_MAX_SIZE || fdt_check_full(contents, size) != 0)
    {
        error_setg(errp, "%s: not a valid FIT image of at most %d MiB", path,
                   (int)(TISPL_MAX_SIZE / MiB));
        return false;
    }

    Fit fit = {
        .path = path,
        .data = (const uint8_t *)contents,
        .size = size,
        .images = fdt_path_offset(contents, "/images"),
    };

    if (fit.images < 0)
    {
        error_setg(errp, "%s: FIT image has no /images node", path);
        return false;
    }

    return load_configuration(&fit, ddr_size, entry, errp);
}
