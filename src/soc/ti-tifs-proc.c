/* SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * @file
 * @brief TIFS model, processor control: TI-SCI PROC_* messages and starting/stopping cores.
 *
 * A host requests a processor, sets its boot vector and control flags, then
 * switches the processor's device on, which starts the core at the boot
 * vector in EL3; switching the device off stops the core. This is how TF-A
 * starts and stops A53 cores for PSCI (plat/ti/k3/common/k3_psci.c) and how
 * the R5 SPL starts the A53 cluster (U-Boot drivers/remoteproc/ti_k3_arm64_rproc.c).
 * Layouts: TF-A drivers/ti/ti_sci/ti_sci_protocol.h.
 *
 * A core whose device is switched off keeps running until it halts in WFI,
 * as TIFS waits for it: TF-A switches the device off from the core itself and
 * still updates its PSCI state before its final WFI (psci_do_cpu_off()).
 * The model checks for the halt every POWER_DOWN_POLL_NS of virtual time.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "target/arm/arm-powerctl.h"
#include "target/arm/cpu.h"
#include "ti-tifs-msg.h"

#define PROC_ID 8

/* SET_PROC_BOOT_CONFIG: u8 proc @8, u32 vector low @9, high @13, flags set @17, clear @21. */
#define BOOT_CONFIG_VECTOR_LOW 9
#define BOOT_CONFIG_VECTOR_HIGH 13
#define BOOT_CONFIG_SET 17
#define BOOT_CONFIG_CLEAR 21

/* SET_PROC_BOOT_CTRL: u8 proc @8, u32 flags set @9, clear @13. */
#define BOOT_CTRL_SET 9
#define BOOT_CTRL_CLEAR 13

/* PROC_HANDOVER: u8 proc @8, u8 host @9. */
#define HANDOVER_HOST 9

#define PROC_BOOT_CFG_FLAG_ARMV8_AARCH32 0x00000100
#define PROC_BOOT_STATUS_FLAG_ARMV8_WFI 0x00000002

/* Cores start in EL3, where TF-A's entry points run. */
#define BOOT_EL 3

#define NO_OWNER (-1)

/* How often a core waiting to power down is checked for WFI. */
#define POWER_DOWN_POLL_NS (10 * SCALE_US)

/**
 * @brief Finds the index of a processor.
 * @param s TIFS model.
 * @param proc_id TI-SCI processor ID.
 * @return Index into the processor tables, or -1 (after logging) if unknown.
 */
static int find_processor(TiTifsState *s, uint8_t proc_id)
{
    for (size_t i = 0; i < s->config.num_processors; i++)
    {
        if (s->config.processors[i].proc_id == proc_id)
        {
            return i;
        }
    }

    qemu_log_mask(LOG_UNIMP, "%s: unknown processor %u\n", TYPE_TI_TIFS, proc_id);
    return -1;
}

/**
 * @brief Finds the processor a request is about, if the requesting host owns it.
 * @param s TIFS model.
 * @param req Request with the processor ID at byte 8.
 * @return The processor's state, or NULL (after logging) if unknown or not owned.
 */
static TiTifsProcessorState *owned_processor(TiTifsState *s, const TifsRequest *req)
{
    int index = find_processor(s, req->msg[PROC_ID]);

    if (index < 0)
    {
        return NULL;
    }

    TiTifsProcessorState *proc = &s->processors[index];

    if (proc->owner != req->host_id)
    {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: host %u uses processor %u without owning it\n",
                      TYPE_TI_TIFS, req->host_id, req->msg[PROC_ID]);
        return NULL;
    }

    return proc;
}

