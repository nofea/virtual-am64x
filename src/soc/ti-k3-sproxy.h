/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief K3 secure proxy: the mailbox that carries TI-SCI messages.
 *
 * Register layout follows the AM64x TRM secure proxy chapter and the Linux
 * ti-msgmgr driver: each thread owns a 4 KiB page in three regions:
 *  - target_data: 15 data words at +0x04..+0x3c; writing (host to firmware) or
 *    reading (firmware to host) the last word completes the message;
 *  - rt: status word at +0x00, bits [7:0] = credits (tx) or pending messages (rx);
 *  - scfg: control word at +0x1000, bit 31 set = thread delivers to the host.
 *
 * The secure proxy is transport only. The firmware model on the other end
 * registers a handler for messages the host sends, and posts replies.
 */

#ifndef VAM64X_TI_K3_SPROXY_H
#define VAM64X_TI_K3_SPROXY_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_TI_K3_SPROXY "ti-k3-secure-proxy"
OBJECT_DECLARE_SIMPLE_TYPE(TiK3SproxyState, TI_K3_SPROXY)

/** Number of threads the register regions have room for (0x80000 / 0x1000). */
#define TI_K3_SPROXY_NUM_THREADS 128

/** Size of one message in bytes: 15 data registers of 32 bits. */
#define TI_K3_SPROXY_MSG_SIZE 60

/** Number of messages a host-bound thread can queue. */
#define TI_K3_SPROXY_RX_DEPTH 4

/** Credits a firmware-bound thread reports; the firmware model never runs out. */
#define TI_K3_SPROXY_TX_CREDITS 1

/** Size of each of the three register regions. */
#define TI_K3_SPROXY_REGION_SIZE 0x80000

/** MMIO region indices, in sysbus_mmio_map() order. */
enum TiK3SproxyRegion
{
    TI_K3_SPROXY_TARGET_DATA = 0,
    TI_K3_SPROXY_RT = 1,
    TI_K3_SPROXY_SCFG = 2,
};

/**
 * @brief Receives a complete message the host sent on a firmware-bound thread.
 * @param opaque Value given to ti_k3_sproxy_set_handler().
 * @param thread Thread the message arrived on.
 * @param msg Message bytes, always TI_K3_SPROXY_MSG_SIZE long.
 */
typedef void (*TiK3SproxyHandler)(void *opaque, unsigned thread, const uint8_t *msg);

/** One queued host-bound message. */
typedef struct TiK3SproxyMsg
{
    uint32_t words[TI_K3_SPROXY_MSG_SIZE / 4];
} TiK3SproxyMsg;

/** State of one secure proxy thread. */
typedef struct TiK3SproxyThread
{
    bool to_host;                                  /**< Direction: true = firmware to host. */
    uint32_t tx_words[TI_K3_SPROXY_MSG_SIZE / 4];  /**< Message being written by the host. */
    TiK3SproxyMsg rx[TI_K3_SPROXY_RX_DEPTH];       /**< Ring of messages for the host. */
    uint32_t rx_head;                              /**< Index of the oldest queued message. */
    uint32_t rx_count;                             /**< Number of queued messages. */
} TiK3SproxyThread;

/** Secure proxy device state. */
struct TiK3SproxyState
{
    SysBusDevice parent_obj;

    MemoryRegion target_data;
    MemoryRegion rt;
    MemoryRegion scfg;
    qemu_irq irq[TI_K3_SPROXY_NUM_THREADS];

    TiK3SproxyThread threads[TI_K3_SPROXY_NUM_THREADS];
    TiK3SproxyHandler handler;
    void *handler_opaque;
};

/**
 * @brief Sets the function that receives messages the host sends.
 * @param sp Secure proxy.
 * @param handler Function called for each complete message.
 * @param opaque Value passed back to the handler.
 */
void ti_k3_sproxy_set_handler(TiK3SproxyState *sp, TiK3SproxyHandler handler, void *opaque);

/**
 * @brief Marks a thread as host-bound (firmware to host).
 * @param sp Secure proxy.
 * @param thread Thread number, below TI_K3_SPROXY_NUM_THREADS.
 */
void ti_k3_sproxy_set_to_host(TiK3SproxyState *sp, unsigned thread);

/**
 * @brief Queues a message for the host on a host-bound thread and raises its interrupt.
 * @param sp Secure proxy.
 * @param thread Host-bound thread number.
 * @param msg Message bytes.
 * @param len Message length, at most TI_K3_SPROXY_MSG_SIZE; the rest is zero-filled.
 * @return true if queued, false if the thread's queue is full.
 */
bool ti_k3_sproxy_post(TiK3SproxyState *sp, unsigned thread, const uint8_t *msg, size_t len);

#endif
