/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 secure proxy model. See ti-k3-sproxy.h for the register layout.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/bswap.h"
#include "hw/core/irq.h"
#include "ti-k3-sproxy.h"

#define THREAD_STRIDE 0x1000
#define DATA_FIRST 0x04
#define DATA_LAST (DATA_FIRST + TI_K3_SPROXY_MSG_SIZE - 4)
#define STATUS_COUNT_MASK 0xffu
#define CTRL_TO_HOST (1u << 31)

/**
 * @brief Returns the thread an offset into a region falls in.
 * @param offset Offset into a register region.
 * @return Thread number.
 */
static unsigned thread_of(hwaddr offset)
{
    return offset / THREAD_STRIDE;
}

/**
 * @brief Returns the data word index for an offset inside a thread page.
 * @param offset Offset into the target_data region.
 * @return Word index 0..14, or -1 if the offset is not a data register.
 */
static int data_index_of(hwaddr offset)
{
    hwaddr reg = offset % THREAD_STRIDE;

    if (reg < DATA_FIRST || reg > DATA_LAST)
    {
        return -1;
    }

    return (reg - DATA_FIRST) / 4;
}

/**
 * @brief Drives a thread's interrupt from its queue state.
 * @param sp Secure proxy.
 * @param thread Thread number.
 */
static void update_irq(TiK3SproxyState *sp, unsigned thread)
{
    TiK3SproxyThread *t = &sp->threads[thread];

    qemu_set_irq(sp->irq[thread], t->to_host && t->rx_count > 0);
}

/**
 * @brief Delivers the message the host finished writing to the firmware handler.
 * @param sp Secure proxy.
 * @param thread Firmware-bound thread number.
 */
static void deliver_to_firmware(TiK3SproxyState *sp, unsigned thread)
{
    TiK3SproxyThread *t = &sp->threads[thread];
    uint8_t msg[TI_K3_SPROXY_MSG_SIZE];

    for (size_t i = 0; i < ARRAY_SIZE(t->tx_words); i++)
    {
        stl_le_p(&msg[i * 4], t->tx_words[i]);
    }

    memset(t->tx_words, 0, sizeof(t->tx_words));

    if (sp->handler == NULL)
    {
        qemu_log_mask(LOG_UNIMP, "%s: thread %u: no firmware attached, message dropped\n",
                      TYPE_TI_K3_SPROXY, thread);
        return;
    }

    sp->handler(sp->handler_opaque, thread, msg);
}

/**
 * @brief Reads a data register: the host reads a host-bound message.
 * @param opaque Secure proxy.
 * @param offset Offset into the target_data region.
 * @param size Access size in bytes.
 * @return Register value.
 */
static uint64_t target_data_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3SproxyState *sp = opaque;
    unsigned thread = thread_of(offset);
    int index = data_index_of(offset);
    TiK3SproxyThread *t = &sp->threads[thread];

    if (index < 0 || !t->to_host)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: bad data read at 0x%" HWADDR_PRIx "\n",
                      TYPE_TI_K3_SPROXY, offset);
        return 0;
    }

    if (t->rx_count == 0)
    {
        return 0;
    }

    uint32_t value = t->rx[t->rx_head].words[index];

    /* Reading the last data register pops the message, as on silicon. */
    if (offset % THREAD_STRIDE == DATA_LAST)
    {
        t->rx_head = (t->rx_head + 1) % TI_K3_SPROXY_RX_DEPTH;
        t->rx_count--;
        update_irq(sp, thread);
    }

    return value;
}

/**
 * @brief Writes a data register: the host builds a firmware-bound message.
 * @param opaque Secure proxy.
 * @param offset Offset into the target_data region.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void target_data_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    TiK3SproxyState *sp = opaque;
    unsigned thread = thread_of(offset);
    int index = data_index_of(offset);
    TiK3SproxyThread *t = &sp->threads[thread];

    if (index < 0 || t->to_host)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: bad data write at 0x%" HWADDR_PRIx "\n",
                      TYPE_TI_K3_SPROXY, offset);
        return;
    }

    t->tx_words[index] = value;

    if (offset % THREAD_STRIDE == DATA_LAST)
    {
        deliver_to_firmware(sp, thread);
    }
}

/**
 * @brief Reads a thread status register.
 * @param opaque Secure proxy.
 * @param offset Offset into the rt region.
 * @param size Access size in bytes.
 * @return Pending message count (host-bound) or credits (firmware-bound).
 */
static uint64_t rt_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3SproxyState *sp = opaque;
    TiK3SproxyThread *t = &sp->threads[thread_of(offset)];

    if (offset % THREAD_STRIDE != 0)
    {
        qemu_log_mask(LOG_UNIMP, "%s: rt read at 0x%" HWADDR_PRIx "\n",
                      TYPE_TI_K3_SPROXY, offset);
        return 0;
    }

    if (t->to_host)
    {
        return t->rx_count & STATUS_COUNT_MASK;
    }

    return TI_K3_SPROXY_TX_CREDITS;
}