/**
 * @brief TISCI_MSG_PROC_REQUEST: u8 proc @8. Granted if the processor is free or already ours.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_proc_request(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    int index = find_processor(s, req->msg[PROC_ID]);

    if (index < 0 || (s->processors[index].owner != NO_OWNER &&
                      s->processors[index].owner != req->host_id))
    {
        reply->ack = false;
        return;
    }

    s->processors[index].owner = req->host_id;
}

/**
 * @brief TISCI_MSG_PROC_RELEASE: u8 proc @8. Only the owner can release.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_proc_release(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    TiTifsProcessorState *proc = owned_processor(s, req);

    if (proc == NULL)
    {
        reply->ack = false;
        return;
    }

    proc->owner = NO_OWNER;
}

/**
 * @brief TISCI_MSG_PROC_HANDOVER: u8 proc @8, u8 host @9. The owner passes it to another host.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_proc_handover(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    TiTifsProcessorState *proc = owned_processor(s, req);
    uint8_t new_owner = req->msg[HANDOVER_HOST];

    if (proc == NULL || !ti_tifs_is_host(s, new_owner))
    {
        reply->ack = false;
        return;
    }

    proc->owner = new_owner;
}

/**
 * @brief TISCI_MSG_SET_PROC_BOOT_CONFIG: boot vector and configuration flags of an owned processor.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_set_proc_boot_config(TiTifsState *s, const TifsRequest *req,
                                         TifsReply *reply)
{
    TiTifsProcessorState *proc = owned_processor(s, req);

    if (proc == NULL)
    {
        reply->ack = false;
        return;
    }

    proc->boot_vector = ((uint64_t)(uint32_t)ldl_le_p(&req->msg[BOOT_CONFIG_VECTOR_HIGH]) << 32) |
                        (uint32_t)ldl_le_p(&req->msg[BOOT_CONFIG_VECTOR_LOW]);
    proc->config_flags |= ldl_le_p(&req->msg[BOOT_CONFIG_SET]);
    proc->config_flags &= ~ldl_le_p(&req->msg[BOOT_CONFIG_CLEAR]);
}

/**
 * @brief TISCI_MSG_SET_PROC_BOOT_CTRL: control flags of an owned processor (recorded only).
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_set_proc_boot_ctrl(TiTifsState *s, const TifsRequest *req, TifsReply *reply)
{
    TiTifsProcessorState *proc = owned_processor(s, req);

    if (proc == NULL)
    {
        reply->ack = false;
        return;
    }

    proc->control_flags |= ldl_le_p(&req->msg[BOOT_CTRL_SET]);
    proc->control_flags &= ~ldl_le_p(&req->msg[BOOT_CTRL_CLEAR]);
}

/**
 * @brief TISCI_MSG_GET_PROC_BOOT_STATUS: u8 proc @8; replies proc, vector low/high, config,
 *        control and status flags. A core that is off reports WFI.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_get_proc_boot_status(TiTifsState *s, const TifsRequest *req,
                                         TifsReply *reply)
{
    int index = find_processor(s, req->msg[PROC_ID]);

    if (index < 0)
    {
        reply->ack = false;
        return;
    }

    const TiTifsProcessor *config = &s->config.processors[index];
    TiTifsProcessorState *proc = &s->processors[index];
    CPUState *cs = arm_get_cpu_by_id(config->mpidr);
    bool off = cs == NULL || ARM_CPU(cs)->power_state == PSCI_OFF;

    tifs_put_u8(reply, config->proc_id);
    tifs_put_u32(reply, (uint32_t)proc->boot_vector);
    tifs_put_u32(reply, proc->boot_vector >> 32);
    tifs_put_u32(reply, proc->config_flags);
    tifs_put_u32(reply, proc->control_flags);
    tifs_put_u32(reply, off ? PROC_BOOT_STATUS_FLAG_ARMV8_WFI : 0);
}

/**
 * @brief TISCI_MSG_WAIT_PROC_BOOT_STATUS: accepted at once; the model has no status to wait for.
 * @param s TIFS model.
 * @param req Request.
 * @param reply Response.
 */
void ti_tifs_handle_wait_proc_boot_status(TiTifsState *s, const TifsRequest *req,
                                          TifsReply *reply)
{
    if (find_processor(s, req->msg[PROC_ID]) < 0)
    {
        reply->ack = false;
    }
}

void ti_tifs_proc_device_changed(TiTifsState *s, uint32_t dev_id, bool on)
{
    for (size_t i = 0; i < s->config.num_processors; i++)
    {
        const TiTifsProcessor *config = &s->config.processors[i];
        TiTifsProcessorState *proc = &s->processors[i];

        if (config->dev_id != dev_id)
        {
            continue;
        }

        proc->power_down_pending = !on;

        if (!on)
        {
            timer_mod(s->power_down_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + POWER_DOWN_POLL_NS);
            return;
        }

        bool aarch64 = (proc->config_flags & PROC_BOOT_CFG_FLAG_ARMV8_AARCH32) == 0;
        int ret = arm_set_cpu_on(config->mpidr, proc->boot_vector, 0, BOOT_EL, aarch64);

        if (ret != QEMU_ARM_POWERCTL_RET_SUCCESS && ret != QEMU_ARM_POWERCTL_ALREADY_ON)
        {
            qemu_log_mask(LOG_GUEST_ERROR, "%s: processor %u can't start at 0x%" PRIx64
                          " (error %d)\n", TYPE_TI_TIFS, config->proc_id, proc->boot_vector,
                          ret);
        }

        return;
    }
}

void ti_tifs_proc_power_down_poll(void *opaque)
{
    TiTifsState *s = opaque;
    bool waiting = false;

    for (size_t i = 0; i < s->config.num_processors; i++)
    {
        TiTifsProcessorState *proc = &s->processors[i];
        uint64_t mpidr = s->config.processors[i].mpidr;
        CPUState *cs = arm_get_cpu_by_id(mpidr);

        if (!proc->power_down_pending)
        {
            continue;
        }

        if (cs != NULL && !qatomic_read(&cs->halted))
        {
            waiting = true;
            continue;
        }

        proc->power_down_pending = false;
        arm_set_cpu_off(mpidr);
    }

    if (waiting)
    {
        timer_mod(s->power_down_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + POWER_DOWN_POLL_NS);
    }
}

void ti_tifs_proc_reset(TiTifsState *s)
{
    timer_del(s->power_down_timer);

    for (size_t i = 0; i < s->config.num_processors; i++)
    {
        s->processors[i] = (TiTifsProcessorState) { .owner = NO_OWNER };
    }
}
