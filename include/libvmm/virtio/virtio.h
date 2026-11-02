/*
 * Copyright 2024, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <stdbool.h>
#include <libvmm/virtio/mmio.h>
#include <libvmm/virtio/pci.h>
#include <libvmm/virtio/virtq.h>

/* Handling feature bits in the high 32 bits of a 64 bits word */
#define BIT_HIGH(n) (1ul<<(n - 32 ))

/*
 * Default maximum capacity of each virtIO queue. Currently applies to all
 * virtIO queues for all virtIO devices. In the future, this could be
 * configurable but our use-cases have not required it yet.
 */
#define VIRTIO_DEFAULT_QUEUE_SIZE 512

/*
 * All terminology used and functionality of the virtIO device implementation
 * adheres with the following specification:
 * Virtual I/O Device (VIRTIO) Version 1.2
 */

typedef enum virtio_transport_type {
    VIRTIO_TRANSPORT_PCI = 1,
    VIRTIO_TRANSPORT_MMIO = 2,
    VIRTIO_TRANSPORT_CCW = 3,
} virtio_transport_type_t;

typedef union virtio_transport_data {
    virtio_pci_data_t pci;
    virtio_mmio_data_t mmio;
} virtio_transport_data_t;

/* handler of a virtqueue */
// @ivanv: we can pack/bitfield this struct
typedef struct virtio_queue_handler {
    struct virtq virtq;
    /* is this virtq fully initialised? */
    bool ready;
    /* the last index that the virtIO device processed */
    uint16_t last_idx;
} virtio_queue_handler_t;

typedef struct virtio_device virtio_device_t;

/* functions provided by the virtio device emulation for the transport layer (MMIO/PCI) */
typedef struct virtio_emul_funs {
    void (*device_reset)(virtio_device_t *dev);

    // REG_VIRTIO_MMIO_DEVICE_FEATURES related operations
    bool (*get_device_features)(virtio_device_t *dev, uint32_t *features);
    bool (*set_driver_features)(virtio_device_t *dev, uint32_t features);

    // REG_VIRTIO_MMIO_CONFIG related operations
    bool (*get_device_config)(virtio_device_t *dev, uint32_t offset, uint32_t *ret_val);
    bool (*set_device_config)(virtio_device_t *dev, uint32_t offset, uint32_t val);
    bool (*queue_notify)(virtio_device_t *dev);
} virtio_device_funs_t;

/* Emulated common registers for the virtIO device */
typedef struct virtio_device_regs {
    uint32_t device_id;
    uint32_t vendor_id;

    uint32_t device_features_sel;
    uint32_t driver_features;
    uint32_t driver_features_sel;

    uint32_t queue_sel;
    uint32_t queue_notify;

    uint32_t interrupt_status;

    uint32_t status;

    uint32_t config_generation;

    uint16_t config_msix_vector;
} virtio_device_regs_t;

/* Everything needed at runtime for a virtIO device to function. */
typedef struct virtio_device {
    virtio_transport_type_t transport_type;
    virtio_transport_data_t transport;
    virtio_device_regs_t regs;
    virtio_device_funs_t *funs;
    /* List of virt queues for the device */
    virtio_queue_handler_t *vqs;
    /* Length of the vqs list */
    size_t num_vqs;
    /* Virtual IRQ associated with this virtIO device */
    irq_routing_info_t irq_routing_info;
    /* Device specific data such as sDDF queues */
    void *device_data;
    /* True if we are happy with what the driver requires */
    bool features_happy;
} virtio_device_t;

static inline struct virtq *get_current_virtq_by_handler(virtio_device_t *dev)
{
    if (dev->regs.queue_sel >= dev->num_vqs) {
        LOG_VMM_ERR("queue_sel = %u is out of bound, num_vqs = %zu\n", dev->regs.queue_sel, dev->num_vqs);
        return NULL;
    }
    return &dev->vqs[dev->regs.queue_sel].virtq;
}

struct virtq_desc *virtio_get_desc_ring(struct virtq *virtq);
struct virtq_avail *virtio_get_avail_ring(struct virtq *virtq);
struct virtq_used *virtio_get_used_ring(struct virtq *virtq);

/* Validate guest writes to the selected queue's size and ready state. */
bool virtio_virtq_set_size(virtio_device_t *dev, uint32_t size);
bool virtio_virtq_set_ready(virtio_device_t *dev, uint32_t ready);

/* Validate the queue index supplied by a guest notification before dispatch. */
bool virtio_virtq_notify(virtio_device_t *dev, uint32_t queue);

/*
 * Given a descriptor head, walk the descriptor chain and compute the sum of the
 * length of all the desciptor chain's buffers
 */
uint64_t virtio_desc_chain_payload_len(virtio_queue_handler_t *vq_handler, uint16_t desc_head);

/*
 * Given a scatter gather list of a virtio request in the form of a descriptor
 * head, copy a chunk of data from the list, starting from `read_off` into `data`.
 *
 * For example, if you want the body of a virtio block read or write request,
 * `read_off` should be `sizeof(struct virtio_blk_outhdr)`.
 *
 * Return true if the operation completed successfully, false if the amount of data
 * overflows the scatter gather list or invalid descriptor chain.
 */
bool virtio_read_data_from_desc_chain(virtio_queue_handler_t *vq_handler, uint16_t desc_head, uint64_t bytes_to_read,
                                      uint64_t read_off, char *data);

/* Same idea as above but we are now writing to the scatter gather buffers in guest RAM */
bool virtio_write_data_to_desc_chain(virtio_queue_handler_t *vq_handler, uint16_t desc_head, uint64_t bytes_to_write,
                                     uint64_t write_off, char *data);

/* Peek an available descriptor head from a virtq */
bool virtio_virtq_peek_avail(virtio_queue_handler_t *vq_handler, uint16_t *ret);

/* Pop an available descriptor head from a virtq */
bool virtio_virtq_pop_avail(virtio_queue_handler_t *vq_handler, uint16_t *ret);

/*
 * Given a descriptor head and the number of bytes that were written to it by the VMM,
 * place it in the used queue
 */
void virtio_virtq_add_used(virtio_queue_handler_t *vq_handler, uint16_t desc_head, uint32_t bytes_written);

/* Set the device's interrupt status, then deassert the virtual interrupt line if needed. */
void virtio_set_interrupt_status(struct virtio_device *dev, bool used_buffer, bool config_change);

/* Inject an interrupt into the guest according to the device's transport type. */
bool virtio_inject_interrupt(struct virtio_device *dev);