/**
 * @brief Writes a thread status register; status is read-only for hosts.
 * @param opaque Secure proxy.
 * @param offset Offset into the rt region.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void rt_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "%s: write to read-only rt 0x%" HWADDR_PRIx "\n",
                  TYPE_TI_K3_SPROXY, offset);
}

/**
 * @brief Reads a thread control register.
 * @param opaque Secure proxy.
 * @param offset Offset into the scfg region.
 * @param size Access size in bytes.
 * @return Control value with the direction bit.
 */
static uint64_t scfg_read(void *opaque, hwaddr offset, unsigned size)
{
    TiK3SproxyState *sp = opaque;

    /* Thread n's control word sits one page after its data page. */
    if (offset < THREAD_STRIDE || offset % THREAD_STRIDE != 0)
    {
        qemu_log_mask(LOG_UNIMP, "%s: scfg read at 0x%" HWADDR_PRIx "\n",
                      TYPE_TI_K3_SPROXY, offset);
        return 0;
    }

    unsigned thread = thread_of(offset) - 1;

    return sp->threads[thread].to_host ? CTRL_TO_HOST : 0;
}

/**
 * @brief Writes a thread control register; only firmware may configure threads.
 * @param opaque Secure proxy.
 * @param offset Offset into the scfg region.
 * @param value Value written.
 * @param size Access size in bytes.
 */
static void scfg_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "%s: host write to scfg 0x%" HWADDR_PRIx " ignored\n",
                  TYPE_TI_K3_SPROXY, offset);
}

static const MemoryRegionOps target_data_ops = {
    .read = target_data_read,
    .write = target_data_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps rt_ops = {
    .read = rt_read,
    .write = rt_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps scfg_ops = {
    .read = scfg_read,
    .write = scfg_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

void ti_k3_sproxy_set_handler(TiK3SproxyState *sp, TiK3SproxyHandler handler, void *opaque)
{
    sp->handler = handler;
    sp->handler_opaque = opaque;
}

void ti_k3_sproxy_set_to_host(TiK3SproxyState *sp, unsigned thread)
{
    assert(thread < TI_K3_SPROXY_NUM_THREADS);
    sp->threads[thread].to_host = true;
}

bool ti_k3_sproxy_post(TiK3SproxyState *sp, unsigned thread, const uint8_t *msg, size_t len)
{
    assert(thread < TI_K3_SPROXY_NUM_THREADS);
    assert(len <= TI_K3_SPROXY_MSG_SIZE);

    TiK3SproxyThread *t = &sp->threads[thread];
    assert(t->to_host);

    if (t->rx_count == TI_K3_SPROXY_RX_DEPTH)
    {
        return false;
    }

    uint8_t padded[TI_K3_SPROXY_MSG_SIZE] = { 0 };
    TiK3SproxyMsg *slot = &t->rx[(t->rx_head + t->rx_count) % TI_K3_SPROXY_RX_DEPTH];

    memcpy(padded, msg, len);

    for (size_t i = 0; i < ARRAY_SIZE(slot->words); i++)
    {
        slot->words[i] = ldl_le_p(&padded[i * 4]);
    }

    t->rx_count++;
    update_irq(sp, thread);
    return true;
}

/**
 * @brief Clears all queued messages; thread directions are kept.
 * @param obj Secure proxy object.
 * @param type Reset type.
 */
static void ti_k3_sproxy_reset_hold(Object *obj, ResetType type)
{
    TiK3SproxyState *sp = TI_K3_SPROXY(obj);

    for (unsigned i = 0; i < TI_K3_SPROXY_NUM_THREADS; i++)
    {
        TiK3SproxyThread *t = &sp->threads[i];

        memset(t->tx_words, 0, sizeof(t->tx_words));
        t->rx_head = 0;
        t->rx_count = 0;
        update_irq(sp, i);
    }
}

/**
 * @brief Creates the register regions and interrupt outputs.
 * @param obj Secure proxy object.
 */
static void ti_k3_sproxy_init(Object *obj)
{
    TiK3SproxyState *sp = TI_K3_SPROXY(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&sp->target_data, obj, &target_data_ops, sp,
                          "sproxy.target_data", TI_K3_SPROXY_REGION_SIZE);
    memory_region_init_io(&sp->rt, obj, &rt_ops, sp, "sproxy.rt", TI_K3_SPROXY_REGION_SIZE);
    memory_region_init_io(&sp->scfg, obj, &scfg_ops, sp, "sproxy.scfg",
                          TI_K3_SPROXY_REGION_SIZE);
    sysbus_init_mmio(sbd, &sp->target_data);
    sysbus_init_mmio(sbd, &sp->rt);
    sysbus_init_mmio(sbd, &sp->scfg);

    for (unsigned i = 0; i < TI_K3_SPROXY_NUM_THREADS; i++)
    {
        sysbus_init_irq(sbd, &sp->irq[i]);
    }
}

/**
 * @brief Registers the reset handler.
 * @param klass Class being initialised.
 * @param data Unused.
 */
static void ti_k3_sproxy_class_init(ObjectClass *klass, const void *data)
{
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = ti_k3_sproxy_reset_hold;
}

static const TypeInfo ti_k3_sproxy_types[] = {
    {
        .name = TYPE_TI_K3_SPROXY,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(TiK3SproxyState),
        .instance_init = ti_k3_sproxy_init,
        .class_init = ti_k3_sproxy_class_init,
    },
};

DEFINE_TYPES(ti_k3_sproxy_types)
